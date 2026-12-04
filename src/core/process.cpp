#include "core/process.h"

#include <tlhelp32.h>

#include <algorithm>
#include <cstring>
#include <cwchar>
#include <utility>

namespace rlx {
namespace {

// IsWow64Process2 is the only reliable way to tell an x64 native process from a
// WOW64 one. Resolved dynamically so the build does not require a new SDK.
using PFN_IsWow64Process2 = BOOL(WINAPI*)(HANDLE, USHORT*, USHORT*);

PFN_IsWow64Process2 ResolveIsWow64Process2() {
    static PFN_IsWow64Process2 fn = [] () -> PFN_IsWow64Process2 {
        HMODULE kernel32 = GetModuleHandleW(L"kernel32.dll");
        if (!kernel32) return nullptr;
        return reinterpret_cast<PFN_IsWow64Process2>(
            reinterpret_cast<void*>(GetProcAddress(kernel32, "IsWow64Process2")));
    }();
    return fn;
}

bool QueryIs64Bit(HANDLE process, bool& is64) {
    if (PFN_IsWow64Process2 fn = ResolveIsWow64Process2()) {
        USHORT processMachine = 0;
        USHORT nativeMachine  = 0;
        if (!fn(process, &processMachine, &nativeMachine)) return false;
        // IMAGE_FILE_MACHINE_UNKNOWN means the process is not WOW64: it runs the
        // native architecture of the OS.
        is64 = (processMachine == IMAGE_FILE_MACHINE_UNKNOWN) || (processMachine == nativeMachine);
        return true;
    }

    BOOL wow64 = FALSE;
    if (!IsWow64Process(process, &wow64)) return false;
    is64 = (wow64 == FALSE);
    return true;
}

} // namespace

bool EnableDebugPrivilege() {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &token)) return false;

    LUID luid{};
    bool enabled = false;
    if (LookupPrivilegeValueW(nullptr, SE_DEBUG_NAME, &luid)) {
        TOKEN_PRIVILEGES privileges{};
        privileges.PrivilegeCount           = 1;
        privileges.Privileges[0].Luid       = luid;
        privileges.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;

        // AdjustTokenPrivileges reports success even when the privilege is not
        // held by the token; GetLastError is the real answer.
        if (AdjustTokenPrivileges(token, FALSE, &privileges, sizeof(privileges), nullptr, nullptr)) {
            enabled = (GetLastError() == ERROR_SUCCESS);
        }
    }

    CloseHandle(token);
    return enabled;
}

std::vector<ProcessEntry> EnumerateProcesses() {
    std::vector<ProcessEntry> entries;

    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return entries;

    PROCESSENTRY32W raw{};
    raw.dwSize = sizeof(raw);
    if (Process32FirstW(snapshot, &raw)) {
        do {
            ProcessEntry entry{};
            entry.pid        = raw.th32ProcessID;
            entry.name.assign(raw.szExeFile);
            entry.is64       = false;
            entry.accessible = false;

            if (entry.pid != 0) {
                HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, entry.pid);
                if (process) {
                    entry.accessible = true;
                    bool is64        = false;
                    if (QueryIs64Bit(process, is64)) entry.is64 = is64;
                    CloseHandle(process);
                }
            }

            entries.push_back(std::move(entry));
        } while (Process32NextW(snapshot, &raw));
    }

    CloseHandle(snapshot);

    std::sort(entries.begin(), entries.end(), [] (const ProcessEntry& a, const ProcessEntry& b) {
        const int byName = _wcsicmp(a.name.c_str(), b.name.c_str());
        if (byName != 0) return byName < 0;
        return a.pid < b.pid;
    });

    return entries;
}

ModuleInfo GetRemoteModule(HANDLE process, const wchar_t* moduleName) {
    ModuleInfo info{};
    if (!process || !moduleName) return info;

    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, GetProcessId(process));
    if (snapshot == INVALID_HANDLE_VALUE) return info;

    MODULEENTRY32W raw{};
    raw.dwSize = sizeof(raw);
    if (Module32FirstW(snapshot, &raw)) {
        do {
            if (_wcsicmp(raw.szModule, moduleName) == 0) {
                info.base  = reinterpret_cast<std::uintptr_t>(raw.modBaseAddr);
                info.size  = raw.modBaseSize;
                info.valid = true;
                break;
            }
        } while (Module32NextW(snapshot, &raw));
    }

    CloseHandle(snapshot);
    return info;
}

HANDLE OpenTargetProcess(DWORD pid) {
    if (pid == 0) return nullptr;
    return OpenProcess(PROCESS_CREATE_THREAD | PROCESS_QUERY_INFORMATION | PROCESS_VM_OPERATION |
                           PROCESS_VM_WRITE | PROCESS_VM_READ,
                       FALSE, pid);
}

} // namespace rlx
