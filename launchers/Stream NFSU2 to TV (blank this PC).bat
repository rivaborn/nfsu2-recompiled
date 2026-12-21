@echo off
rem Need for Speed Underground 2, recompiled: on the TV, with this PC's screens blacked out ("Stream NFSU2 to TV.bat" otherwise).
setlocal
set "LARECOMP_STREAM_BLANK=1"
call "%~dp0Stream NFSU2 to TV.bat" %*
endlocal & exit /b %ERRORLEVEL%
