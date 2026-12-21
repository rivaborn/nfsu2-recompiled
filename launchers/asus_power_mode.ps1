<#
asus_power_mode.ps1 - ROG Ally (ASUS) operating mode for streaming: Turbo while the game streams, the previous mode after.

The mode (Silent / Performance / Turbo) is the firmware's thermal policy, which sets the chip's power limit. It is set
through ASUS's WMI interface (AsusAtkWmi_WMNB, device 0x00120075: 0 Performance, 1 Turbo, 2 Silent, as G-Helper sets
it), which needs admin rights and no ASUS software. The Windows power plans named after the modes do not set it.
Reading the mode back does not work on the ROG Ally (it reads 3 in every mode), so "restore" sets a fixed mode:
Performance, or NFSU2_RESTORE_MODE=0/1/2 (machine environment, as the task sees it). So:

  asus_power_mode.ps1 -Setup           once, asks for admin (UAC): registers the tasks "NFSU2 Turbo" and
                                       "NFSU2 Turbo restore", run with highest privileges as this user, which the
                                       stream launcher starts without a prompt (schtasks /run)
  asus_power_mode.ps1 -Apply turbo     (the task) sets Turbo
  asus_power_mode.ps1 -Apply restore   (the task) sets Performance (or NFSU2_RESTORE_MODE)
  asus_power_mode.ps1 -Status          what the tasks last did (the log)
  asus_power_mode.ps1 -Remove          asks for admin, removes both tasks

Log: %ProgramData%\nfsu2-recompiled\asus_power_mode.log. With ASUS's Armoury Crate installed it enforces its own
mode and limits: this is meant for a machine without it.
#>
param(
    [switch] $Setup,
    [ValidateSet('turbo', 'restore')] [string] $Apply,
    [switch] $Status,
    [switch] $Remove
)
$ErrorActionPreference = 'Stop'
$dir = Join-Path $env:ProgramData 'nfsu2-recompiled'
$log = Join-Path $dir 'asus_power_mode.log'
$DEV = [uint32]0x00120075
$names = @{ 0 = 'Performance'; 1 = 'Turbo'; 2 = 'Silent' }

function Write-Log([string] $m) {
    New-Item -ItemType Directory -Force $dir | Out-Null
    Add-Content $log ("{0:yyyy-MM-dd HH:mm:ss} {1}" -f (Get-Date), $m)
}
function Get-Wmnb { Get-CimInstance -Namespace root/wmi -ClassName AsusAtkWmi_WMNB }
function Set-Mode([int] $m) {
    $r = Invoke-CimMethod -InputObject (Get-Wmnb) -MethodName DEVS -Arguments @{ Device_ID = $DEV; Control_status = [uint32]$m }
    return $r.result
}

if ($Setup -or $Remove) {
    $admin = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
    if (-not $admin) {
        $arg = '-NoProfile -ExecutionPolicy Bypass -File "{0}" {1}' -f $PSCommandPath, $(if ($Setup) { '-Setup' } else { '-Remove' })
        $p = Start-Process powershell -Verb RunAs -ArgumentList $arg -Wait -PassThru
        exit $p.ExitCode
    }
    foreach ($t in 'NFSU2 Turbo', 'NFSU2 Turbo restore') {
        if (Get-ScheduledTask -TaskName $t -ErrorAction SilentlyContinue) { Unregister-ScheduledTask -TaskName $t -Confirm:$false }
    }
    if ($Remove) { Write-Log 'tasks removed'; exit 0 }
    $user = [Security.Principal.WindowsIdentity]::GetCurrent().Name
    $principal = New-ScheduledTaskPrincipal -UserId $user -LogonType Interactive -RunLevel Highest
    $settings = New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries -ExecutionTimeLimit (New-TimeSpan -Minutes 2)
    foreach ($m in 'turbo', 'restore') {
        $act = New-ScheduledTaskAction -Execute 'powershell.exe' -Argument ('-NoProfile -WindowStyle Hidden -ExecutionPolicy Bypass -File "{0}" -Apply {1}' -f $PSCommandPath, $m)
        $name = if ($m -eq 'turbo') { 'NFSU2 Turbo' } else { 'NFSU2 Turbo restore' }
        Register-ScheduledTask -TaskName $name -Action $act -Principal $principal -Settings $settings -Description 'nfsu2-recompiled: ASUS operating mode while streaming (asus_power_mode.ps1)' | Out-Null
    }
    Write-Log ("setup: tasks registered for {0}" -f $user)
    exit 0
}

if ($Apply) {
    try {
        if ($Apply -eq 'turbo') {
            $r = Set-Mode 1
            Write-Log ("turbo: set 1 (Turbo) -> result {0}" -f $r)
        } else {
            $m = 0
            if ($env:NFSU2_RESTORE_MODE -match '^[012]$') { $m = [int]$env:NFSU2_RESTORE_MODE }
            $r = Set-Mode $m
            Write-Log ("restore: set {0} ({1}) -> result {2}" -f $m, $names[$m], $r)
        }
    } catch { Write-Log "$Apply failed: $($_.Exception.Message)"; exit 1 }
    exit 0
}

if ($Status) {
    foreach ($t in 'NFSU2 Turbo', 'NFSU2 Turbo restore') {
        $s = Get-ScheduledTask -TaskName $t -ErrorAction SilentlyContinue
        "{0}: {1}" -f $t, $(if ($s) { $s.State } else { 'not set up (run -Setup)' })
    }
    if (Test-Path $log) { Get-Content $log -Tail 10 }
    exit 0
}
Get-Help $PSCommandPath
