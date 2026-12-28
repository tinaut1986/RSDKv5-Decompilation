@echo off
rem The dedicated server for Sonic Mania 3DS netplay, on this PC. Close the window to stop it.
setlocal
cd /d "%~dp0"
title Sonic Mania 3DS - dedicated server
set "PY="
where py >nul 2>nul && set "PY=py -3"
if not defined PY where python >nul 2>nul && set "PY=python"
if not defined PY (
    echo Python 3 is needed: https://www.python.org/downloads/  ^(tick "Add python.exe to PATH"^)
    pause
    exit /b 1
)
rem Windows' firewall drops what the consoles send unless there is a rule for it: asked for once, with the usual question
netsh advfirewall firewall show rule name="Sonic Mania 3DS server" >nul 2>nul
if errorlevel 1 (
    echo Windows is about to ask for permission: it is to let UDP port 35018 through its firewall, for this server only.
    powershell -NoProfile -Command "Start-Process netsh -Verb RunAs -Wait -ArgumentList 'advfirewall firewall add rule name=\"Sonic Mania 3DS server\" dir=in action=allow protocol=UDP localport=35018'"
)
echo.
echo On both consoles: ONLINE, PLAY ONLINE, DEDICATED SERVER, and the address written below.
echo It works for consoles in this home. From elsewhere, players need this home's public address, and its router must
echo send UDP port 35018 to this PC. A line appears here for each console that comes in.
echo.
%PY% server.py %*
pause
