#include "core/injector.h"

#include <shellapi.h>

#include "core/process.h"
#include "core/text.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <vector>
#include <tlhelp32.h>

namespace rlx {
namespace {

constexpr DWORD kRemoteCallTimeoutMs = 120000;
constexpr std::size_t kMaxImageSize  = 512ull * 1024ull * 1024ull;

// Forward declare for use in ExecuteExport
std::uintptr_t ResolveExport(HANDLE process, std::uintptr_t moduleBase, const char* name, WORD ordinal,
                             bool byOrdinal, int depth);

// Manual hex formatting: no libc printf variant, identical on MSVC and MinGW.
std::wstring Hex(std::uint64_t value) {
    static constexpr wchar_t kDigits[] = L"0123456789ABCDEF";

    wchar_t buffer[20]{};
    int     cursor = 19;

    if (value == 0) buffer[--cursor] = L'0';
    while (value != 0) {
        buffer[--cursor] = kDigits[value & 0xF];
        value >>= 4;
    }
    buffer[--cursor] = L'x';
    buffer[--cursor] = L'0';

    return std::wstring(buffer + cursor);
}

// Module and symbol names arriving from the target are ASCII by specification.
std::wstring WidenAscii(const char* text) {
    if (!text) return std::wstring();
    std::wstring out;
    out.reserve(std::strlen(text));
    for (const char* cursor = text; *cursor != '\0'; ++cursor) {
        out.push_back(static_cast<wchar_t>(static_cast<unsigned char>(*cursor)));
    }
    return out;
}

// -------------------------------------------------------------------------
// remote memory primitives
// -------------------------------------------------------------------------

bool ReadRemote(HANDLE process, std::uintptr_t address, void* out, std::size_t size) {
    if (address == 0 || !out || size == 0) return false;
    SIZE_T read = 0;
    if (!ReadProcessMemory(process, reinterpret_cast<LPCVOID>(address), out, size, &read)) return false;
    return read == size;
}

template <typename T>
bool ReadRemoteValue(HANDLE process, std::uintptr_t address, T& out) {
    return ReadRemote(process, address, &out, sizeof(T));
}

bool WriteRemote(HANDLE process, std::uintptr_t address, const void* data, std::size_t size) {
    if (address == 0 || !data || size == 0) return false;
    SIZE_T written = 0;
    if (!WriteProcessMemory(process, reinterpret_cast<LPVOID>(address), data, size, &written)) return false;
    return written == size;
}

// Byte at a time so a name that ends on the last readable byte of a page does not
// turn a good string into a failed read.
bool ReadRemoteAnsiString(HANDLE process, std::uintptr_t address, char* out, std::size_t capacity) {
    if (capacity < 2) return false;
    for (std::size_t i = 0; i + 1 < capacity; ++i) {
        char value = '\0';
        if (!ReadRemoteValue(process, address + i, value)) return false;
        out[i] = value;
        if (value == '\0') return true;
    }
    out[capacity - 1] = '\0';
    return true;
}

// -------------------------------------------------------------------------
// call stub
//
// CreateRemoteThread hands the callee a single argument in RCX. DllMain and TLS
// callbacks want (hinst, reason, reserved). This stub sits in the target and
// completes the call, then mirrors RAX into a scratch slot so 64-bit return
// values survive GetExitCodeThread's 32-bit truncation.
//
//   48 83 EC 28            sub  rsp, 0x28     ; 32 shadow bytes + align for the call
//   48 C7 C2 01 00 00 00   mov  rdx, 1        ; DLL_PROCESS_ATTACH
//   4D 31 C0               xor  r8, r8        ; reserved = null
//   48 B8 <imm64>          mov  rax, callee
//   FF D0                  call rax
//   48 83 C4 28            add  rsp, 0x28
//   48 B9 <imm64>          mov  rcx, resultSlot
//   48 89 01               mov  [rcx], rax
//   31 C0                  xor  eax, eax      ; thread exit code 0
//   C3                     ret
//
// The 0x28 is not decoration. The thread is entered with RSP at 8 mod 16 and
// the return address into BaseThreadInitThunk sits at [RSP]. A callee owns the
// 32 bytes above its own RSP - its shadow space - and may write there freely.
// Subtracting only 8 would put that shadow space on top of our saved return
// address; LoadLibraryW then stomps it and the final `ret` jumps into garbage.
// 0x28 moves the shadow space below the return address and leaves RSP 16-byte
// aligned at the call site.
// -------------------------------------------------------------------------

std::vector<std::uint8_t> BuildCallStub(std::uintptr_t callee, std::uintptr_t resultSlot) {
    std::vector<std::uint8_t> stub(46, 0x00);

    stub[0]  = 0x48;
    stub[1]  = 0x83;
    stub[2]  = 0xEC;
    stub[3]  = 0x28;

    stub[4]  = 0x48;
    stub[5]  = 0xC7;
    stub[6]  = 0xC2;
    stub[7]  = 0x01;
    stub[8]  = 0x00;
    stub[9]  = 0x00;
    stub[10] = 0x00;

    stub[11] = 0x4D;
    stub[12] = 0x31;
    stub[13] = 0xC0;

    stub[14] = 0x48;
    stub[15] = 0xB8;
    std::memcpy(stub.data() + 16, &callee, sizeof(callee));

    stub[24] = 0xFF;
    stub[25] = 0xD0;

    stub[26] = 0x48;
    stub[27] = 0x83;
    stub[28] = 0xC4;
    stub[29] = 0x28;

    stub[30] = 0x48;
    stub[31] = 0xB9;
    std::memcpy(stub.data() + 32, &resultSlot, sizeof(resultSlot));

    stub[40] = 0x48;
    stub[41] = 0x89;
    stub[42] = 0x01;

    stub[43] = 0x31;
    stub[44] = 0xC0;

    stub[45] = 0xC3;

    return stub;
}

bool RunRemoteCall(HANDLE process, std::uintptr_t callee, std::uintptr_t argument, std::uint64_t& result,
                   std::wstring& error) {
    result = 0;

    void* slot = VirtualAllocEx(process, nullptr, sizeof(std::uint64_t), MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!slot) {
        error = L"VirtualAllocEx failed for the result slot (" + Hex(GetLastError()) + L")";
        return false;
    }

    const std::vector<std::uint8_t> code = BuildCallStub(callee, reinterpret_cast<std::uintptr_t>(slot));
    void*                           stub = VirtualAllocEx(process, nullptr, code.size(),
                                                          MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!stub) {
        const DWORD last = GetLastError();
        VirtualFreeEx(process, slot, 0, MEM_RELEASE);
        error = L"VirtualAllocEx failed for the call stub (" + Hex(last) + L")";
        return false;
    }

    bool ok = WriteRemote(process, reinterpret_cast<std::uintptr_t>(stub), code.data(), code.size());
    if (!ok) error = L"WriteProcessMemory failed for the call stub (" + Hex(GetLastError()) + L")";

    HANDLE thread = nullptr;
    if (ok) {
        thread = CreateRemoteThread(process, nullptr, 0, reinterpret_cast<LPTHREAD_START_ROUTINE>(stub),
                                    reinterpret_cast<LPVOID>(argument), 0, nullptr);
        if (!thread) {
            ok    = false;
            error = L"CreateRemoteThread failed (" + Hex(GetLastError()) + L")";
        }
    }

    bool timedOut = false;
    if (ok) {
        const DWORD wait = WaitForSingleObject(thread, kRemoteCallTimeoutMs);
        if (wait == WAIT_TIMEOUT) {
            ok       = false;
            timedOut = true;
            error    = L"the remote call did not return inside the timeout";
        } else if (wait != WAIT_OBJECT_0) {
            ok    = false;
            error = L"waiting on the remote call failed (" + Hex(GetLastError()) + L")";
        }
    }

    if (ok) {
        // The stub always ends with eax = 0. Anything else means the thread died
        // inside the call - an access violation, an unaligned stack fault, or a
        // module that took the process down.
        DWORD threadExit = 0;
        if (!GetExitCodeThread(thread, &threadExit)) {
            ok    = false;
            error = L"GetExitCodeThread failed (" + Hex(GetLastError()) + L")";
        } else if (threadExit != 0) {
            ok    = false;
            timedOut = true; // thread state unknown, keep its memory alive
            error = L"the remote call thread ended with code " + Hex(threadExit);
        }
    }

    if (ok) {
        if (!ReadRemoteValue(process, reinterpret_cast<std::uintptr_t>(slot), result)) {
            ok    = false;
            error = L"reading the remote call result failed (" + Hex(GetLastError()) + L")";
        }
    }

    if (thread) CloseHandle(thread);

    // On a timeout the target thread may still be inside that stub. Freeing it
    // would hand the target a dangling instruction pointer, so it is leaked
    // instead - the process is either dead or wedged at that point anyway.
    if (!timedOut) {
        VirtualFreeEx(process, stub, 0, MEM_RELEASE);
        VirtualFreeEx(process, slot, 0, MEM_RELEASE);
    }

    return ok;
}

// -------------------------------------------------------------------------
// RAII for remote allocations
// -------------------------------------------------------------------------

struct RemoteBuffer {
    HANDLE process = nullptr;
    void*  address = nullptr;

