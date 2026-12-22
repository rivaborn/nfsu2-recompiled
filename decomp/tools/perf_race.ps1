<#
purpose: run the recompiled game into a race on a scripted route with the frame-time aid on, stop it after a time,
  and print each 5-second [perf] line (optionally screenshots at fixed times)
usage:   perf_race.ps1 -Tag <name> -GameRoot <folder with SPEED2.EXE> -SaveDir <a COPY of a test save, never the
  player's> [-Secs 140] [-Route race|drive|none|<NFSU2_TAP list>] [-Shots <ms,ms,...>] [-Env @{ NFSU2_PERF='2'; ... }]
  [-Exe <NFSU2-Recompiled.exe>] [-OutDir <folder>]. Logs go to <OutDir>\<Tag> (default: the repo's logs\perf).
used:    the race speed work, 2026-12-21 (about sixty runs: every A/B in docs/PERFORMANCE_2026_12_21.md)
status:  active
found:   windows-decompile-and-recompile/15-performance-optimization.md "How to measure"
inputs:  the build, the installed game (read only), a test save copy
outputs: <OutDir>\<Tag>\err.txt (the log), shot<ms>.bmp, crash_*.txt if it crashed
#>
param(
    [Parameter(Mandatory)] [string] $Tag,
    [Parameter(Mandatory)] [string] $GameRoot,
    [Parameter(Mandatory)] [string] $SaveDir,
    [int] $Secs = 140,
    [string] $Route = 'race',
    [string] $Shots = '',
    [hashtable] $Env = @{},
    [string] $Exe = '',
    [string] $OutDir = ''
)
$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
if (-not $Exe) { $Exe = Join-Path $repo 'build\NFSU2-Recompiled.exe' }
if (-not $OutDir) { $OutDir = Join-Path $repo 'logs\perf' }
$ld = Join-Path $OutDir $Tag
New-Item -ItemType Directory -Force $ld | Out-Null

# Quick Race > Circuit > Resort Loop > Peugeot 206 > automatic: the race starts ~95-100 s after launch (test save).
$tap = switch ($Route) {
    'race' { '20@30000,20@36000,20@44000,20@52000,20@60000,20@68000,20@76000,20@84000' }
    # the race, then Throttle held from 100 s to 185 s: the car drives (run it with -Secs 185)
    'drive' { '20@30000,20@36000,20@44000,20@52000,20@60000,20@68000,20@76000,20@84000,01@100000+85000' }
    'none' { '' }
    default { $Route }
}
$set = @{ NFSU2_PERF = '1'; NFSU2_BACKGROUND = '1' }
if ($tap) { $set.NFSU2_TAP = $tap }
if ($Shots) { $set.NFSU2_SHOT_AT = $Shots; $set.NFSU2_SHOT_PREFIX = Join-Path $ld 'shot' }
foreach ($k in $Env.Keys) { $set[$k] = $Env[$k] }
foreach ($k in $set.Keys) { Set-Item "env:$k" $set[$k] }
try {
    $p = Start-Process -FilePath $Exe -PassThru -WorkingDirectory (Split-Path -Parent $Exe) `
        -ArgumentList '--play', '--game-root', "`"$GameRoot`"", '--save-dir', "`"$SaveDir`"", '--log-dir', "`"$ld`"" `
        -RedirectStandardError (Join-Path $ld 'err.txt') -RedirectStandardOutput (Join-Path $ld 'out.txt')
} finally {
    foreach ($k in $set.Keys) { Remove-Item "env:$k" }
}
Start-Sleep $Secs
# Only the process this script started (the launcher may have started the game as a child: stop that too).
Get-CimInstance Win32_Process -Filter "ParentProcessId=$($p.Id)" -ErrorAction SilentlyContinue |
    ForEach-Object { Stop-Process -Id $_.ProcessId -ErrorAction SilentlyContinue }
if (-not $p.HasExited) { Stop-Process -Id $p.Id -ErrorAction SilentlyContinue }
Start-Sleep 2
$crash = Get-ChildItem $ld -Filter 'crash_*' -ErrorAction SilentlyContinue
if ($crash) { "[$Tag] CRASH: $($crash.Name -join ', ')" }
Select-String (Join-Path $ld 'err.txt') -Pattern '\[perf\] [0-9.]+ s:' |
    ForEach-Object { $_.Line -replace '^\[NFSU2:CPU\] \[perf\] ', '' -replace ' \| over 33.*in Present', ' | Present' }
