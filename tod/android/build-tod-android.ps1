# Builds libtod.so (Tools of Destruction for Android, arm64) with the NDK: android/CMakeLists.txt.
#
#   .\android\build-tod-android.ps1 -StateRoot D:\some\new\folder -RacitAndroidRoot <RACiT Android checkout> `
#       -LiftRoot <folder holding recompiled\ and spu\> [-Jobs 4] [-Targets tod] [-ConfigureOnly]
#
# The output, stripped, is <StateRoot>\out\libtod.so (the unstripped one stays in <StateRoot>\native\tod for
# crash symbols). The RACiT Android checkout's packaging puts it in the APK beside libmain.so.
# Lower priority and few jobs by default: the lift is ~400 MB of C++ and takes a long while.
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$StateRoot,
    [Parameter(Mandatory)][string]$RacitAndroidRoot,
    [Parameter(Mandatory)][string]$LiftRoot,
    [string]$ToolchainsRoot = $env:RACIT_ANDROID_TOOLCHAINS,
    [string]$HostToolsRoot = $env:RACIT_ANDROID_HOSTTOOLS,
    [string]$PythonExecutable = 'python',
    [ValidateRange(1,24)][int]$Jobs = 4,
    [string[]]$Targets = @('tod'),
    [switch]$ConfigureOnly
)
$ErrorActionPreference = 'Stop'
$todRoot = Split-Path $PSScriptRoot -Parent
$state = [IO.Path]::GetFullPath($StateRoot)
$build = Join-Path $state 'native'
$out = Join-Path $state 'out'
$ndk = Join-Path $ToolchainsRoot 'android-ndk-r29'
$llvm = Join-Path $ndk 'toolchains\llvm\prebuilt\windows-x86_64'
$cmake = Join-Path $HostToolsRoot 'cmake\bin\cmake.exe'
$ninja = Join-Path $HostToolsRoot 'ninja.exe'
foreach ($required in @($cmake, $ninja, $PythonExecutable, (Join-Path $ndk 'build\cmake\android.toolchain.cmake'),
                        (Join-Path $RacitAndroidRoot 'tools\SDL2-src\CMakeLists.txt'),
                        (Join-Path $LiftRoot 'recompiled\ppu_recomp.h'))) {
    if (!(Test-Path -LiteralPath $required)) { throw "Missing: $required" }
}
# Never reuse another source tree's build state.
$cachePath = Join-Path $build 'CMakeCache.txt'
if (Test-Path -LiteralPath $cachePath) {
    $homeLine = Get-Content -LiteralPath $cachePath | Where-Object { $_ -like 'CMAKE_HOME_DIRECTORY:INTERNAL=*' } | Select-Object -First 1
    $expected = [IO.Path]::GetFullPath((Join-Path $todRoot 'android')).Replace('\','/').TrimEnd('/')
    if (!$homeLine -or $homeLine.Substring('CMAKE_HOME_DIRECTORY:INTERNAL='.Length).TrimEnd('/') -ine $expected) {
        throw 'This state folder belongs to another source tree: pass a new -StateRoot.'
    }
}
function Invoke-Checked([string]$Exe, [string[]]$Arguments) {
    # A tool's warnings on stderr are not failures (Windows PowerShell turns redirected stderr into errors).
    $previous = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    try { & $Exe @Arguments 2>&1 | ForEach-Object { "$_" } }
    finally { $ErrorActionPreference = $previous }
    if ($LASTEXITCODE -ne 0) { throw "$Exe failed ($LASTEXITCODE)" }
}
New-Item -ItemType Directory -Force -Path $build, $out, (Join-Path $state 'temp') | Out-Null
$env:TEMP = Join-Path $state 'temp'
$env:TMP = $env:TEMP
$env:PYTHONDONTWRITEBYTECODE = '1'
$env:TOD_PYTHON = $PythonExecutable
[Diagnostics.Process]::GetCurrentProcess().PriorityClass = 'BelowNormal'   # the compilers inherit it

Invoke-Checked $cmake @('-S', (Join-Path $todRoot 'android'), '-B', $build, '-G', 'Ninja',
    "-DCMAKE_MAKE_PROGRAM=$($ninja.Replace('\','/'))",
    "-DCMAKE_TOOLCHAIN_FILE=$($ndk.Replace('\','/'))/build/cmake/android.toolchain.cmake",
    "-DPython3_EXECUTABLE=$($PythonExecutable.Replace('\','/'))",
    "-DRACIT_ANDROID_ROOT=$($RacitAndroidRoot.Replace('\','/'))",
    "-DTOD_LIFT_ROOT=$($LiftRoot.Replace('\','/'))",
    '-DANDROID_ABI=arm64-v8a', '-DANDROID_PLATFORM=android-29', '-DANDROID_STL=c++_shared',
    '-DANDROID_SUPPORT_FLEXIBLE_PAGE_SIZES=ON', '-DCMAKE_BUILD_TYPE=Release', '-DCMAKE_OBJECT_PATH_MAX=240')
if ($ConfigureOnly) { Write-Output "Configured: $build"; exit 0 }

Invoke-Checked $cmake (@('--build', $build, '--parallel', "$Jobs", '--target') + $Targets)
if ($Targets -contains 'tod') {
    $lib = Join-Path $build 'tod\libtod.so'
    if (!(Test-Path -LiteralPath $lib)) { throw "Not built: $lib" }
    Invoke-Checked (Join-Path $llvm 'bin\llvm-strip.exe') @('--strip-unneeded', $lib, '-o', (Join-Path $out 'libtod.so'))
    $h = Get-FileHash -LiteralPath (Join-Path $out 'libtod.so') -Algorithm SHA256
    Write-Output "libtod.so: $((Get-Item (Join-Path $out 'libtod.so')).Length) bytes, sha256 $($h.Hash.ToLowerInvariant())"
}
