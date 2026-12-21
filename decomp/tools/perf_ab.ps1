<#
purpose: interleaved A/B of two settings in the race (A B B A per pair), each run summarised; for a switch
  (environment variables) or two builds
usage:   perf_ab.ps1 -Name <label> -GameRoot <folder with SPEED2.EXE> -SaveDir <test save COPY> [-Pairs 2]
  [-A @{ NFSU2_D3D_FILTER='0' }] [-B @{}] [-ExeA <exe>] [-ExeB <exe>] [-Secs 140]. Frame times only
  (NFSU2_PERF=2) unless -A/-B set NFSU2_PERF. Nothing else heavy may run meanwhile (no builds).
used:    the race speed work, 2026-12-21 (D3D_DIRECT, the x87 window, local registers, D3D_FILTER, the native-range
  check, KEEP_CHEAP, NATIVE32_SPIN)
status:  active
found:   windows-decompile-and-recompile/15-performance-optimization.md "How to measure"
outputs: one perf_race.ps1 folder per run, <Name>_<pair><A|B>
#>
param(
    [Parameter(Mandatory)] [string] $Name,
    [Parameter(Mandatory)] [string] $GameRoot,
    [Parameter(Mandatory)] [string] $SaveDir,
    [int] $Pairs = 2,
    [hashtable] $A = @{},
    [hashtable] $B = @{},
    [string] $ExeA = '',
    [string] $ExeB = '',
    [int] $Secs = 140
)
$run = Join-Path $PSScriptRoot 'perf_race.ps1'
$sum = Join-Path $PSScriptRoot 'perf_summary.ps1'
foreach ($i in 1..$Pairs) {
    $order = if ($i % 2) { 'A', 'B' } else { 'B', 'A' }
    foreach ($side in $order) {
        $envs = @{ NFSU2_PERF = '2' }
        foreach ($k in ($(if ($side -eq 'A') { $A } else { $B })).Keys) { $envs[$k] = $(if ($side -eq 'A') { $A } else { $B })[$k] }
        $exe = if ($side -eq 'A') { $ExeA } else { $ExeB }
        $tag = "${Name}_$i$side"
        & $run -Tag $tag -GameRoot $GameRoot -SaveDir $SaveDir -Secs $Secs -Env $envs -Exe $exe | Out-Null
        & $sum -Tag $tag
        Start-Sleep 6
    }
}
