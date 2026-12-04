#pragma once

#include <windows.h>

#include <cstdint>
#include <string>
#include <vector>

namespace rlx {

struct ProcessEntry {
    DWORD        pid        = 0;
    std::wstring name;
    bool         is64       = false;
    bool         accessible = false;
};

struct ModuleInfo {
    std::uintptr_t base  = 0;
    std::uint32_t  size  = 0;
    bool           valid = false;
};

// Turns on SeDebugPrivilege for the loader's own token. Required to open most
// game processes with PROCESS_VM_* rights.
bool EnableDebugPrivilege();

// Snapshot of every process on the machine, with the bitness and whether the
// loader can open a query handle to it.
std::vector<ProcessEntry> EnumerateProcesses();

// Module base/size inside an arbitrary process, by module file name.
ModuleInfo GetRemoteModule(HANDLE process, const wchar_t* moduleName);

// Full-rights handle for injection.
HANDLE OpenTargetProcess(DWORD pid);

} // namespace rlx
