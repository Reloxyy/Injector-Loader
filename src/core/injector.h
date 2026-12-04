#pragma once

#include <windows.h>

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace rlx {

enum class InjectMethod : int {
    LoadLibrary  = 0,
    LdrLoadDll   = 1,
    ThreadHijack = 2,
    ManualMap    = 3,
};

// Progress line sink. Called on the worker thread, never on the UI thread.
using InjectLog = std::function<void(const std::wstring& line)>;

struct InjectResult {
    bool           ok = false;
    std::wstring   message;
    std::uintptr_t moduleBase = 0; // base of the mapped image, 0 when unknown
};

// Injects `dllPath` into `process`. `process` must carry at least
// PROCESS_CREATE_THREAD, PROCESS_VM_OPERATION, PROCESS_VM_WRITE and PROCESS_VM_READ.
InjectResult InjectDll(HANDLE process, const std::wstring& dllPath, InjectMethod method, const InjectLog& log);

const char* InjectMethodName(InjectMethod method);

// Returns a byte-identical-length copy of the file with the DOS stub, the section
// names and a trailing junk block changed, so the on-disk hash differs while the
// PE loader still parses it. The loader writes the copy to %TEMP%, injects that and
// deletes it again.
std::vector<std::uint8_t> ScrambleDll(const std::vector<std::uint8_t>& original);

// Unlinks a module from the target's PEB loader lists (InLoadOrder, InMemoryOrder,
// InInitializationOrder). The image stays mapped and keeps running; only the three
// list entries are removed. Manual-mapped images are already absent.
bool HideModuleFromPeb(HANDLE process, std::uintptr_t moduleBase, std::wstring& error);

// Uninject. Modules the OS loader owns are released with a remote FreeLibraryW;
// manual-mapped images are unmapped with VirtualFreeEx.
bool EjectModule(HANDLE process, const std::wstring& moduleName, std::wstring& error);
bool EjectModuleByBase(HANDLE process, std::uintptr_t moduleBase, std::wstring& error);

// Calls an exported function in the target with the module base in RCX and zero in
// RDX/R8/R9. `exportName` is the undecorated name.
bool ExecuteExport(HANDLE process, std::uintptr_t moduleBase, const char* exportName, std::uint64_t& result,
                   std::wstring& error);

struct RemoteModuleInfo {
    std::wstring   name;
    std::uintptr_t base = 0;
    std::uint32_t  size = 0;
};

std::vector<RemoteModuleInfo> GetRemoteModules(HANDLE process);

// Import-table modules (MSVC runtime) the payload needs that the target does not
// have loaded. Empty when the payload is self-contained or already covered.
std::vector<std::string> MissingRuntimeModules(HANDLE process, const std::wstring& dllPath);

// Runs `vc_redist.x64.exe` from the loader's own folder in silent mode. `found` is
// false when no installer ships beside the loader.
bool InstallRuntimeRedist(const std::wstring& loaderDirectory, bool& found, std::wstring& message);

} // namespace rlx