    RemoteBuffer() = default;
    RemoteBuffer(const RemoteBuffer&) = delete;
    RemoteBuffer& operator=(const RemoteBuffer&) = delete;

    ~RemoteBuffer() {
        if (process && address) VirtualFreeEx(process, address, 0, MEM_RELEASE);
    }

    bool Allocate(HANDLE target, std::size_t size, DWORD protection) {
        process = target;
        address = VirtualAllocEx(process, nullptr, size, MEM_COMMIT | MEM_RESERVE, protection);
        return address != nullptr;
    }
};

struct RemoteImage {
    HANDLE process = nullptr;
    void*  address = nullptr;
    bool   keep    = false;

    RemoteImage() = default;
    RemoteImage(const RemoteImage&) = delete;
    RemoteImage& operator=(const RemoteImage&) = delete;

    ~RemoteImage() {
        if (process && address && !keep) VirtualFreeEx(process, address, 0, MEM_RELEASE);
    }
};

// -------------------------------------------------------------------------
// export resolution, performed against the target's own memory
// -------------------------------------------------------------------------

std::uintptr_t RemoteLoadLibrary(HANDLE process, const char* moduleName, std::wstring& error);
std::uintptr_t ResolveExport(HANDLE process, std::uintptr_t moduleBase, const char* name, WORD ordinal,
                             bool byOrdinal, int depth);

// Function address inside `moduleBase`, valid in the target. Forwarders are
// followed through the target's own module list, so a module that is loaded at a
// different base than in the loader resolves correctly.
std::uintptr_t ResolveExport(HANDLE process, std::uintptr_t moduleBase, const char* name, WORD ordinal,
                             bool byOrdinal, int depth) {
    if (depth > 8 || moduleBase == 0) return 0;

    IMAGE_DOS_HEADER dos{};
    if (!ReadRemoteValue(process, moduleBase, dos) || dos.e_magic != IMAGE_DOS_SIGNATURE) return 0;

    IMAGE_NT_HEADERS64 headers{};
    if (!ReadRemoteValue(process, moduleBase + static_cast<std::uintptr_t>(dos.e_lfanew), headers)) return 0;
    if (headers.Signature != IMAGE_NT_SIGNATURE) return 0;

    const IMAGE_DATA_DIRECTORY& dir = headers.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
    if (dir.VirtualAddress == 0 || dir.Size == 0) return 0;

    IMAGE_EXPORT_DIRECTORY exports{};
    if (!ReadRemoteValue(process, moduleBase + dir.VirtualAddress, exports)) return 0;

    std::uintptr_t hit = 0;

    if (byOrdinal) {
        if (ordinal < exports.Base) return 0;
        const DWORD index = static_cast<DWORD>(ordinal) - exports.Base;
        if (index >= exports.NumberOfFunctions) return 0;
        DWORD rva = 0;
        if (!ReadRemoteValue(process, moduleBase + exports.AddressOfFunctions + static_cast<std::uintptr_t>(index) * 4ull, rva)) return 0;
        hit = rva ? moduleBase + rva : 0;
    } else {
        if (!name) return 0;
        for (DWORD i = 0; i < exports.NumberOfNames; ++i) {
            DWORD nameRva = 0;
            if (!ReadRemoteValue(process,
                                 moduleBase + exports.AddressOfNames + static_cast<std::uintptr_t>(i) * 4ull, nameRva)) {
                return 0;
            }

            char symbol[256]{};
            if (!ReadRemoteAnsiString(process, moduleBase + nameRva, symbol, sizeof(symbol))) return 0;
            if (std::strcmp(symbol, name) != 0) continue;

            WORD tableIndex = 0;
            if (!ReadRemoteValue(process,
                                 moduleBase + exports.AddressOfNameOrdinals + static_cast<std::uintptr_t>(i) * 2ull,
                                 tableIndex)) {
                return 0;
            }

            DWORD rva = 0;
            if (!ReadRemoteValue(process,
                                 moduleBase + exports.AddressOfFunctions + static_cast<std::uintptr_t>(tableIndex) * 4ull,
                                 rva)) {
                return 0;
            }
            hit = rva ? moduleBase + rva : 0;
            break;
        }
    }

    if (hit == 0) return 0;

    // A resolved RVA that lands inside the export directory is a forwarder string.
    const std::uintptr_t dirBegin = moduleBase + dir.VirtualAddress;
    const std::uintptr_t dirEnd   = dirBegin + dir.Size;
    if (hit >= dirBegin && hit < dirEnd) {
        char forwarder[256]{};
        if (!ReadRemoteAnsiString(process, hit, forwarder, sizeof(forwarder))) return 0;

        char* dot = std::strchr(forwarder, '.');
        if (!dot) return 0;
        *dot = '\0';

        std::string libraryName(forwarder);
        libraryName += ".dll";

        std::wstring   error;
        std::uintptr_t forwardBase = RemoteLoadLibrary(process, libraryName.c_str(), error);
        if (forwardBase == 0) return 0;

        const char* target = dot + 1;
        if (target[0] == '#') {
            return ResolveExport(process, forwardBase, nullptr, static_cast<WORD>(std::atoi(target + 1)), true,
                                 depth + 1);
        }
        return ResolveExport(process, forwardBase, target, 0, false, depth + 1);
    }

    return hit;
}

// LoadLibraryA inside the target. The returned HMODULE is the target's base, not
// the loader's, which is what makes the rest of the import walk correct.
std::uintptr_t RemoteLoadLibrary(HANDLE process, const char* moduleName, std::wstring& error) {
    const ModuleInfo localKernel32  = GetRemoteModule(GetCurrentProcess(), L"kernel32.dll");
    const ModuleInfo remoteKernel32 = GetRemoteModule(process, L"kernel32.dll");
    if (!localKernel32.valid || !remoteKernel32.valid) {
        error = L"kernel32.dll could not be located in one of the two processes";
        return 0;
    }

    const auto localLoadLibrary =
        reinterpret_cast<std::uintptr_t>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "LoadLibraryA"));
    if (localLoadLibrary == 0) {
        error = L"kernel32!LoadLibraryA was not found";
        return 0;
    }

    const std::uintptr_t remoteLoadLibrary = remoteKernel32.base + (localLoadLibrary - localKernel32.base);

    const std::size_t length = std::strlen(moduleName) + 1;
    RemoteBuffer      nameBuffer;
    if (!nameBuffer.Allocate(process, length, PAGE_READWRITE)) {
        error = L"VirtualAllocEx failed for a module name (" + Hex(GetLastError()) + L")";
        return 0;
    }
    if (!WriteRemote(process, reinterpret_cast<std::uintptr_t>(nameBuffer.address), moduleName, length)) {
        error = L"WriteProcessMemory failed for a module name (" + Hex(GetLastError()) + L")";
        return 0;
    }

    std::uint64_t moduleBase = 0;
    if (!RunRemoteCall(process, remoteLoadLibrary, reinterpret_cast<std::uintptr_t>(nameBuffer.address), moduleBase,
                       error)) {
        return 0;
    }

    return static_cast<std::uintptr_t>(moduleBase);
}

// -------------------------------------------------------------------------
// injection strategies
// -------------------------------------------------------------------------

bool ReadWholeFile(const std::wstring& path, std::vector<std::uint8_t>& out) {
    out.clear();

    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;

    LARGE_INTEGER size{};
    bool          ok = GetFileSizeEx(file, &size) != FALSE;
    if (ok) ok = (size.QuadPart > 0) && (static_cast<unsigned long long>(size.QuadPart) <= kMaxImageSize);

    if (ok) {
        out.resize(static_cast<std::size_t>(size.QuadPart));
        DWORD read = 0;
        ok = ReadFile(file, out.data(), static_cast<DWORD>(out.size()), &read, nullptr) != FALSE && read == out.size();
    }

    CloseHandle(file);
    if (!ok) out.clear();
    return ok;
}

