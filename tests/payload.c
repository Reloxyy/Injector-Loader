// Test payload. Every entry point drops a marker file in %TEMP% so the harness
// can tell whether the loader actually ran the code inside the target.
// RLX_TAG separates two builds of this DLL so a multi-DLL run can be told apart.

#include <stdio.h>
#include <string.h>
#include <windows.h>

#ifndef RLX_TAG
#define RLX_TAG "one"
#endif

static void Marker(const char* prefix, const char* phase, HMODULE module) {
    char directory[MAX_PATH]{};
    if (GetTempPathA(MAX_PATH, directory) == 0) return;

    char fileName[MAX_PATH]{};
    _snprintf_s(fileName, sizeof(fileName), _TRUNCATE, "rlx_%s_%s.txt", prefix, RLX_TAG);

    char path[MAX_PATH]{};
    _snprintf_s(path, sizeof(path), _TRUNCATE, "%s%s", directory, fileName);

    FILE* file = nullptr;
    if (fopen_s(&file, path, "w") != 0 || file == nullptr) return;

    fprintf(file, "phase=%s module=%p pid=%lu\n", phase, static_cast<void*>(module), GetCurrentProcessId());
    fclose(file);
}

extern "C" __declspec(dllexport) int RlxExport(void* argument) {
    Marker("export", "export", static_cast<HMODULE>(argument));
    return 0x1234;
}

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(instance);
        Marker("dllmain", "dllmain", instance);
    }
    return TRUE;
}
