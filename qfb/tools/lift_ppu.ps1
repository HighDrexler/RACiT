<#
.SYNOPSIS
  Lifts elf\EBOOT.ELF to C++ with ps3recomp's ppu_lifter.py (output: recompiled\).

.DESCRIPTION
  Same recipe as dod3-recomp\docs\BUILDING.md ("Lifting the PPU code"), minus the
  game-specific --hook list:
    ppu_loader.py   (once; writes out\v100\EBOOT.{functions,imports,image,loader}.json)
    ppu_lifter.py --functions ... --hle-stubs ... --code-end ... --nonvolatile-locals

  --code-end is the end of the last executable section of the ELF, computed by
  tools\elf_code_end.py from the section headers (SHF_EXECINSTR). For this EBOOT:
  .text 0x10280..0x839628 plus the import-stub sections ..0x83A50C -> 0x83A50C (US disc BCUS98127;
  the European EBOOT had 0x8393A8 / 0x83A28C).
  (It stops .rodata in the R-X segment, 0x83A50C..0x83C648, from being promoted
  to functions; the import stubs must stay inside it, see ppu_lifter.py
  _outside_code.)  Use -CodeEnd to override.

  Does not need the compilers; needs the .venv and a ps3recomp checkout.
#>
param(
    [ValidateSet("NPUA80145", "BCES00301")]
    [string]$Release = "NPUA80145",    # USA PSN 1.00 (main build) / European disc 1.01: picks the defaults below
    [string]$Ps3recompDir = "",        # default: .\ps3recomp, else ..\ref\dod3-recomp\ps3recomp
    [string]$Elf     = "",               # default: elf\EBOOT.ELF (EU) / elf\NPUA80145\EBOOT.ELF (US)
    [string]$OutDir  = "",               # ppu_loader.py output; default out\v101 (EU 1.01) / out\NPUA80145
    [string]$Recomp  = "",               # lifter output (CMake RECOMP_DIR); default out\qfb\recompiled_split (EU) /
                                         # out\qfb\recompiled_us (US), tools\build_qfb.cmd's defaults
    [string]$CodeEnd = "",             # hex; default: computed from the ELF
    [switch]$SkipLoader,               # reuse the JSONs already in $OutDir
    [string]$Functions = "",           # function list for the lifter; default: $OutDir\<stem>.functions.split.json,
                                       # made here by tools\qfb_split_stubs.py from the loader's list: each of the 2,349
                                       # TOC-switch linker stubs a function of its own (without it each stub is lifted to
                                       # the end of its range: 761 MB of lifted code in 30 files, 158 MB in 4 with it)
    [switch]$NoSplit,                  # lift the loader's list as it is (the first lift, out\qfb\recompiled_first)
    [int]$Jobs = 0                     # 0 = lifter default (CPU count)
)
$ErrorActionPreference = "Stop"
# Lua 5.1 setjmp/longjmp hooks (luaD_rawrunprotected, longjmp; src/qfb_release.h QFB_LUA_*), per release.
if ($Release -eq "NPUA80145") {
    if (-not $Elf) { $Elf = "elf\NPUA80145\EBOOT.ELF" }; if (-not $OutDir) { $OutDir = "out\NPUA80145" }
    if (-not $Recomp) { $Recomp = "out\qfb\recompiled_us" }; $luaHooks = @("0x560090", "0x6FF744")
} else {
    if (-not $Elf) { $Elf = "elf\EBOOT.ELF" }; if (-not $OutDir) { $OutDir = "out\v101" }
    if (-not $Recomp) { $Recomp = "out\qfb\recompiled_split" }; $luaHooks = @("0x5601A8", "0x6FF864")
}
Write-Host "release:   $Release"
$root = Split-Path -Parent $PSScriptRoot
Set-Location $root

$py = Join-Path $root ".venv\Scripts\python.exe"
if (-not (Test-Path $py)) { throw "no .venv: python -m venv .venv; .venv\Scripts\pip install -r <ps3recomp>\tools\requirements.txt" }

if (-not $Ps3recompDir) {
    foreach ($c in @("ps3recomp", "..\ref\dod3-recomp\ps3recomp")) {
        if (Test-Path (Join-Path $c "tools\ppu_lifter.py")) { $Ps3recompDir = $c; break }
    }
}
if (-not $Ps3recompDir -or -not (Test-Path (Join-Path $Ps3recompDir "tools\ppu_lifter.py"))) {
    throw "ps3recomp not found: add the submodule or pass -Ps3recompDir"
}
Write-Host "ps3recomp: $Ps3recompDir"
if (-not (Test-Path $Elf)) { throw "missing $Elf (decrypt the EBOOT with tools\self2elf.py)" }

if (-not $CodeEnd) { $CodeEnd = (& $py tools\elf_code_end.py $Elf).Trim() }
Write-Host "code-end:  $CodeEnd"

$stem = [IO.Path]::GetFileNameWithoutExtension($Elf)      # EBOOT
if (-not $SkipLoader -or -not (Test-Path "$OutDir\$stem.functions.json")) {
    & $py "$Ps3recompDir\tools\ppu_loader.py" $Elf -o "$OutDir\"
    if ($LASTEXITCODE -ne 0) { throw "ppu_loader.py failed" }
}

if (-not $Functions) {
    $Functions = "$OutDir\$stem.functions.json"
    if (-not $NoSplit) {
        $split = "$OutDir\$stem.functions.split.json"
        & $py tools\qfb_split_stubs.py $Elf $Functions $split
        if ($LASTEXITCODE -ne 0) { throw "qfb_split_stubs.py failed" }
        $Functions = $split
    }
}
Write-Host "functions: $Functions"

$liftArgs = @(
    "$Ps3recompDir\tools\ppu_lifter.py", $Elf,
    "--functions", $Functions,
    "--hle-stubs", "$OutDir\$stem.imports.json",
    "--code-end",  $CodeEnd,
    "--nonvolatile-locals",
    # Lua 5.1 setjmp/longjmp: luaD_rawrunprotected + longjmp are native (src/stubs/lua_eh.cpp).
    # Quest for Booty addresses per release (ToD: 0x671CA8 / 0x826B34), see lua_eh.cpp.
    "--hook", $luaHooks[0], "--hook", $luaHooks[1],
    "-o", "$Recomp\"
)
if ($Jobs -gt 0) { $liftArgs += @("--jobs", "$Jobs") }
Write-Host "lifting -> $Recomp (takes minutes, writes hundreds of MB)"
& $py @liftArgs
if ($LASTEXITCODE -ne 0) { throw "ppu_lifter.py failed" }
Write-Host "done. Next: tools\build_win.bat"