DWORD SectionProtection(DWORD characteristics) {
    const bool executable = (characteristics & IMAGE_SCN_MEM_EXECUTE) != 0;
    const bool readable   = (characteristics & IMAGE_SCN_MEM_READ) != 0;
    const bool writable   = (characteristics & IMAGE_SCN_MEM_WRITE) != 0;

    if (executable) {
        if (writable) return PAGE_EXECUTE_READWRITE;
        if (readable) return PAGE_EXECUTE_READ;
        return PAGE_EXECUTE;
    }
    if (writable) return PAGE_READWRITE;
    return PAGE_READONLY;
}

InjectResult InjectLoadLibrary(HANDLE process, const std::wstring& dllPath, const InjectLog& log) {
    InjectResult result;

    const ModuleInfo localKernel32  = GetRemoteModule(GetCurrentProcess(), L"kernel32.dll");
    const ModuleInfo remoteKernel32 = GetRemoteModule(process, L"kernel32.dll");
    if (!localKernel32.valid || !remoteKernel32.valid) {
        result.message = L"kernel32.dll could not be located in one of the two processes";
        return result;
    }

    const auto localLoadLibrary =
        reinterpret_cast<std::uintptr_t>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "LoadLibraryW"));
    if (localLoadLibrary == 0) {
        result.message = L"kernel32!LoadLibraryW was not found";
        return result;
    }

    const std::uintptr_t remoteLoadLibrary = remoteKernel32.base + (localLoadLibrary - localKernel32.base);

    const std::size_t pathBytes = (dllPath.size() + 1) * sizeof(wchar_t);
    RemoteBuffer      pathBuffer;
    if (!pathBuffer.Allocate(process, pathBytes, PAGE_READWRITE)) {
        result.message = L"VirtualAllocEx failed for the payload path (" + Hex(GetLastError()) + L")";
        return result;
    }
    if (!WriteRemote(process, reinterpret_cast<std::uintptr_t>(pathBuffer.address), dllPath.c_str(), pathBytes)) {
        result.message = L"WriteProcessMemory failed for the payload path (" + Hex(GetLastError()) + L")";
        return result;
    }

    log(L"calling LoadLibraryW in the target");

    std::uint64_t moduleBase = 0;
    std::wstring  error;
    if (!RunRemoteCall(process, remoteLoadLibrary, reinterpret_cast<std::uintptr_t>(pathBuffer.address), moduleBase,
                       error)) {
        result.message = L"LoadLibraryW call failed: " + error;
        return result;
    }

    if (moduleBase == 0) {
        result.message = L"LoadLibraryW returned null inside the target - the module refused to load there";
        return result;
    }

    result.ok         = true;
    result.moduleBase = static_cast<std::uintptr_t>(moduleBase);
    result.message    = L"module loaded at " + Hex(moduleBase) + L" in the target";
    return result;
}

