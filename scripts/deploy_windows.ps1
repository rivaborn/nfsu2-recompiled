<#
.SYNOPSIS
  Deploy the Windows build to a games folder: build\NFSU2-Recompiled.exe (+ .pdb) and the launchers. The game
  launcher's tile shows the cover the Launcher repository's tools/fetch_covers.py fetches (icons\NFSU2.png), so no
  icon.png goes in the game folder (one there would win over it).

.DESCRIPTION
  <Dest>\build\       NFSU2-Recompiled.exe, .pdb, SDL3.dll, fonts\ (the menu's); settings.ini (the menu's settings), save\save_0 (the game's profiles) and logs\ are made at the first run
  <Dest>\*.bat        launchers\*.bat: Play, Stream to TV, Stream to TV (blank this PC)
  <Dest>\*.ps1        launchers\*.ps1: asus_power_mode.ps1 (Turbo while streaming; -Setup once)
  <Dest>\game.path    the installed game's folder (the one holding SPEED2.EXE), read by the launchers

  The installed game is never changed. Saves already in <Dest>\build\save are kept.

.EXAMPLE
  powershell -ExecutionPolicy Bypass -File scripts\deploy_windows.ps1 -Dest C:\Games\NFSU2 -GameRoot "C:\Games\NFS Underground 2"
#>
param(
    [Parameter(Mandatory)] [string] $Dest,
    [Parameter(Mandatory)] [string] $GameRoot
)
$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent $PSScriptRoot
$exe = Join-Path $repo 'build\NFSU2-Recompiled.exe'
if (-not (Test-Path $exe)) { throw "No build: $exe (scripts/build.sh first)" }
if (-not (Test-Path (Join-Path $GameRoot 'SPEED2.EXE'))) { throw "No SPEED2.EXE in $GameRoot" }
foreach ($p in Get-Process NFSU2-Recompiled -ErrorAction SilentlyContinue) {
    if ($p.Path -and $p.Path.StartsWith((Join-Path $Dest 'build'), [StringComparison]::OrdinalIgnoreCase)) {
        throw "The game is running from $Dest (pid $($p.Id)): close it first"
    }
}
$build = Join-Path $Dest 'build'
New-Item -ItemType Directory -Force $build | Out-Null
Copy-Item $exe, (Join-Path $repo 'build\NFSU2-Recompiled.pdb') $build -Force
# SDL3.dll (32-bit, downloaded by the build): controllers DirectInput cannot read, such as the Switch Pro Controller over USB
$sdl = Join-Path $repo 'build\SDL3.dll'
if (Test-Path $sdl) { Copy-Item $sdl $build -Force } else { Write-Warning 'build\SDL3.dll is missing: controllers will be read by DirectInput only' }
# fonts\Baloo2-SemiBold.ttf + OFL.txt (copied by the build): our menu's and the start screen's font
$fonts = Join-Path $repo 'build\fonts'
if (Test-Path $fonts) { Copy-Item $fonts $build -Recurse -Force } else { Write-Warning 'build\fonts is missing: the menu falls back to Segoe UI' }
Copy-Item (Join-Path $repo 'launchers\*.bat'), (Join-Path $repo 'launchers\*.ps1') $Dest -Force
# game.path: one line, no trailing newline issues for "set /p"
[IO.File]::WriteAllText((Join-Path $Dest 'game.path'), (Resolve-Path $GameRoot).Path)
$commit = (git -C $repo rev-parse --short HEAD 2>$null)
$dirty = if (git -C $repo status --porcelain 2>$null) { ' (uncommitted changes)' } else { '' }
[IO.File]::WriteAllText((Join-Path $build 'build.version'), "nfsu2-recompiled $commit$dirty, deployed $(Get-Date -Format s)`r`n")
Write-Host "Deployed to $Dest (game files: $GameRoot), nfsu2-recompiled $commit$dirty"
Get-ChildItem $Dest -File | Select-Object Name, Length | Format-Table -AutoSize | Out-String | Write-Host
