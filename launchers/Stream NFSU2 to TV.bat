@echo off
rem Need for Speed Underground 2, recompiled: play on the TV through MyScreen (Sunshine + Moonlight).
rem  - The game asks MyScreen to stream and waits for the TV (at most 50 s), then opens borderless over the main display,
rem    the one Sunshine captures (MyScreen's Stream layout makes the virtual display the main one). This PC's monitor
rem    stays on: work in another app there; the game keeps running and keeps the controller. Quitting the game ends the
rem    stream (a stream that was already on is used and left on).
rem  - If the TV does not connect in time the game opens here and keeps watching: connect from the TV later and the
rem    window moves to the streamed display.
rem  - Needs the MyScreen tray app (started here if it is not running: MYSCREEN_EXE, default below), with Sunshine
rem    installed and the TV's Moonlight paired.
rem  - The game keeps its own resolution and is stretched to the display: pick a 16:9 resolution in its options
rem    (1280x720, 1920x1080) for a TV.
rem  - LARECOMP_STREAM_BLANK=1 blacks out this PC's screens ("Stream NFSU2 to TV (blank this PC).bat").
rem  - Saves and the log as "Play NFSU2 Recomp.bat", which this file calls.
rem  - ROG Ally: Turbo power mode while the game streams, the previous mode after (the encoder shares the chip's power
rem    budget). Needs "asus_power_mode.ps1 -Setup" once (asks for admin); without it nothing changes. NFSU2_TURBO=0: off.
setlocal
set "LARECOMP_STREAM=1"
if not defined MYSCREEN_EXE set "MYSCREEN_EXE=C:\Coding\rivaborn\MyScreen\dist\MyScreen.exe"
rem MyScreen's port: "Port" in %APPDATA%\MyScreen\api.json (43800 where WSL reserves 47800), else 47800
set "PORT=47800"
for /f "delims=" %%p in ('powershell -NoProfile -Command "try{(Get-Content $env:APPDATA\MyScreen\api.json -Raw | ConvertFrom-Json).Port}catch{47800}"') do set "PORT=%%p"
set "HEALTH=http://127.0.0.1:%PORT%/api/v1/health"
curl.exe -s -f -m 2 %HEALTH% >nul 2>&1
if errorlevel 1 if exist "%MYSCREEN_EXE%" (
    echo Starting MyScreen...
    start "" "%MYSCREEN_EXE%"
    powershell -NoProfile -Command "for($i=0;$i -lt 30;$i++){try{Invoke-RestMethod $env:HEALTH -TimeoutSec 1 | Out-Null; exit 0}catch{Start-Sleep -Milliseconds 500}}; exit 1"
)
curl.exe -s -f -m 2 %HEALTH% >nul 2>&1
if errorlevel 1 echo MyScreen is not running on port %PORT%: the game will open on this screen.
set "TURBO="
if not "%NFSU2_TURBO%"=="0" schtasks /query /tn "NFSU2 Turbo" >nul 2>&1 && set "TURBO=1"
if defined TURBO (
    schtasks /run /tn "NFSU2 Turbo" >nul 2>&1
    echo Power mode: Turbo while streaming ^(back to the previous mode when the game closes^).
)
call "%~dp0Play NFSU2 Recomp.bat" %*
set "RC=%ERRORLEVEL%"
if defined TURBO (
    schtasks /run /tn "NFSU2 Turbo restore" >nul 2>&1
    echo Power mode: back to the previous mode.
)
endlocal & exit /b %RC%