InjectResult InjectManualMap(HANDLE process, const std::wstring& dllPath, const InjectLog& log) {
    InjectResult result;

    std::vector<std::uint8_t> file;
    if (!ReadWholeFile(dllPath, file)) {
        result.message = L"cannot read the payload file: " + dllPath;
        return result;
    }
    if (file.size() < sizeof(IMAGE_DOS_HEADER)) {
        result.message = L"payload is smaller than a DOS header";
        return result;
    }

    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(file.data());
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) {
        result.message = L"payload has no MZ signature";
        return result;
    }

    const std::size_t ntOffset = static_cast<std::size_t>(dos->e_lfanew);
    if (ntOffset < sizeof(IMAGE_DOS_HEADER) || ntOffset + sizeof(IMAGE_NT_HEADERS64) > file.size()) {
        result.message = L"payload NT header offset falls outside the file";
        return result;
    }

    const auto* headers = reinterpret_cast<const IMAGE_NT_HEADERS64*>(file.data() + ntOffset);
    if (headers->Signature != IMAGE_NT_SIGNATURE) {
        result.message = L"payload has no PE signature";
        return result;
    }
    if (headers->FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64) {
        result.message = L"payload is not an x64 image (machine " +
                         Hex(headers->FileHeader.Machine) + L")";
        return result;
    }
    if (headers->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) {
        result.message = L"payload optional header is not PE32+";
        return result;
    }

    const IMAGE_OPTIONAL_HEADER64& optional = headers->OptionalHeader;
    if (optional.SizeOfImage == 0 || optional.SizeOfHeaders == 0) {
        result.message = L"payload declares an empty image";
        return result;
    }
    if (optional.SizeOfHeaders > file.size()) {
        result.message = L"payload SizeOfHeaders exceeds the file";
        return result;
    }

    RemoteImage image;
    image.process = process;
    image.address = VirtualAllocEx(process, reinterpret_cast<LPVOID>(static_cast<std::uintptr_t>(optional.ImageBase)),
                                   optional.SizeOfImage, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!image.address) {
        log(L"preferred base is busy, letting the target pick an address");
        image.address = VirtualAllocEx(process, nullptr, optional.SizeOfImage, MEM_COMMIT | MEM_RESERVE,
                                       PAGE_READWRITE);
    }
    if (!image.address) {
        result.message = L"VirtualAllocEx failed for the image (" + Hex(GetLastError()) + L")";
        return result;
    }

    const std::uintptr_t base = reinterpret_cast<std::uintptr_t>(image.address);
    log(L"image mapped at " + Hex(base));

    if (!WriteRemote(process, base, file.data(), optional.SizeOfHeaders)) {
        result.message = L"WriteProcessMemory failed for the headers (" + Hex(GetLastError()) + L")";
        return result;
    }

    const IMAGE_SECTION_HEADER* section = IMAGE_FIRST_SECTION(headers);
    for (WORD i = 0; i < headers->FileHeader.NumberOfSections; ++i) {
        if (section[i].SizeOfRawData == 0) continue;

        const std::size_t rawEnd = static_cast<std::size_t>(section[i].PointerToRawData) + section[i].SizeOfRawData;
        if (rawEnd > file.size()) {
            result.message = L"section " + std::to_wstring(i) + L" points past the end of the file";
            return result;
        }

        const std::uintptr_t destination = base + section[i].VirtualAddress;
        if (!WriteRemote(process, destination, file.data() + section[i].PointerToRawData, section[i].SizeOfRawData)) {
            result.message = L"WriteProcessMemory failed for section " + std::to_wstring(i) + L" (" +
                             Hex(GetLastError()) + L")";
            return result;
        }
    }

    // ---- relocations ----
    const std::uintptr_t delta = base - static_cast<std::uintptr_t>(optional.ImageBase);
    if (delta != 0) {
        const IMAGE_DATA_DIRECTORY& relocationsDir = optional.DataDirectory[IMAGE_DIRECTORY_ENTRY_BASERELOC];
        if (relocationsDir.VirtualAddress == 0 || relocationsDir.Size == 0) {
            log(L"warning: the image needs relocation but ships no relocation table");
        } else {
            std::size_t processed  = 0;
            std::size_t applied    = 0;
            std::size_t skipped    = 0;

            while (processed + sizeof(IMAGE_BASE_RELOCATION) <= relocationsDir.Size) {
                IMAGE_BASE_RELOCATION block{};
                if (!ReadRemoteValue(process, base + relocationsDir.VirtualAddress + processed, block)) {
                    result.message = L"reading a relocation block failed";
                    return result;
                }
                if (block.SizeOfBlock <= sizeof(IMAGE_BASE_RELOCATION)) break;

                const std::size_t count = (block.SizeOfBlock - sizeof(IMAGE_BASE_RELOCATION)) / sizeof(WORD);
                std::vector<WORD> entries(count);
                if (count > 0 &&
                    !ReadRemote(process,
                                base + relocationsDir.VirtualAddress + processed + sizeof(IMAGE_BASE_RELOCATION),
                                entries.data(), count * sizeof(WORD))) {
                    result.message = L"reading relocation entries failed";
                    return result;
                }

                for (WORD entry : entries) {
                    const WORD type   = static_cast<WORD>(entry >> 12);
                    const WORD offset = static_cast<WORD>(entry & 0x0FFF);
                    if (type == IMAGE_REL_BASED_ABSOLUTE) continue;

                    if (type != IMAGE_REL_BASED_DIR64) {
                        ++skipped;
                        continue;
                    }

                    const std::uintptr_t slotAddress = base + block.VirtualAddress + offset;
                    std::uint64_t        value       = 0;
                    if (!ReadRemoteValue(process, slotAddress, value)) {
                        result.message = L"reading a relocation target failed at " + Hex(slotAddress);
                        return result;
                    }
                    value += delta;
                    if (!WriteRemote(process, slotAddress, &value, sizeof(value))) {
                        result.message = L"writing a relocation target failed at " + Hex(slotAddress);
                        return result;
                    }
                    ++applied;
                }

                processed += block.SizeOfBlock;
            }

            log(L"relocations applied: " + std::to_wstring(applied) + L", unsupported skipped: " +
                std::to_wstring(skipped));
            if (skipped != 0) {
                result.message = L"image uses relocation types this mapper does not handle (" +
                                 std::to_wstring(skipped) + L" entries)";
                return result;
            }
        }
    }

    // ---- imports ----
    const IMAGE_DATA_DIRECTORY& importsDir = optional.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (importsDir.VirtualAddress != 0 && importsDir.Size != 0) {
        std::size_t moduleCount   = 0;
        std::size_t functionCount = 0;
        std::size_t missing       = 0;

        for (std::size_t index = 0;; ++index) {
            IMAGE_IMPORT_DESCRIPTOR descriptor{};
            const std::uintptr_t descriptorAddress =
                base + importsDir.VirtualAddress + index * sizeof(IMAGE_IMPORT_DESCRIPTOR);
            if (!ReadRemoteValue(process, descriptorAddress, descriptor)) {
                result.message = L"reading an import descriptor failed";
                return result;
            }
            if (descriptor.Name == 0 && descriptor.FirstThunk == 0 && descriptor.OriginalFirstThunk == 0) break;
            if (index > 1024) {
                result.message = L"import descriptor count is implausible";
                return result;
            }

            char moduleName[256]{};
            if (!ReadRemoteAnsiString(process, base + descriptor.Name, moduleName, sizeof(moduleName))) {
                result.message = L"reading an import module name failed";
                return result;
            }

            std::wstring   loadError;
            const std::uintptr_t moduleBase = RemoteLoadLibrary(process, moduleName, loadError);
            if (moduleBase == 0) {
                result.message = L"loading import module " + WidenAscii(moduleName) + L" in the target failed";
                return result;
            }
            ++moduleCount;

            const std::uintptr_t lookupRva =
                descriptor.OriginalFirstThunk != 0 ? descriptor.OriginalFirstThunk : descriptor.FirstThunk;

            for (std::size_t slot = 0;; ++slot) {
                std::uint64_t entry = 0;
                if (!ReadRemoteValue(process, base + lookupRva + slot * sizeof(std::uint64_t), entry)) {
                    result.message = L"reading an import thunk failed";
                    return result;
                }
                if (entry == 0) break;
                if (slot > 65536) {
                    result.message = L"import thunk count is implausible";
                    return result;
                }

                std::uintptr_t resolved = 0;
                if ((entry & IMAGE_ORDINAL_FLAG64) != 0) {
                    resolved = ResolveExport(process, moduleBase, nullptr, static_cast<WORD>(entry & 0xFFFF), true, 0);
                } else {
                    char symbolName[256]{};
                    if (!ReadRemoteAnsiString(process, base + (entry & 0x7FFFFFFFull) + 2, symbolName,
                                              sizeof(symbolName))) {
                        result.message = L"reading an import symbol name failed";
                        return result;
                    }
                    resolved = ResolveExport(process, moduleBase, symbolName, 0, false, 0);
                }

                if (resolved == 0) {
                    ++missing;
                    continue;
                }

                if (!WriteRemote(process, base + descriptor.FirstThunk + slot * sizeof(std::uint64_t), &resolved,
                                 sizeof(resolved))) {
                    result.message = L"writing a resolved import failed";
                    return result;
                }
                ++functionCount;
            }
        }

        log(L"imports bound: " + std::to_wstring(functionCount) + L" functions across " +
            std::to_wstring(moduleCount) + L" modules");

        if (missing != 0) {
            result.message = L"unresolved imports: " + std::to_wstring(missing) + L" - mapping aborted before the entry point";
            return result;
        }
    }

    // ---- section protections ----
    for (WORD i = 0; i < headers->FileHeader.NumberOfSections; ++i) {
        const DWORD size = section[i].Misc.VirtualSize > section[i].SizeOfRawData ? section[i].Misc.VirtualSize
                                                                                : section[i].SizeOfRawData;
        if (size == 0) continue;

        DWORD previous = 0;
        if (!VirtualProtectEx(process, reinterpret_cast<LPVOID>(base + section[i].VirtualAddress), size,
                              SectionProtection(section[i].Characteristics), &previous)) {
            result.message = L"VirtualProtectEx failed for section " + std::to_wstring(i) + L" (" +
                             Hex(GetLastError()) + L")";
            return result;
        }
    }

    DWORD previous = 0;
    if (!VirtualProtectEx(process, image.address, optional.SizeOfHeaders, PAGE_READONLY, &previous)) {
        result.message = L"VirtualProtectEx failed for the headers (" + Hex(GetLastError()) + L")";
        return result;
    }

    // ---- TLS callbacks ----
    const IMAGE_DATA_DIRECTORY& tlsDir = optional.DataDirectory[IMAGE_DIRECTORY_ENTRY_TLS];
    std::vector<std::uintptr_t> tlsCallbacks;

    if (tlsDir.VirtualAddress != 0 && tlsDir.Size >= sizeof(IMAGE_TLS_DIRECTORY64)) {
        IMAGE_TLS_DIRECTORY64 tls{};
        if (!ReadRemoteValue(process, base + tlsDir.VirtualAddress, tls)) {
            result.message = L"reading the TLS directory failed";
            return result;
        }

        if (tls.AddressOfCallBacks != 0) {
            for (std::size_t index = 0; index < 64; ++index) {
                std::uintptr_t callback = 0;
                if (!ReadRemoteValue(process, static_cast<std::uintptr_t>(tls.AddressOfCallBacks) +
                                                 index * sizeof(std::uintptr_t), callback)) {
                    break;
                }
                if (callback == 0) break;
                tlsCallbacks.push_back(callback);
            }
        }
    }

    for (std::uintptr_t callback : tlsCallbacks) {
        std::uint64_t unused = 0;
        std::wstring  error;
        if (!RunRemoteCall(process, callback, base, unused, error)) {
            result.message = L"a TLS callback failed: " + error;
            return result;
        }
    }
    if (!tlsCallbacks.empty()) {
        log(L"TLS callbacks run: " + std::to_wstring(tlsCallbacks.size()));
    }

    // ---- entry point ----
    if (optional.AddressOfEntryPoint != 0) {
        const std::uintptr_t entry = base + optional.AddressOfEntryPoint;
        std::uint64_t        entryResult = 0;
        std::wstring         error;

        log(L"calling DllMain at " + Hex(entry));
        if (!RunRemoteCall(process, entry, base, entryResult, error)) {
            result.message = L"DllMain call failed: " + error;
            return result;
        }
        if (entryResult == 0) {
            result.message = L"DllMain returned FALSE at " + Hex(base);
            return result;
        }
    }

    image.keep = true;

    result.ok         = true;
    result.moduleBase = base;
    result.message    = L"image mapped at " + Hex(base) + L", entry point returned";
    return result;
}

} // namespace
const char* InjectMethodName(InjectMethod method) {
    switch (method) {
    case InjectMethod::LoadLibrary:  return "LoadLibrary (standard)";
    case InjectMethod::LdrLoadDll:   return "LdrLoadDll (ntdll stub)";
    case InjectMethod::ThreadHijack: return "thread hijacking";
    case InjectMethod::ManualMap:    return "manual map";
    }
    return "unknown";
}

namespace {

// Minimal x64 emitters. Every stub below is short enough to spell out byte by
// byte, which keeps the encodings visible next to the instruction they mean.
struct Stub {
    std::vector<std::uint8_t> code;

    void Bytes(std::initializer_list<std::uint8_t> bytes) {
        code.insert(code.end(), bytes.begin(), bytes.end());
    }

    void Imm64(std::uint64_t value) {
        for (int index = 0; index < 8; ++index) {
            code.push_back(static_cast<std::uint8_t>((value >> (index * 8)) & 0xFFu));
        }
    }

    // mov r64, imm64 with the caller supplying the REX byte and the B8+reg opcode.
    void MovRegImm(std::uint8_t rex, std::uint8_t opcode, std::uint64_t value) {
        code.push_back(rex);
        code.push_back(opcode);
        Imm64(value);
    }
};

// UNICODE_STRING as the target lays it out on x64: two USHORTs, four bytes of
// padding, then the buffer pointer.
struct RemoteUnicodeString {
    std::uint16_t length         = 0;
    std::uint16_t maximumLength  = 0;
    std::uint32_t padding        = 0;
    std::uint64_t buffer         = 0;
};

struct ListEntry {
    std::uintptr_t flink = 0;
    std::uintptr_t blink = 0;
};

} // namespace

