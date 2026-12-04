// Injection harness. Drives the same rlx::InjectDll the GUI calls, against a
// process this program spawns, and reports what actually happened inside it.
//
//   inject_test <method 0..3> [dll path]

#include <windows.h>

#include <cstdio>
#include <string>
#include <vector>

#include "core/injector.h"
#include "core/process.h"
#include "core/text.h"

namespace {

std::wstring TempPath(const wchar_t* name) {
    wchar_t directory[MAX_PATH]{};
    if (GetTempPathW(MAX_PATH, directory) == 0) return std::wstring();
    return std::wstring(directory) + name;
}

std::string MarkerText(const wchar_t* name) {
    const std::wstring path = TempPath(name);
    if (path.empty()) return "(no temp path)";

    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return "(missing)";

    char buffer[512]{};
    DWORD read = 0;
    const BOOL ok = ReadFile(file, buffer, sizeof(buffer) - 1, &read, nullptr);
    CloseHandle(file);
    if (!ok || read == 0) return "(empty)";

    std::string text(buffer, read);
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) text.pop_back();
    return text;
}

bool DeleteMarker(const wchar_t* name) {
    const std::wstring path = TempPath(name);
    if (path.empty()) return false;
    return DeleteFileW(path.c_str()) != FALSE;
}

std::wstring LoaderDirectory() {
    wchar_t path[MAX_PATH]{};
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    std::wstring directory(path);
    const std::size_t slash = directory.find_last_of(L"\\/");
    return slash == std::wstring::npos ? std::wstring() : directory.substr(0, slash);
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc < 2) {
        std::printf("usage: inject_test <method 0..3> [dll]\n");
        return 2;
    }

    const int method = _wtoi(argv[1]);
    if (method < 0 || method > 3) {
        std::printf("method must be 0..3\n");
        return 2;
    }

    const std::wstring directory = LoaderDirectory();
    const std::wstring hostPath  = directory + L"\\testhost.exe";
    const std::wstring dllPath   = argc >= 3 ? std::wstring(argv[2]) : directory + L"\\payload.dll";

    if (GetFileAttributesW(hostPath.c_str()) == INVALID_FILE_ATTRIBUTES) {
        std::printf("testhost.exe not found next to the harness\n");
        return 2;
    }
    if (GetFileAttributesW(dllPath.c_str()) == INVALID_FILE_ATTRIBUTES) {
        std::printf("payload dll not found: %ls\n", dllPath.c_str());
        return 2;
    }

    DeleteMarker(L"rlx_dllmain_one.txt");
    DeleteMarker(L"rlx_export_one.txt");

    rlx::EnableDebugPrivilege();

    STARTUPINFOW        startup{};
    PROCESS_INFORMATION host{};
    startup.cb = sizeof(startup);

    std::wstring command = L"\"" + hostPath + L"\"";
    if (!CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, directory.c_str(),
                        &startup, &host)) {
        std::printf("CreateProcess failed (%lu)\n", GetLastError());
        return 3;
    }

    std::printf("target pid %lu\n", host.dwProcessId);
    Sleep(400);

    HANDLE process = rlx::OpenTargetProcess(host.dwProcessId);
    if (!process) {
        std::printf("OpenTargetProcess failed (%lu)\n", GetLastError());
        TerminateProcess(host.hProcess, 0);
        CloseHandle(host.hProcess);
        CloseHandle(host.hThread);
        return 3;
    }

    const rlx::InjectMethod injectMethod = static_cast<rlx::InjectMethod>(method);
    std::printf("method %d (%s)\n", method, rlx::InjectMethodName(injectMethod));

    int failures = 0;

    const rlx::InjectResult result = rlx::InjectDll(process, dllPath, injectMethod,
                                                    [](const std::wstring& line) {
                                                        std::printf("  log: %ls\n", line.c_str());
                                                    });

    std::printf("inject: %s | %ls\n", result.ok ? "OK" : "FAILED", result.message.c_str());
    std::printf("module base: 0x%llX\n", static_cast<unsigned long long>(result.moduleBase));
    if (!result.ok) ++failures;

    Sleep(500);
    std::printf("dllmain marker: %s\n", MarkerText(L"rlx_dllmain_one.txt").c_str());
    if (MarkerText(L"rlx_dllmain_one.txt") == "(missing)") ++failures;

    if (result.ok && result.moduleBase != 0) {
        for (const rlx::RemoteModuleInfo& module : rlx::GetRemoteModules(process)) {
            if (module.base == result.moduleBase) {
                std::printf("module listed in target: %ls at 0x%llX (%u bytes)\n", module.name.c_str(),
                            static_cast<unsigned long long>(module.base), module.size);
            }
        }

        std::uint64_t returned = 0;
        std::wstring  exportError;
        const bool    called = rlx::ExecuteExport(process, result.moduleBase, "RlxExport", returned, exportError);
        std::printf("export call: %s", called ? "OK" : "FAILED");
        if (called) {
            std::printf(" -> 0x%llX\n", static_cast<unsigned long long>(returned));
        } else {
            std::printf(" | %ls\n", exportError.c_str());
        }
        Sleep(300);
        std::printf("export marker: %s\n", MarkerText(L"rlx_export_one.txt").c_str());
        if (!called || (returned & 0xFFFFu) != 0x1234u) ++failures;
        if (MarkerText(L"rlx_export_one.txt") == "(missing)") ++failures;

        std::wstring ejectError;
        const bool   ejected = rlx::EjectModuleByBase(process, result.moduleBase, ejectError);
        std::printf("eject: %s", ejected ? "OK\n" : "FAILED");
        if (!ejected) std::printf(" | %ls\n", ejectError.c_str());
        if (!ejected) ++failures;

        bool stillListed = false;
        for (const rlx::RemoteModuleInfo& module : rlx::GetRemoteModules(process)) {
            if (module.base == result.moduleBase) stillListed = true;
        }
        std::printf("after eject, module still listed: %s\n", stillListed ? "yes" : "no");
        if (stillListed) ++failures;
    }

    DWORD hostExit = 0;
    const bool hostAlive = GetExitCodeProcess(host.hProcess, &hostExit) && hostExit == STILL_ACTIVE;
    std::printf("target alive after injection: %s\n", hostAlive ? "yes" : "no");
    if (!hostAlive) ++failures;

    CloseHandle(process);
    TerminateProcess(host.hProcess, 0);
    WaitForSingleObject(host.hProcess, 2000);
    CloseHandle(host.hProcess);
    CloseHandle(host.hThread);

    std::printf(failures == 0 ? "RESULT: PASS\n" : "RESULT: FAIL (%d)\n", failures);
    return failures == 0 ? 0 : 1;
}
