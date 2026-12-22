<#
purpose: one driving race (perf_race.ps1) with temporary game settings, sampling the GPU's 3D engine use from
  Windows' counters during the drive; prints one line: mean fps (and each 5 s window), time in Present, GPU busy
usage:   gpu_race.ps1 -Tag <name> -GameRoot <folder with SPEED2.EXE> -SaveDir <a COPY of a test save, never the
  player's> [-Override 'g_RacingResolution=3840x2160,g_FSAALevel=0'] [-Env @{ NFSU2_GPU_TIME='1' }] [-Shots <ms>]
  [-OutDir <folder>] [-Secs 185] [-SampleFrom 110]
used:    the 4K round, 2026-12-22 (about thirty runs: every table in docs/PERFORMANCE_2026_12_22_4K.md)
status:  active
found:   windows-decompile-and-recompile/15-performance-optimization.md "High resolutions: multisampling, FXAA and FSR 1"
inputs:  the build, the installed game (read only), a test save copy
outputs: <OutDir>\<Tag>\err.txt (perf_race.ps1's log) and the summary line on stdout
#>
param([Parameter(Mandatory)] [string] $Tag, [Parameter(Mandatory)] [string] $GameRoot,
      [Parameter(Mandatory)] [string] $SaveDir, [string] $Override = '', [hashtable] $Env = @{},
      [string] $Shots = '', [string] $OutDir = '', [int] $Secs = 185, [int] $SampleFrom = 110)
$race = Join-Path $PSScriptRoot 'perf_race.ps1'
# (NFSU2_REG_OVERRIDE: the game reads these settings instead of the registry's and does not save them)
$e = @{ NFSU2_PERF = '1' }; foreach ($k in $Env.Keys) { $e[$k] = $Env[$k] }
if ($Override) { $e.NFSU2_REG_OVERRIDE = $Override }
$job = Start-Job -ScriptBlock { param($race, $a)
    & $race @a 2>&1 | Select-Object -Last 6
} -ArgumentList $race, @{ Tag = $Tag; GameRoot = $GameRoot; SaveDir = $SaveDir; Secs = $Secs; Route = 'drive'; Env = $e;
                          Shots = $Shots; OutDir = $OutDir }
Start-Sleep $SampleFrom
$g = @()
for ($i = 0; $i -lt [Math]::Max(1, [int](($Secs - $SampleFrom - 10) / 5)); $i++) {
    try {
        $s = (Get-Counter '\GPU Engine(*engtype_3D)\Utilization Percentage' -ErrorAction Stop).CounterSamples
        $g += ($s | Measure-Object CookedValue -Sum).Sum
    } catch {}
    Start-Sleep 4
}
$out = Receive-Job $job -Wait; Remove-Job $job -Force
$fps = $out | ForEach-Object { if ($_ -match '([\d.]+) fps') { [double]$Matches[1] } }
$pr = $out | ForEach-Object { if ($_ -match 'in Present ([\d.]+)') { [double]$Matches[1] } }
"{0,-12} fps {1,5:N1} (last {2})  Present {3,4:N1} ms  GPU 3D {4,3:N0} % (min {5:N0} max {6:N0})" -f $Tag,
    (($fps | Measure-Object -Average).Average), ($fps -join ' '), (($pr | Measure-Object -Average).Average),
    (($g | Measure-Object -Average).Average), (($g | Measure-Object -Minimum).Minimum), (($g | Measure-Object -Maximum).Maximum)