// -------------------------------------------------------------------------
// LdrLoadDll injection: the ntdll entry point, called from a stub we place in
// the target. No LoadLibrary frame appears on the target's stack.
// -------------------------------------------------------------------------
InjectResult InjectLdrLoadDll(HANDLE process, const std::wstring& dllPath, const InjectLog& log) {
    InjectResult result;

    const HMODULE    localNtdll      = GetModuleHandleW(L"ntdll.dll");
    const ModuleInfo localNtdllInfo  = GetRemoteModule(GetCurrentProcess(), L"ntdll.dll");
    const ModuleInfo remoteNtdllInfo = GetRemoteModule(process, L"ntdll.dll");
    if (localNtdll == nullptr || !localNtdllInfo.valid || !remoteNtdllInfo.valid) {
        result.message = L"ntdll.dll could not be located in one of the two processes";
        return result;
    }

    const auto localLdrLoadDll = reinterpret_cast<std::uintptr_t>(GetProcAddress(localNtdll, "LdrLoadDll"));
    if (localLdrLoadDll == 0) {
        result.message = L"ntdll!LdrLoadDll is not exported on this Windows build";
        return result;
    }

    const std::uintptr_t remoteLdrLoadDll = remoteNtdllInfo.base + (localLdrLoadDll - localNtdllInfo.base);
    log(L"ntdll!LdrLoadDll at " + Hex(remoteLdrLoadDll));

    const std::size_t pathBytes     = (dllPath.size() + 1) * sizeof(wchar_t);
    const std::size_t nameOffset    = (pathBytes + 15u) & ~static_cast<std::size_t>(15u);
    const std::size_t handleOffset  = nameOffset + sizeof(RemoteUnicodeString);
    const std::size_t statusOffset  = handleOffset + sizeof(std::uint64_t);
    const std::size_t totalSize     = statusOffset + sizeof(std::uint64_t);

    RemoteBuffer block;
    if (!block.Allocate(process, totalSize, PAGE_READWRITE)) {
        result.message = L"VirtualAllocEx failed for the LdrLoadDll block (" + Hex(GetLastError()) + L")";
        return result;
    }

    const std::uintptr_t base       = reinterpret_cast<std::uintptr_t>(block.address);
    const std::uintptr_t pathAddr   = base;
    const std::uintptr_t nameAddr   = base + nameOffset;
    const std::uintptr_t handleAddr = base + handleOffset;
    const std::uintptr_t statusAddr = base + statusOffset;

    RemoteUnicodeString name;
    name.length        = static_cast<std::uint16_t>(dllPath.size() * sizeof(wchar_t));
    name.maximumLength = static_cast<std::uint16_t>(name.length + sizeof(wchar_t));
    name.buffer        = pathAddr;

    if (!WriteRemote(process, pathAddr, dllPath.c_str(), pathBytes) ||
        !WriteRemote(process, nameAddr, &name, sizeof(name))) {
        result.message = L"WriteProcessMemory failed for the LdrLoadDll parameters";
        return result;
    }

    Stub stub;
    stub.Bytes({0x48, 0x83, 0xEC, 0x28});          // sub rsp, 0x28 - shadow space, RSP 16-aligned at the call
    stub.Bytes({0x48, 0x31, 0xC9});                // xor rcx, rcx - DllPath (use the default search order)
    stub.Bytes({0x48, 0x31, 0xD2});                // xor rdx, rdx - DllCharacteristics
    stub.MovRegImm(0x49, 0xB8, nameAddr);          // mov r8, &UNICODE_STRING
    stub.MovRegImm(0x49, 0xB9, handleAddr);        // mov r9, &DllHandle
    stub.MovRegImm(0x48, 0xB8, remoteLdrLoadDll);  // mov rax, ntdll!LdrLoadDll
    stub.Bytes({0xFF, 0xD0});                      // call rax
    stub.MovRegImm(0x48, 0xB9, statusAddr);        // mov rcx, &status
    stub.Bytes({0x48, 0x89, 0x01});                // mov [rcx], rax - NTSTATUS
    stub.Bytes({0x48, 0x83, 0xC4, 0x28});          // add rsp, 0x28
    stub.Bytes({0x31, 0xC0});                      // xor eax, eax - clean thread exit code
    stub.Bytes({0xC3});                            // ret

    void* codeBlock = VirtualAllocEx(process, nullptr, stub.code.size(), MEM_COMMIT | MEM_RESERVE,
                                     PAGE_EXECUTE_READWRITE);
    if (!codeBlock) {
        result.message = L"VirtualAllocEx failed for the LdrLoadDll stub (" + Hex(GetLastError()) + L")";
        return result;
    }

    if (!WriteRemote(process, reinterpret_cast<std::uintptr_t>(codeBlock), stub.code.data(), stub.code.size())) {
        VirtualFreeEx(process, codeBlock, 0, MEM_RELEASE);
        result.message = L"WriteProcessMemory failed for the LdrLoadDll stub";
        return result;
    }

    log(L"calling ntdll!LdrLoadDll in the target");

    HANDLE thread = CreateRemoteThread(process, nullptr, 0,
                                       reinterpret_cast<LPTHREAD_START_ROUTINE>(codeBlock), nullptr, 0, nullptr);
    if (!thread) {
        VirtualFreeEx(process, codeBlock, 0, MEM_RELEASE);
        result.message = L"CreateRemoteThread failed (" + Hex(GetLastError()) + L")";
        return result;
    }

    bool alive = true;
    if (WaitForSingleObject(thread, kRemoteCallTimeoutMs) != WAIT_OBJECT_0) {
        alive = false; // the target thread may still be inside the stub - leak it, never free it
    }

    DWORD threadExit = 0;
    if (alive && (!GetExitCodeThread(thread, &threadExit) || threadExit != 0)) {
        alive = false;
        result.message = L"the LdrLoadDll thread died inside the call (exit " + Hex(threadExit) + L")";
    }

    std::uint64_t handle  = 0;
    std::uint64_t status  = 0;
    if (alive) {
        ReadRemoteValue(process, handleAddr, handle);
        ReadRemoteValue(process, statusAddr, status);
    }

    CloseHandle(thread);
    if (alive) VirtualFreeEx(process, codeBlock, 0, MEM_RELEASE);

    if (!alive) {
        if (result.message.empty()) result.message = L"the LdrLoadDll call did not return inside the timeout";
        return result;
    }

    if (handle == 0) {
        result.message = L"LdrLoadDll returned STATUS " + Hex(status) + L" and no module handle";
        return result;
    }

    result.ok         = true;
    result.moduleBase = static_cast<std::uintptr_t>(handle);
    result.message    = L"module loaded through ntdll!LdrLoadDll at " + Hex(handle);
    return result;
}

