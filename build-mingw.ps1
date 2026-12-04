# Builds dist\RLXLoader.exe with a MinGW-w64 g++ that is on PATH.
# Produced by: g++ (x86_64-posix-seh, UCRT runtime, GCC 16.2.0)
# MSVC users build through CMakeLists.txt instead.

param(
    [string]$ImGuiRoot = "$PSScriptRoot\third_party\imgui",
    [string]$OutputDir = "$PSScriptRoot\dist"
)

$ErrorActionPreference = 'Stop'

$sources = @(
    "$PSScriptRoot\src\main.cpp",
    "$PSScriptRoot\src\core\auth.cpp",
    "$PSScriptRoot\src\core\injector.cpp",
    "$PSScriptRoot\src\core\process.cpp",
    "$PSScriptRoot\src\core\profiles.cpp",
    "$PSScriptRoot\src\core\text.cpp",
    "$PSScriptRoot\src\ui\theme.cpp",
    "$PSScriptRoot\src\ui\app.cpp",
    "$ImGuiRoot\imgui.cpp",
    "$ImGuiRoot\imgui_draw.cpp",
    "$ImGuiRoot\imgui_tables.cpp",
    "$ImGuiRoot\imgui_widgets.cpp",
    "$ImGuiRoot\backends\imgui_impl_win32.cpp",
    "$ImGuiRoot\backends\imgui_impl_dx11.cpp"
)

New-Item -ItemType Directory -Force -Path $OutputDir | Out-Null

# The icon and the version block live in a resource script. windres turns it into
# an object the linker folds into the .exe; -I puts assets\rlx.ico on the path the
# .rc references it by.
& windres -I"$PSScriptRoot\assets" -I"$PSScriptRoot\src" "$PSScriptRoot\src\rlx.rc" -O coff -o "$OutputDir\rlx_res.o"
if ($LASTEXITCODE -ne 0) {
    throw "windres failed with exit code $LASTEXITCODE"
}

& g++ -std=c++20 -O2 -municode -mwindows -static -static-libgcc -static-libstdc++ `
    -DUNICODE -D_UNICODE -DNOMINMAX -DWIN32_LEAN_AND_MEAN -D_WIN32_WINNT=0x0A00 -DWINVER=0x0A00 `
    -DIMGUI_DEFINE_MATH_OPERATORS `
    -I"$PSScriptRoot\src" -I"$ImGuiRoot" -I"$ImGuiRoot\backends" `
    $sources "$OutputDir\rlx_res.o" `
    -ld3d11 -ld3dcompiler -ldxgi -ldwmapi -lcomdlg32 -lshell32 -lole32 -luuid -ladvapi32 -luser32 -lgdi32 `
    -o "$OutputDir\RLXLoader.exe"

if ($LASTEXITCODE -ne 0) {
    throw "g++ failed with exit code $LASTEXITCODE"
}

Get-Item "$OutputDir\RLXLoader.exe" | Select-Object FullName, @{n='MB';e={[math]::Round($_.Length/1MB,2)}}
