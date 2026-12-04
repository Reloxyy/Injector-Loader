# RLX Loader

An x64 Windows DLL and external-payload loader with a borderless Direct3D 11 / Dear ImGui front end. One profile binds an image name to a payload; **LOAD** finds the process, injects, calls the export, and logs every step.

![RLX Loader](docs/loader.png)

---

## Features

**Profiles** — named target/payload pairs, stored in `%APPDATA%\RLX Loader\profiles.ini`. Add, edit, duplicate, remove. Each profile carries a display name, a target image name (`cs2.exe`), a payload path, and an optional export to call after injection.

**Payloads** — a profile payload can be a DLL to inject or an executable to launch:

| Extension | Action |
|---|---|
| `.dll` | injected by the selected method |
| `.exe` | launched with `ShellExecuteEx`, no injection |
| `.py` / `.pyw` | launched with `python.exe` / `pythonw.exe` |
| `.bat` / `.cmd` | launched through the shell |

**Drag & drop** — drop a file on the window and it becomes the active profile's payload.

**Five load modes** — the combo box selects between launching the payload as its own process and four injection techniques:

| UI entry | What it does |
|---|---|
| Launch External (.exe / .py / .bat) | `ShellExecuteEx` on the payload; the target image is ignored |
| LoadLibrary (Standard) | remote `LoadLibraryW` on a `CreateRemoteThread` |
| LdrLoadDll (NTDLL Stub) | `LdrLoadDll` resolved by hand, same remote-thread carrier |
| Thread Hijacking | suspends a thread, rewrites its context to the stub, resumes, restores |
| Manual Map | maps the image by hand: sections, relocations, imports, TLS callbacks, `DllMain` |

**Additional DLLs** — a second list injected after the profile payload, in order, each with its own optional export. Multi-select in the file picker adds several at once.

**Scramble DLL** — injects a same-length copy of the payload written to `%TEMP%` with the DOS stub, section names and a trailing junk block altered, so the on-disk hash differs from the original. The copy is deleted after the load.

**Stealth (hide from PEB)** — unlinks the injected module from `InLoadOrderModuleList`, `InMemoryOrderModuleList` and `InInitializationOrderModuleList`. The image stays mapped and running. Manual-mapped images are absent from those lists already.

**Modules / eject** — the Modules dialog lists the target's modules with base and size, refreshes on demand, and ejects per row. OS-loader modules go through a remote `FreeLibraryW`; manual-mapped images are released with `VirtualFreeEx`.

**Auto Inject** — arms a watcher; when the profile's image appears the load runs without another press.

**Wait for Process** — polls until the image shows up instead of failing on the first miss.

**Run as Admin** — launches the external payload elevated, and enables `SeDebugPrivilege` on the loader's own token at start-up.

**Close on Inject** — exits after a successful load.

**Accounts** — the loader opens on a sign-in card. Multiple local accounts live in `auth.ini` as SHA-256 digests; **Create account** adds one without leaving the card.

**Status log** — colour-coded, wrapped, clearable. Every injection step the loader takes is printed as it happens.

**Settings** — accent gradient with a reset, plus the behaviour toggles in one dialog. The two colour pickers drive the accent buttons; the rest of the palette is fixed.

---

## Screens

| Sign in | Create account |
|---|---|
| ![Sign in](docs/signin.png) | ![Create account](docs/signup.png) |

---

## Build

Windows 10/11 x64. C++20. Two paths, both produce a self-contained executable with the icon and version block compiled in.

### MinGW-w64

Requires `g++` (x86_64, UCRT or MSVCRT, tested with GCC 16.2.0) and `windres` on `PATH`.

```powershell
$env:PATH = "C:\path\to\mingw64\bin;$env:PATH"
powershell -ExecutionPolicy Bypass -File .\build-mingw.ps1
```

Output: `dist\RLXLoader.exe`. The script compiles `src\rlx.rc` with `windres` first, then links the resulting `rlx_res.o` into the executable.

### MSVC / CMake

```powershell
cmake -S . -B build -A x64
cmake --build build --config Release
```

Output: `build\Release\rlx_loader.exe`.

Dear ImGui is vendored at `third_party/imgui` (tag `v1.90.9`) so both paths build offline. If that folder is empty, `CMakeLists.txt` fetches the same tag through `FetchContent`.

### Dependencies

None at runtime. The executable is statically linked against the C++ runtime. Before a DLL payload is injected, its import table is checked against the modules the target already has; when an MSVC runtime module is missing, the loader runs `vc_redist.x64.exe` silently if that installer sits beside the loader, and logs the missing module names if it does not.

---

## First run

The loader writes nothing next to the executable, so it runs from a read-only folder.

```
%APPDATA%\RLX Loader\
    auth.ini        accounts, SHA-256 digests
    profiles.ini    target/payload pairs
```