// -------------------------------------------------------------------------
// Thread hijacking: a suspended thread's RIP is redirected into a stub in a page
// we own. The stub saves every general register and the flags, calls LoadLibraryW
// for the payload, publishes the module handle, then restores the register set and
// jumps back to the instruction the thread was about to run. The call itself uses
// the thread's own stack, so stack growth and exception handling behave exactly as
// the process expects.
// -------------------------------------------------------------------------
InjectResult InjectThreadHijack(HANDLE process, const std::wstring& dllPath, const InjectLog& log) {
    InjectResult result;

    const ModuleInfo localKernel32  = GetRemoteModule(GetCurrentProcess(), L"kernel32.dll");
    const ModuleInfo remoteKernel32 = GetRemoteModule(process, L"kernel32.dll");
    if (!localKernel32.valid || !remoteKernel32.valid) {
        result.message = L"kernel32.dll could not be located in one of the two processes";
        return result;
    }

    const auto localLoadLibrary = reinterpret_cast<std::uintptr_t>(
        GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "LoadLibraryW"));
    if (localLoadLibrary == 0) {
        result.message = L"kernel32!LoadLibraryW was not found";
        return result;
    }
    const std::uintptr_t remoteLoadLibrary = remoteKernel32.base + (localLoadLibrary - localKernel32.base);

    const DWORD pid = GetProcessId(process);
    if (pid == 0) {
        result.message = L"the target process id could not be read";
        return result;
    }

    DWORD  targetThread = 0;
    HANDLE snapshot     = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snapshot == INVALID_HANDLE_VALUE) {
        result.message = L"CreateToolhelp32Snapshot failed for the thread list (" + Hex(GetLastError()) + L")";
        return result;
    }
    THREADENTRY32 entry{};
    entry.dwSize = sizeof(entry);
    if (Thread32First(snapshot, &entry)) {
        do {
            if (entry.th32OwnerProcessID == pid) {
                targetThread = entry.th32ThreadID;
                break;
            }
        } while (Thread32Next(snapshot, &entry));
    }
    CloseHandle(snapshot);

    if (targetThread == 0) {
        result.message = L"the target has no thread to hijack";
        return result;
    }

    HANDLE thread = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_SET_CONTEXT, FALSE, targetThread);
    if (!thread) {
        result.message = L"OpenThread failed (" + Hex(GetLastError()) + L") - the thread may have exited";
        return result;
    }

    if (SuspendThread(thread) == static_cast<DWORD>(-1)) {
        CloseHandle(thread);
        result.message = L"SuspendThread failed (" + Hex(GetLastError()) + L")";
        return result;
    }

    CONTEXT context{};
    context.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
    if (!GetThreadContext(thread, &context)) {
        ResumeThread(thread);
        CloseHandle(thread);
        result.message = L"GetThreadContext failed (" + Hex(GetLastError()) + L")";
        return result;
    }

    log(L"hijacking thread " + std::to_wstring(targetThread) + L" at RIP " + Hex(context.Rip));

    // +0x00 module handle, +0x08 "the call returned", +0x10 "the thread is on its
    // way back", +0x18 unused padding.
    constexpr std::size_t kFlagSize  = 32;
    const std::size_t     pathBytes  = (dllPath.size() + 1) * sizeof(wchar_t);

    void* pathBlock = VirtualAllocEx(process, nullptr, pathBytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    void* flagBlock = VirtualAllocEx(process, nullptr, kFlagSize, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);

    auto release = [&]() {
        if (pathBlock) VirtualFreeEx(process, pathBlock, 0, MEM_RELEASE);
        if (flagBlock) VirtualFreeEx(process, flagBlock, 0, MEM_RELEASE);
        pathBlock = flagBlock = nullptr;
    };

    if (!pathBlock || !flagBlock) {
        release();
        ResumeThread(thread);
        CloseHandle(thread);
        result.message = L"VirtualAllocEx failed for the hijack buffers (" + Hex(GetLastError()) + L")";
        return result;
    }

    if (!WriteRemote(process, reinterpret_cast<std::uintptr_t>(pathBlock), dllPath.c_str(), pathBytes)) {
        release();
        ResumeThread(thread);
        CloseHandle(thread);
        result.message = L"WriteProcessMemory failed for the payload path";
        return result;
    }

    const std::uintptr_t pathAddr  = reinterpret_cast<std::uintptr_t>(pathBlock);
    const std::uintptr_t flagAddr  = reinterpret_cast<std::uintptr_t>(flagBlock);

    // The thread keeps its own RSP. Everything below that pointer is unused stack,
    // so the pushes land in memory the thread would have used for its next call
    // anyway, and the stack-limit bookkeeping in the TEB stays valid - which is
    // what lets an exception inside DllMain unwind normally. Fifteen pushes plus
    // pushfq is 128 bytes, a multiple of 16, so the alignment at the call is
    // decided entirely by the alignment the thread was interrupted with.
    const std::uint8_t shadow = (context.Rsp % 16u == 8u) ? 0x28 : 0x20;

    Stub stub;
    stub.Bytes({0x50});             // push rax
    stub.Bytes({0x51});             // push rcx
    stub.Bytes({0x52});             // push rdx
    stub.Bytes({0x53});             // push rbx
    stub.Bytes({0x55});             // push rbp
    stub.Bytes({0x56});             // push rsi
    stub.Bytes({0x57});             // push rdi
    stub.Bytes({0x41, 0x50});       // push r8
    stub.Bytes({0x41, 0x51});       // push r9
    stub.Bytes({0x41, 0x52});       // push r10
    stub.Bytes({0x41, 0x53});       // push r11
    stub.Bytes({0x41, 0x54});       // push r12
    stub.Bytes({0x41, 0x55});       // push r13
    stub.Bytes({0x41, 0x56});       // push r14
    stub.Bytes({0x41, 0x57});       // push r15
    stub.Bytes({0x9C});             // pushfq
    stub.Bytes({0x48, 0x83, 0xEC, shadow}); // sub rsp, 0x20 or 0x28 - home space, 16-aligned at the call
    stub.MovRegImm(0x48, 0xB9, pathAddr);         // mov rcx, path
    stub.MovRegImm(0x48, 0xB8, remoteLoadLibrary); // mov rax, LoadLibraryW
    stub.Bytes({0xFF, 0xD0});                     // call rax
    stub.Bytes({0x48, 0x83, 0xC4, shadow});       // add rsp, back to the saved register block
    stub.MovRegImm(0x48, 0xB9, flagAddr);         // mov rcx, flag block
    stub.Bytes({0x48, 0x89, 0x01});               // mov [rcx], rax - module handle
    stub.Bytes({0xC7, 0x41, 0x08, 0x01, 0x00, 0x00, 0x00}); // mov dword [rcx+8], 1 - call returned
    stub.Bytes({0xC7, 0x41, 0x10, 0x01, 0x00, 0x00, 0x00}); // mov dword [rcx+0x10], 1 - leaving
    stub.Bytes({0x9D});             // popfq
    stub.Bytes({0x41, 0x5F});       // pop r15
    stub.Bytes({0x41, 0x5E});       // pop r14
    stub.Bytes({0x41, 0x5D});       // pop r13
    stub.Bytes({0x41, 0x5C});       // pop r12
    stub.Bytes({0x41, 0x5B});       // pop r11
    stub.Bytes({0x41, 0x5A});       // pop r10
    stub.Bytes({0x41, 0x59});       // pop r9
    stub.Bytes({0x41, 0x58});       // pop r8
    stub.Bytes({0x5F});             // pop rdi
    stub.Bytes({0x5E});             // pop rsi
    stub.Bytes({0x5D});             // pop rbp
    stub.Bytes({0x5B});             // pop rbx
    stub.Bytes({0x5A});             // pop rdx
    stub.Bytes({0x59});             // pop rcx
    stub.Bytes({0x58});             // pop rax
    // jmp qword ptr [rip+0] - the original RIP sits in the eight bytes that follow,
    // so no register has to be spent on the jump and all fifteen come back intact.
    stub.Bytes({0xFF, 0x25, 0x00, 0x00, 0x00, 0x00});
    stub.Imm64(context.Rip);

    void* codeBlock = VirtualAllocEx(process, nullptr, stub.code.size(), MEM_COMMIT | MEM_RESERVE,
                                     PAGE_EXECUTE_READWRITE);
    if (!codeBlock) {
        release();
        ResumeThread(thread);
        CloseHandle(thread);
        result.message = L"VirtualAllocEx failed for the hijack stub (" + Hex(GetLastError()) + L")";
        return result;
    }

    if (!WriteRemote(process, reinterpret_cast<std::uintptr_t>(codeBlock), stub.code.data(), stub.code.size())) {
        VirtualFreeEx(process, codeBlock, 0, MEM_RELEASE);
        release();
        ResumeThread(thread);
        CloseHandle(thread);
        result.message = L"WriteProcessMemory failed for the hijack stub";
        return result;
    }

    context.Rip = reinterpret_cast<std::uintptr_t>(codeBlock);
    if (!SetThreadContext(thread, &context)) {
        VirtualFreeEx(process, codeBlock, 0, MEM_RELEASE);
        release();
        ResumeThread(thread);
        CloseHandle(thread);
        result.message = L"SetThreadContext failed (" + Hex(GetLastError()) + L")";
        return result;
    }

    log(L"thread redirected, waiting for LoadLibraryW to return");

    ResumeThread(thread);
    CloseHandle(thread);

    bool          done       = false;
    std::uint64_t moduleBase = 0;
    for (int attempt = 0; attempt < 200; ++attempt) {
        Sleep(25);
        std::uint32_t flag = 0;
        if (!ReadRemoteValue(process, flagAddr + 8, flag)) break; // target gone
        if (flag == 1) {
            ReadRemoteValue(process, flagAddr, moduleBase);
            done = true;
            break;
        }
    }

    if (!done) {
        // The thread is still inside the stub. It is executing out of that code
        // page, so the page and the parameter blocks stay - freeing them now would
        // pull the stack out from under it.
        result.message = L"the hijacked thread did not finish the load inside five seconds; "
                         L"the stub and its parameters stay in the target";
        return result;
    }

    // The tail of the stub publishes "leaving" before it restores the registers, so
    // a short grace period covers the remaining pops and the jump back.
    for (int attempt = 0; attempt < 200; ++attempt) {
        std::uint32_t leaving = 0;
        if (!ReadRemoteValue(process, flagAddr + 0x10, leaving)) break;
        if (leaving == 1) break;
        Sleep(5);
    }
    Sleep(100);

    VirtualFreeEx(process, codeBlock, 0, MEM_RELEASE);
    release();

    if (moduleBase == 0) {
        result.message = L"LoadLibraryW returned null inside the hijacked thread";
        return result;
    }

    result.ok         = true;
    result.moduleBase = static_cast<std::uintptr_t>(moduleBase);
    result.message    = L"module loaded through a hijacked thread at " + Hex(moduleBase);
    return result;
}

