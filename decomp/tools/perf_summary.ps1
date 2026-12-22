<#
purpose: summarise one perf_race.ps1 run: average fps over the last six 5-second windows (the race), their range,
  the median frame (middle two windows' medians), the average p95 and share of frames over 16.7 ms (60 fps missed)
usage:   perf_summary.ps1 -Tag <name> [-OutDir <folder>] [-Windows 6 (14 for -Route drive)] [-Object]
used:    the race speed work, 2026-12-21 (every A/B line in docs/PERFORMANCE_2026_12_21.md)
status:  active
found:   windows-decompile-and-recompile/15-performance-optimization.md "How to measure"
inputs:  <OutDir>\<Tag>\err.txt from perf_race.ps1
#>
param(
    [Parameter(Mandatory)] [string] $Tag,
    [string] $OutDir = '',
    [int] $Windows = 6,
    [switch] $Object   # return the numbers as an object (perf_ab.ps1 pools them), not a line
)
$repo = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
if (-not $OutDir) { $OutDir = Join-Path $repo 'logs\perf' }
$log = Join-Path (Join-Path $OutDir $Tag) 'err.txt'
$w = @(Select-String $log -Pattern '\[perf\] [0-9.]+ s: (\d+) frames ([0-9.]+) fps \| ms median ([0-9.]+) p95 ([0-9.]+)' |
    ForEach-Object { $g = $_.Matches[0].Groups; $o = if ($_.Line -match 'over 16\.7 ms ([0-9.]+)%') { [double]$matches[1] } else { -1 }
        , @([double]$g[2].Value, [double]$g[3].Value, [double]$g[4].Value, $o) })
if ($w.Count -lt $Windows) { "[$Tag] only $($w.Count) perf windows (crashed or too short?)"; return }
$last = $w[ - $Windows..-1]
$fps = $last | ForEach-Object { $_[0] } | Measure-Object -Average -Minimum -Maximum
$meds = @($last | ForEach-Object { $_[1] } | Sort-Object)
$mid = [int][math]::Floor(($meds.Count - 1) / 2)
$med = ($meds[$mid..($meds.Count - 1 - $mid)] | Measure-Object -Average).Average
$p95 = ($last | ForEach-Object { $_[2] } | Measure-Object -Average).Average
$o16 = ($last | ForEach-Object { $_[3] } | Measure-Object -Average).Average
if ($Object) { return [pscustomobject]@{ Tag = $Tag; Fps = $fps.Average; Median = $med; P95 = $p95; Over16 = $o16 } }
"[{0}] last {1} windows: fps {2:N1} (range {3:N1}-{4:N1}), frame median {5:N1} ms, p95 avg {6:N1} ms{7}" -f `
    $Tag, $Windows, $fps.Average, $fps.Minimum, $fps.Maximum, $med, $p95, $(if ($o16 -ge 0) { ', over 16.7 ms {0:N1} %' -f $o16 } else { '' })
