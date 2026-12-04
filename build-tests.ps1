# Builds the injection harness: tests\out\testhost.exe, payload.dll, inject_test.exe
# Requires g++ on PATH.

param(
    [string]$OutputDir = "$PSScriptRoot\tests\out"
)

$ErrorActionPreference = 'Stop'
New-Item -ItemType Directory -Force -Path $OutputDir | Out-Null

$common = @('-std=c++20', '-O2', '-municode', '-DUNICODE', '-D_UNICODE', '-DNOMINMAX', '-DWIN32_LEAN_AND_MEAN',
            '-D_WIN32_WINNT=0x0A00', '-DWINVER=0x0A00', "-I$PSScriptRoot\src")

Write-Host 'building testhost.exe'
& g++ -std=c++20 -O2 @('-DUNICODE', '-D_UNICODE', '-DNOMINMAX', '-DWIN32_LEAN_AND_MEAN',
    '-D_WIN32_WINNT=0x0A00', '-DWINVER=0x0A00') "$PSScriptRoot\tests\host.c" -o "$OutputDir\testhost.exe" -static
if ($LASTEXITCODE -ne 0) { throw 'testhost build failed' }

Write-Host 'building payload.dll and payload2.dll'
& g++ $common -shared "$PSScriptRoot\tests\payload.c" -o "$OutputDir\payload.dll" -static-libgcc -static-libstdc++
if ($LASTEXITCODE -ne 0) { throw 'payload build failed' }

& g++ $common '-DRLX_TAG=\"two\"' -shared "$PSScriptRoot\tests\payload.c" -o "$OutputDir\payload2.dll" -static-libgcc -static-libstdc++
if ($LASTEXITCODE -ne 0) { throw 'payload2 build failed' }

Write-Host 'building inject_test.exe'
$sources = @(
    "$PSScriptRoot\tests\inject_test.cpp",
    "$PSScriptRoot\src\core\injector.cpp",
    "$PSScriptRoot\src\core\process.cpp",
    "$PSScriptRoot\src\core\text.cpp"
)
& g++ @common -Wall -Wextra @sources -o "$OutputDir\inject_test.exe" -static -static-libgcc -static-libstdc++ `
    -lpsapi -lntdll -lshell32
if ($LASTEXITCODE -ne 0) { throw 'inject_test build failed' }

Get-ChildItem $OutputDir | Select-Object Name, Length | Format-Table -AutoSize