InjectResult InjectDll(HANDLE process, const std::wstring& dllPath, InjectMethod method, const InjectLog& log) {
    InjectResult result;

    if (!process) {
        result.message = L"no target process handle";
        return result;
    }
    if (dllPath.empty()) {
        result.message = L"no payload path";
        return result;
    }

    const InjectLog sink = log ? log : [](const std::wstring&) {};
    sink(L"method: " + WidenAscii(InjectMethodName(method)));

    switch (method) {
    case InjectMethod::LoadLibrary:  return InjectLoadLibrary(process, dllPath, sink);
    case InjectMethod::LdrLoadDll:   return InjectLdrLoadDll(process, dllPath, sink);
    case InjectMethod::ThreadHijack: return InjectThreadHijack(process, dllPath, sink);
    case InjectMethod::ManualMap:    return InjectManualMap(process, dllPath, sink);
    }

    result.message = L"unknown injection method";
    return result;
}

// -------------------------------------------------------------------------
// DLL scrambling: first bytes of the DOS stub, section names and a trailing
// block, all of which the PE loader ignores. The image itself is untouched.
// -------------------------------------------------------------------------
std::vector<std::uint8_t> ScrambleDll(const std::vector<std::uint8_t>& original) {
    std::vector<std::uint8_t> scrambled = original;

    if (scrambled.size() < sizeof(IMAGE_DOS_HEADER) + sizeof(IMAGE_NT_HEADERS64)) return scrambled;

    IMAGE_DOS_HEADER dos{};
    std::memcpy(&dos, scrambled.data(), sizeof(dos));
    if (dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew <= 0) return scrambled;

    const std::size_t ntOffset = static_cast<std::size_t>(dos.e_lfanew);
    if (ntOffset + sizeof(IMAGE_NT_HEADERS64) > scrambled.size()) return scrambled;

    IMAGE_NT_HEADERS64 headers{};
    std::memcpy(&headers, scrambled.data() + ntOffset, sizeof(headers));
    if (headers.Signature != IMAGE_NT_SIGNATURE) return scrambled;

    std::uint64_t state = GetTickCount64() ^ (static_cast<std::uint64_t>(scrambled.size()) << 17) ^
                          0x9E3779B97F4A7C15ull;
    const auto next = [&state]() {
        state ^= state << 13;
        state ^= state >> 7;
        state ^= state << 17;
        return static_cast<std::uint32_t>(state & 0xFFFFFFFFu);
    };

    for (std::size_t index = sizeof(IMAGE_DOS_HEADER); index < ntOffset; ++index) {
        scrambled[index] ^= static_cast<std::uint8_t>(next() & 0xFFu);
    }

    const std::size_t sectionOffset = ntOffset + FIELD_OFFSET(IMAGE_NT_HEADERS64, OptionalHeader) +
                                      headers.FileHeader.SizeOfOptionalHeader;
    const std::size_t sectionBytes = static_cast<std::size_t>(headers.FileHeader.NumberOfSections) *
                                     sizeof(IMAGE_SECTION_HEADER);
    if (sectionOffset + sectionBytes <= scrambled.size()) {
        IMAGE_SECTION_HEADER* sections = reinterpret_cast<IMAGE_SECTION_HEADER*>(scrambled.data() + sectionOffset);
        for (WORD index = 0; index < headers.FileHeader.NumberOfSections; ++index) {
            for (int letter = 0; letter < 8; ++letter) {
                if (sections[index].Name[letter] == 0) break;
                sections[index].Name[letter] ^= static_cast<std::uint8_t>(0x55u + index);
            }
        }
    }

    const std::size_t oldSize = scrambled.size();
    const std::size_t junk    = 64 + (next() % 192);
    scrambled.resize(oldSize + junk);
    for (std::size_t index = oldSize; index < scrambled.size(); ++index) {
        scrambled[index] = static_cast<std::uint8_t>(next() & 0xFFu);
    }

    return scrambled;
}

// -------------------------------------------------------------------------
// PEB hiding. x64 ntdll layout, fixed by the architecture rather than by a game
// build: PEB->Ldr at +0x18, the three list heads at +0x10/+0x20/+0x30 of the
// loader data, and inside each LDR_DATA_TABLE_ENTRY the links at
// +0x00/+0x10/+0x20 with DllBase at +0x30.
// -------------------------------------------------------------------------
bool HideModuleFromPeb(HANDLE process, std::uintptr_t moduleBase, std::wstring& error) {
    if (moduleBase == 0) {
        error = L"invalid module base";
        return false;
    }

    using NtQueryInformationProcessFn = LONG(NTAPI*)(HANDLE, ULONG, PVOID, ULONG, PULONG);
    const auto query = reinterpret_cast<NtQueryInformationProcessFn>(
        reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryInformationProcess")));
    if (!query) {
        error = L"ntdll!NtQueryInformationProcess could not be resolved";
        return false;
    }

    struct ProcessBasicInformation {
        std::uintptr_t reserved1     = 0;
        std::uintptr_t pebBase       = 0;
        std::uintptr_t reserved2[2]  = {0, 0};
        std::uintptr_t uniqueId      = 0;
        std::uintptr_t reserved3     = 0;
    } info;

    ULONG returned = 0;
    if (query(process, 0 /* ProcessBasicInformation */, &info, sizeof(info), &returned) < 0 || info.pebBase == 0) {
        error = L"the target PEB address could not be read";
        return false;
    }

    std::uintptr_t ldr = 0;
    if (!ReadRemoteValue(process, info.pebBase + 0x18, ldr) || ldr == 0) {
        error = L"the target loader data was not reachable";
        return false;
    }

    struct ListSpec {
        std::uintptr_t headOffset;
        std::uintptr_t linksOffset;
        const wchar_t* label;
    };

    const ListSpec lists[3] = {
        {0x10, 0x00, L"InLoadOrder"},
        {0x20, 0x10, L"InMemoryOrder"},
        {0x30, 0x20, L"InInitializationOrder"},
    };

    int unlinked = 0;
    for (const ListSpec& spec : lists) {
        ListEntry head{};
        if (!ReadRemoteValue(process, ldr + spec.headOffset, head)) continue;

        std::uintptr_t cursor = head.flink;
        for (int guard = 0; guard < 8192; ++guard) {
            if (cursor == 0 || cursor == ldr + spec.headOffset) break;

            ListEntry links{};
            if (!ReadRemoteValue(process, cursor, links)) break;

            std::uintptr_t dllBase = 0;
            const std::uintptr_t entryBase = cursor - spec.linksOffset;
            if (ReadRemoteValue(process, entryBase + 0x30, dllBase) && dllBase == moduleBase) {
                const std::uintptr_t nextFlink = links.flink;
                const std::uintptr_t prevBlink = links.blink;
                if (prevBlink != 0 && nextFlink != 0) {
                    // prev->Flink = next, next->Blink = prev
                    WriteRemote(process, prevBlink, &nextFlink, sizeof(nextFlink));
                    WriteRemote(process, nextFlink + 8, &prevBlink, sizeof(prevBlink));
                    ++unlinked;
                }
                break;
            }

            cursor = links.flink;
        }
    }

    if (unlinked == 0) {
        error = L"the module was not in the loader lists - a manual map needs no hiding";
        return false;
    }

    return true;
}

// -------------------------------------------------------------------------
// Module ejection
// -------------------------------------------------------------------------
bool EjectModule(HANDLE process, const std::wstring& moduleName, std::wstring& error) {
    for (const RemoteModuleInfo& module : GetRemoteModules(process)) {
        if (EqualsNoCase(module.name, moduleName)) return EjectModuleByBase(process, module.base, error);
    }
    error = L"module not found: " + moduleName;
    return false;
}

bool EjectModuleByBase(HANDLE process, std::uintptr_t moduleBase, std::wstring& error) {
    if (moduleBase == 0) {
        error = L"invalid module base";
        return false;
    }

    // Toolhelp walks the PEB loader list, so a hit means the OS loader owns the
    // image and FreeLibraryW releases it. A miss is a manual map: the image is a
    // private allocation and comes back with VirtualFreeEx.
    bool loaderOwned = false;
    for (const RemoteModuleInfo& module : GetRemoteModules(process)) {
        if (module.base == moduleBase) {
            loaderOwned = true;
            break;
        }
    }

    if (!loaderOwned) {
        if (!VirtualFreeEx(process, reinterpret_cast<void*>(moduleBase), 0, MEM_RELEASE)) {
            error = L"VirtualFreeEx failed (" + Hex(GetLastError()) + L")";
            return false;
        }
        return true;
    }

    const ModuleInfo localKernel32  = GetRemoteModule(GetCurrentProcess(), L"kernel32.dll");
    const ModuleInfo remoteKernel32 = GetRemoteModule(process, L"kernel32.dll");
    if (!localKernel32.valid || !remoteKernel32.valid) {
        error = L"kernel32.dll could not be located";
        return false;
    }

    const auto localFreeLibrary = reinterpret_cast<std::uintptr_t>(
        GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "FreeLibrary"));
    if (localFreeLibrary == 0) {
        error = L"kernel32!FreeLibrary was not found";
        return false;
    }

    const std::uintptr_t remoteFreeLibrary = remoteKernel32.base + (localFreeLibrary - localKernel32.base);

    std::uint64_t returned = 0;
    if (!RunRemoteCall(process, remoteFreeLibrary, moduleBase, returned, error)) return false;

    if (returned == 0) {
        error = L"FreeLibrary returned FALSE - the module may still be referenced";
        return false;
    }
    return true;
}

