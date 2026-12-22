<#
pgo_train.ps1 - profile-guided optimisation of the hot generated code (src/recomp/gen/recomp_hot.c).

Purpose : build the instrumented exe, run the scripted driving race while sweeping its counts, merge them into
          build\NFSU2-Recompiled.pgd and build the optimised exe. Measured 2026-12-21: +13 % race fps (70.7 to 80.1,
          4 A/B pairs, docs/PERFORMANCE_2026_12_21.md).
Usage   : scripts\pgo_train.ps1 -GameRoot "<installed game>" -SaveDir <a COPY of a save with a race ready>
          Needs recomp_hot.c (run_lift.py lift ... --hot work\hot.txt) and an existing build\ (cmake -G Ninja).
          Never point -SaveDir at the player's own saves: the scripted race plays in it.
Uses    : decomp\tools\perf_race.ps1 (the 'drive' route), MSVC's pgort140.dll / pgosweep.exe / pgomgr.exe.
Status  : works; the runs end by killing the game, which skips the PGO runtime's own write at exit, so the counts
          are swept while the race runs (pgosweep).
Found   : the .pgd is derived from the game's code: it stays in build\ and is never committed.
#>
param(
    [Parameter(Mandatory)] [string]$GameRoot,
    [Parameter(Mandatory)] [string]$SaveDir,
    [string]$Build = (Join-Path $PSScriptRoot '..\build'),
    [int]$SweepAt = 175
)
$ErrorActionPreference = 'Stop'
$Build = (Resolve-Path $Build).Path
$vs = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -property installationPath
$msvc = Get-ChildItem "$vs\VC\Tools\MSVC" -Directory | Sort-Object Name | Select-Object -Last 1
$bin = "$($msvc.FullName)\bin\Hostx86\x86"
function Invoke-Build([string]$mode) {
    $bat = Join-Path $env:TEMP 'nfsu2_pgo_build.bat'
    "@echo off`r`ncall `"$vs\VC\Auxiliary\Build\vcvarsall.bat`" x86 >nul`r`ncd /d `"$Build`"`r`ncmake -DNFS_HOT_PGO=$mode . >nul || exit /b 1`r`nninja`r`n" |
        Set-Content $bat -Encoding ascii
    cmd /c $bat
    if ($LASTEXITCODE) { throw "build ($mode) failed" }
}
Write-Host "[pgo] instrumented build"
Invoke-Build INSTRUMENT
Copy-Item "$bin\pgort140.dll" $Build -Force
Remove-Item "$Build\*.pgc" -ErrorAction SilentlyContinue
$out = Join-Path $env:TEMP 'nfsu2_pgo_train'
$job = Start-Job -ScriptBlock {
    param($tools, $root, $save, $out)
    & "$tools\perf_race.ps1" -Tag train -GameRoot $root -SaveDir $save -Secs 185 -Route drive -OutDir $out | Out-Null
} -ArgumentList (Join-Path $PSScriptRoot '..\decomp\tools'), $GameRoot, $SaveDir, $out
Start-Sleep $SweepAt
& "$bin\pgosweep.exe" NFSU2-Recompiled.exe "$Build\NFSU2-Recompiled!race.pgc" | Out-Null
Wait-Job $job | Out-Null; Remove-Job $job
if (-not (Test-Path "$Build\NFSU2-Recompiled!race.pgc")) { throw 'no counts were swept (did the game run?)' }
& "$bin\pgomgr.exe" /merge "$Build\NFSU2-Recompiled!race.pgc" "$Build\NFSU2-Recompiled.pgd"
Remove-Item "$Build\NFSU2-Recompiled!race.pgc", "$Build\pgort140.dll"
Write-Host "[pgo] optimised build"
Invoke-Build OPTIMIZE
Write-Host "[pgo] done: $Build\NFSU2-Recompiled.exe"