Both files are created on first start. The first-run account is `olive` / `loader`; sign in with it and create your own, or edit `auth.ini` before launching.

### `auth.ini`

```ini
; RLX Loader account file
; one [user] block per account, password is the sha256 of the password
; create accounts in the loader, or write a hash here by hand

[olive]
password=d47712cceb4c780603026e6325221c1bcff90679ebc076baa51c71ebe796717c
```

The value is the lowercase hex of `SHA-256(password)` over UTF-8 bytes — the block above is `sha256("loader")`. The legacy flat form (`user=` / `sha256=`) is still read and converted to blocks on the first write.

### `profiles.ini`

```ini
[Counter-Strike 2]
process=cs2.exe
payload=C:\path\to\run.py
export=OptionalExportName
```

`process` is the image name the Load button resolves against the live process list. `payload` is absolute. `export` is optional and only used for DLL payloads.

---

## How a load runs

1. Resolve `process` against a fresh process snapshot; if the target is absent and **Wait for Process** is set, poll until it appears.
2. Open the target with `PROCESS_CREATE_THREAD | PROCESS_VM_OPERATION | PROCESS_VM_WRITE | PROCESS_VM_READ | PROCESS_QUERY_INFORMATION`.
3. External mode: `ShellExecuteEx` the payload, then stop.
4. DLL mode: optionally write and inject the scrambled copy, then run the selected injection method.
5. Optionally unlink the module from the PEB lists.
6. Call the profile export, then each additional DLL's export, in order.
7. Log the result, then close the loader if **Close on Inject** is set.

Failures are reported per step and never abort silently: a missing payload, an access-denied open, a `DllMain` returning `FALSE`, a partial read, an export that was not found.

---

## Tests

The injection paths are driven by a standalone harness that spawns its own target, injects, and reads markers the payload wrote from inside the target.

```powershell
$env:PATH = "C:\path\to\mingw64\bin;$env:PATH"
powershell -ExecutionPolicy Bypass -File .\build-tests.ps1
```

Builds `tests\out\testhost.exe` (idle target), `payload.dll`, `payload2.dll` and `inject_test.exe`.

```powershell
.\tests\out\inject_test.exe 0            # LoadLibrary
.\tests\out\inject_test.exe 1            # LdrLoadDll
.\tests\out\inject_test.exe 2            # Thread Hijacking
.\tests\out\inject_test.exe 3            # Manual Map
```

The harness spawns its own `testhost.exe` from its own folder, injects `payload.dll` (or the DLL path in the second argument), then checks the `DllMain` marker and the export return value, ejects, and confirms the module left the target while the target stayed alive.

---

## Layout

```
src/
  main.cpp            window, D3D11 device, ImGui frame loop, drop target
  config.h            identity, window sizes, data file names
  rlx.rc              icon resource and version block
  core/
    injector.cpp/.h   the four injection methods, scramble, PEB unlink, eject, exports
    process.cpp/.h    snapshot, bitness, module lookup, target handle, SeDebugPrivilege
    profiles.cpp/.h   profiles.ini reader/writer
    auth.cpp/.h       auth.ini reader/writer, SHA-256, account creation
    text.cpp/.h       UTF-8 / UTF-16 conversion, trimming
  ui/
    app.cpp/.h        sign-in, loader view, modals, worker thread
    theme.cpp/.h      palette, fonts, rounded primitives
assets/
  rlx.ico             multi-size icon (16-256)
  make-icon.ps1       regenerates it
docs/                 screenshots used by this file
tests/
  host.c              idle target process
  payload.c           marker-writing DLL
  inject_test.cpp     harness
  external_probe.py   external-launch probe
third_party/imgui/    Dear ImGui v1.90.9
```

---

## Limits

- **x64 only.** The loader refuses to configure as 32-bit and the thread-hijack stub and manual mapper emit x64 code. Injecting into a 32-bit process is not supported.
- **Manual-map eject frees the allocation** with `VirtualFreeEx`. The payload's `DllMain(DLL_PROCESS_DETACH)` does not run; a manual-mapped image was never handed to the OS loader in the first place.
- **Stealth hides the list entries only.** The image remains in memory and its threads keep running.
- **`Scramble DLL` changes the file hash, not the image contents** the target parses.
- **Layout is measured at 100% DPI.** Other scales are handled through `ImGui_ImplWin32_GetDpiScaleForHwnd`, but the window heights in `config.h` were tuned at 1.0.
- **Accounts are a local gate**, not encryption. `auth.ini` holds unsalted SHA-256 digests and is readable by anyone with access to the profile folder.
- **The window is borderless** (`WS_POPUP | WS_SYSMENU | WS_MINIMIZEBOX`) with an ImGui-drawn title bar: drag area, minimise, close. No caption bar is drawn and there is no resize grip.

Defender and most AV engines flag injection tooling; exclude the folder before the first build.