// -------------------------------------------------------------------------
// Export execution. The export is called with the module base in RCX and zero
// in RDX, R8 and R9, which is what a map-entry export conventionally takes.
// -------------------------------------------------------------------------
bool ExecuteExport(HANDLE process, std::uintptr_t moduleBase, const char* exportName, std::uint64_t& result,
                   std::wstring& error) {
    if (moduleBase == 0 || exportName == nullptr || exportName[0] == '\0') {
        error = L"invalid export request";
        return false;
    }

    const std::uintptr_t address = ResolveExport(process, moduleBase, exportName, 0, false, 0);
    if (address == 0) {
        error = L"export not found: " + WidenAscii(exportName);
        return false;
    }

    return RunRemoteCall(process, address, moduleBase, result, error);
}

std::vector<RemoteModuleInfo> GetRemoteModules(HANDLE process) {
    std::vector<RemoteModuleInfo> modules;

    const DWORD pid = GetProcessId(process);
    if (pid == 0) return modules;

    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid);
    if (snapshot == INVALID_HANDLE_VALUE) return modules;

    MODULEENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    if (Module32FirstW(snapshot, &entry)) {
        do {
            RemoteModuleInfo info;
            info.name = entry.szModule;
            info.base = reinterpret_cast<std::uintptr_t>(entry.modBaseAddr);
            info.size = entry.modBaseSize;
            modules.push_back(info);
        } while (Module32NextW(snapshot, &entry));
    }

    CloseHandle(snapshot);
    return modules;
}

// -------------------------------------------------------------------------
// Visual C++ dependency check
// -------------------------------------------------------------------------
std::vector<std::string> MissingRuntimeModules(HANDLE process, const std::wstring& dllPath) {
    std::vector<std::string> missing;

    std::vector<std::uint8_t> file;
    if (!ReadWholeFile(dllPath, file)) return missing;
    if (file.size() < sizeof(IMAGE_DOS_HEADER)) return missing;

    IMAGE_DOS_HEADER dos{};
    std::memcpy(&dos, file.data(), sizeof(dos));
    if (dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew <= 0) return missing;

    const std::size_t ntOffset = static_cast<std::size_t>(dos.e_lfanew);
    if (ntOffset + sizeof(IMAGE_NT_HEADERS64) > file.size()) return missing;

    IMAGE_NT_HEADERS64 headers{};
    std::memcpy(&headers, file.data() + ntOffset, sizeof(headers));
    if (headers.Signature != IMAGE_NT_SIGNATURE) return missing;

    const IMAGE_DATA_DIRECTORY& directory = headers.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (directory.VirtualAddress == 0) return missing;

    const IMAGE_SECTION_HEADER* sections = IMAGE_FIRST_SECTION(
        reinterpret_cast<const IMAGE_NT_HEADERS64*>(file.data() + ntOffset));

    const auto toOffset = [&](std::uint32_t rva) -> std::size_t {
        for (WORD index = 0; index < headers.FileHeader.NumberOfSections; ++index) {
            const std::uint32_t virtualAddress = sections[index].VirtualAddress;
            const std::uint32_t virtualSize    = sections[index].Misc.VirtualSize > sections[index].SizeOfRawData
                                                     ? sections[index].Misc.VirtualSize
                                                     : sections[index].SizeOfRawData;
            if (rva >= virtualAddress && rva < virtualAddress + virtualSize) {
                const std::size_t offset = static_cast<std::size_t>(sections[index].PointerToRawData) +
                                           (rva - virtualAddress);
                return offset < file.size() ? offset : 0;
            }
        }
        return 0;
    };

    std::vector<std::string> loaded;
    for (const RemoteModuleInfo& module : GetRemoteModules(process)) {
        loaded.push_back(ToUtf8(Lower(module.name)));
    }

    const std::size_t descriptors = toOffset(directory.VirtualAddress);
    if (descriptors == 0) return missing;

    for (std::size_t index = 0; index < 256; ++index) {
        const std::size_t at = descriptors + index * sizeof(IMAGE_IMPORT_DESCRIPTOR);
        if (at + sizeof(IMAGE_IMPORT_DESCRIPTOR) > file.size()) break;

        IMAGE_IMPORT_DESCRIPTOR descriptor{};
        std::memcpy(&descriptor, file.data() + at, sizeof(descriptor));
        if (descriptor.Name == 0) break;

        const std::size_t nameOffset = toOffset(descriptor.Name);
        if (nameOffset == 0 || nameOffset >= file.size()) continue;

        std::string name;
        while (nameOffset + name.size() < file.size() && name.size() < 260) {
            const char letter = static_cast<char>(file[nameOffset + name.size()]);
            if (letter == '\0') break;
            name.push_back(letter);
        }
        if (name.empty()) continue;

        const std::string lower = ToUtf8(Lower(ToWide(name)));
        const bool        crt   = lower.find("vcruntime") != std::string::npos ||
                                  lower.find("msvcp") != std::string::npos ||
                                  lower.find("msvcr") != std::string::npos ||
                                  lower.find("concrt") != std::string::npos ||
                                  lower.find("vcomp") != std::string::npos;
        if (!crt) continue;

        bool present = false;
        for (const std::string& module : loaded) {
            if (module == lower) {
                present = true;
                break;
            }
        }
        if (!present) missing.push_back(lower);
    }

    return missing;
}

bool InstallRuntimeRedist(const std::wstring& loaderDirectory, bool& found, std::wstring& message) {
    found   = false;
    message.clear();

    if (loaderDirectory.empty()) {
        message = L"the loader folder could not be located";
        return false;
    }

    const std::wstring installer = loaderDirectory + L"\\vc_redist.x64.exe";
    if (GetFileAttributesW(installer.c_str()) == INVALID_FILE_ATTRIBUTES) {
        message = L"no vc_redist.x64.exe beside the loader - place one there to enable the automatic install";
        return false;
    }
    found = true;

    SHELLEXECUTEINFOW spec{};
    spec.cbSize       = sizeof(spec);
    spec.fMask        = SEE_MASK_NOCLOSEPROCESS;
    spec.lpFile       = installer.c_str();
    spec.lpParameters = L"/install /quiet /norestart";
    spec.nShow        = SW_HIDE;
    if (!ShellExecuteExW(&spec)) {
        message = L"the redistributable launcher failed (" + Hex(GetLastError()) + L")";
        return false;
    }

    DWORD exitCode = 1;
    if (spec.hProcess) {
        const DWORD wait = WaitForSingleObject(spec.hProcess, 600000);
        GetExitCodeProcess(spec.hProcess, &exitCode);
        CloseHandle(spec.hProcess);
        if (wait == WAIT_TIMEOUT) {
            message = L"the redistributable installer did not finish inside ten minutes";
            return false;
        }
    }

    // 1638 means a same-or-newer runtime is already installed.
    if (exitCode != 0 && exitCode != 1638 && exitCode != 3010) {
        message = L"the redistributable installer exited with " + std::to_wstring(exitCode);
        return false;
    }

    message = L"Visual C++ runtime installed (exit " + std::to_wstring(exitCode) + L")";
    return true;
}

} // namespace rlx
