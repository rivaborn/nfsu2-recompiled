@echo off
rem Need for Speed Underground 2, recompiled (nfsu2-recompiled): play.
rem  - The game is build\NFSU2-Recompiled.exe, run on the installed game's files (the folder in game.path next to this
rem    file, written by scripts\deploy_windows.ps1; NFSU2_ROOT overrides it). The installed game is never changed.
rem  - In a window by default; set NFSU2_ARGS=--fullscreen for exclusive full screen.
rem  - Saves: the game's profiles are kept in build\save\save_0\NFS Underground 2\ (--save-dir) instead of Local
rem    AppData. They are synced with the save store on .15 before the game and pushed after it (app "nfsu2"; needs
rem    %LOCALAPPDATA%\saves\Saves.cmd from "saves.py setup", else nothing changes).
rem  - Stream to TV: "Stream NFSU2 to TV.bat" (it sets LARECOMP_STREAM=1 and calls this file).
rem  - Log of the last session: logs\play.log in the build folder (the host also writes logs\run_<time>.log there).
rem  - ROG Ally: Turbo power mode while the game runs, the previous mode after (measured: more fps played here and
rem    streamed). Needs "asus_power_mode.ps1 -Setup" once (asks for admin); without it nothing changes. NFSU2_TURBO=0: off.
rem Made from the saves repository's launchers\template-wait.bat: keep everything from :saves down unchanged.
setlocal
rem Each step is announced with the time, so a long wait shows which step it is in.
set "APP=nfsu2"
set "EXE=NFSU2-Recompiled.exe"
set "B=%~dp0build"
set "ROOT=C:\Games\NFS Underground 2"
if exist "%~dp0game.path" set /p ROOT=<"%~dp0game.path"
if defined NFSU2_ROOT set "ROOT=%NFSU2_ROOT%"
call :say Launcher for %APP%. Game folder: %B%
if not exist "%B%\%EXE%" (echo %EXE% not found in "%B%" & pause & exit /b 1)
if not exist "%ROOT%\SPEED2.EXE" (echo SPEED2.EXE not found in "%ROOT%": put the installed game's folder in game.path & pause & exit /b 1)
tasklist /FI "IMAGENAME eq %EXE%" | "%SystemRoot%\System32\find.exe" /I "%EXE%" >nul && (
    echo %EXE% is already running. Close it first.
    pause
    exit /b 1
)
if not exist "%B%\logs" mkdir "%B%\logs"
if not exist "%B%\save\save_0" mkdir "%B%\save\save_0"
cd /d "%B%"
if defined LARECOMP_STREAM call :say Stream to TV: the game waits for the TV to connect (at most 50 s), then opens on the display Sunshine captures.
call :saves pre %APP%
set "TURBO="
if not "%NFSU2_TURBO%"=="0" schtasks /query /tn "NFSU2 Turbo" >nul 2>&1 && set "TURBO=1"
if defined TURBO (
    schtasks /run /tn "NFSU2 Turbo" >nul 2>&1
    call :say Power mode: Turbo while the game runs ^(back to the previous mode when it closes^).
)
call :say Starting the game. This window waits until you close it. Log: logs\play.log
"%B%\%EXE%" --game-root "%ROOT%" --save-dir "%B%\save\save_0" --log-dir "%B%\logs" %NFSU2_ARGS% %* > "%B%\logs\play.log" 2>&1
set "RC=%ERRORLEVEL%"
call :say The game closed, exit code %RC%.
if defined TURBO (
    schtasks /run /tn "NFSU2 Turbo restore" >nul 2>&1
    call :say Power mode: back to the previous mode.
)
call :saves post %APP%
if %RC% geq 1 (
    echo The game stopped with an error. Last lines of logs\play.log:
    powershell -NoProfile -Command "Get-Content -Tail 20 '%B%\logs\play.log'"
    pause
)
endlocal & exit /b %RC%

:saves
rem Game saves: synced with the store on .15 before the game and pushed after it (the saves repository).
rem Without %LOCALAPPDATA%\saves\Saves.cmd (saves.py setup) nothing changes.
set "SAVES_CMD="
if exist "%LOCALAPPDATA%\saves\Saves.cmd" set "SAVES_CMD=%LOCALAPPDATA%\saves\Saves.cmd"
if not defined SAVES_CMD (
    call :say No save sync set up on this machine: the game uses the local save.
    exit /b 0
)
if /i "%~1"=="post" (
    call :say Pushing the save to the save server.
) else (
    call :say Syncing the save with the save server. If another machine saved more recently, its save is downloaded first.
    call :say This normally takes under a minute. If it stays here, the save server is slow or unreachable.
)
call "%SAVES_CMD%" %*
call :say Save sync finished.
exit /b 0

:say
rem One progress line, with the time: [hh:mm:ss] message
set "NOW=%time: =0%"
echo [%NOW:~0,8%] %*
