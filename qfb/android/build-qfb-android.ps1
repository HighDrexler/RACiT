# Builds libqfb.so (Quest for Booty for Android, arm64) with the NDK: android/CMakeLists.txt.
#
#   .\android\build-qfb-android.ps1 -StateRoot D:\some\new\folder -RacitAndroidRoot <RACiT Android checkout> `
#       -RecompDir <PPU lift: ppu_recomp.h + chunks> -SpuDir <SPU lift> [-Release NPUA80145] [-Jobs 4] [-ConfigureOnly]
#
# The output, stripped, is <StateRoot>\out\libqfb.so (the unstripped one stays in <StateRoot>\native\qfb for
# crash symbols). The RACiT Android checkout's packaging puts it in the APK beside libmain.so and libtod.so.
# QFB_ANDROID_PGO in the environment at the first configure: a merged .profdata (ToD's works for the shared runtime).
# Lower priority and few jobs by default: the lift is ~400 MB of C++ and takes a long while.
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$StateRoot,
    [Parameter(Mandatory)][string]$RacitAndroidRoot,
    [Parameter(Mandatory)][string]$RecompDir,
    [Parameter(Mandatory)][string]$SpuDir,
    [ValidateSet('NPUA80145','BCES00301')][string]$Release = 'NPUA80145',
    [string]$ToolchainsRoot = $env:RACIT_ANDROID_TOOLCHAINS,
    [string]$HostToolsRoot = $env:RACIT_ANDROID_HOSTTOOLS,
    [string]$PythonExecutable = 'python',
    [ValidateRange(1,24)][int]$Jobs = 4,
    [string[]]$Targets = @('qfb'),
    [switch]$ConfigureOnly
)
$ErrorActionPreference = 'Stop'
$qfbRoot = Split-Path $PSScriptRoot -Parent
$state = [IO.Path]::GetFullPath($StateRoot)
$build = Join-Path $state 'native'
$out = Join-Path $state 'out'
$ndk = Join-Path $ToolchainsRoot 'android-ndk-r29'
$llvm = Join-Path $ndk 'toolchains\llvm\prebuilt\windows-x86_64'
$cmake = Join-Path $HostToolsRoot 'cmake\bin\cmake.exe'
$ninja = Join-Path $HostToolsRoot 'ninja.exe'
foreach ($required in @($cmake, $ninja, $PythonExecutable, (Join-Path $ndk 'build\cmake\android.toolchain.cmake'),
                        (Join-Path $RacitAndroidRoot 'tools\SDL2-src\CMakeLists.txt'),
                        (Join-Path $RecompDir 'ppu_recomp.h'), (Join-Path $SpuDir 'jobmods_register.c'))) {
    if (!(Test-Path -LiteralPath $required)) { throw "Missing: $required" }
}
# Never reuse another source tree's build state.
$cachePath = Join-Path $build 'CMakeCache.txt'
if (Test-Path -LiteralPath $cachePath) {
    $homeLine = Get-Content -LiteralPath $cachePath | Where-Object { $_ -like 'CMAKE_HOME_DIRECTORY:INTERNAL=*' } | Select-Object -First 1
    $expected = [IO.Path]::GetFullPath((Join-Path $qfbRoot 'android')).Replace('\','/').TrimEnd('/')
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

Invoke-Checked $cmake @('-S', (Join-Path $qfbRoot 'android'), '-B', $build, '-G', 'Ninja',
    "-DCMAKE_MAKE_PROGRAM=$($ninja.Replace('\','/'))",
    "-DCMAKE_TOOLCHAIN_FILE=$($ndk.Replace('\','/'))/build/cmake/android.toolchain.cmake",
    "-DPython3_EXECUTABLE=$($PythonExecutable.Replace('\','/'))",
    "-DRACIT_ANDROID_ROOT=$($RacitAndroidRoot.Replace('\','/'))",
    "-DQFB_RECOMP_DIR=$($RecompDir.Replace('\','/'))",
    "-DQFB_SPU_DIR=$($SpuDir.Replace('\','/'))",
    "-DQFB_RELEASE=$Release",
    '-DANDROID_ABI=arm64-v8a', '-DANDROID_PLATFORM=android-29', '-DANDROID_STL=c++_shared',
    '-DANDROID_SUPPORT_FLEXIBLE_PAGE_SIZES=ON', '-DCMAKE_BUILD_TYPE=Release', '-DCMAKE_OBJECT_PATH_MAX=240')
if ($ConfigureOnly) { Write-Output "Configured: $build"; exit 0 }

Invoke-Checked $cmake (@('--build', $build, '--parallel', "$Jobs", '--target') + $Targets)
if ($Targets -contains 'qfb') {
    $lib = Join-Path $build 'qfb\libqfb.so'
    if (!(Test-Path -LiteralPath $lib)) { throw "Not built: $lib" }
    Invoke-Checked (Join-Path $llvm 'bin\llvm-strip.exe') @('--strip-unneeded', $lib, '-o', (Join-Path $out 'libqfb.so'))
    $h = Get-FileHash -LiteralPath (Join-Path $out 'libqfb.so') -Algorithm SHA256
    Write-Output "libqfb.so: $((Get-Item (Join-Path $out 'libqfb.so')).Length) bytes, sha256 $($h.Hash.ToLowerInvariant())"
}
