@echo off
setlocal
rem Gamepad Background Input: removes the OBS plugin.
set "NAME=gamepad-background-input"
set "DEST=%ProgramData%\obs-studio\plugins\%NAME%"

tasklist /FI "IMAGENAME eq obs64.exe" /NH 2>nul | find /I "obs64.exe" >nul
if not errorlevel 1 (
  echo OBS is open. Close OBS, then run uninstall.cmd again.
  pause
  exit /b 1
)

if not exist "%DEST%" (
  echo Gamepad Background Input isn't installed.
  pause
  exit /b 0
)

rmdir /s /q "%DEST%"
if exist "%DEST%" (
  echo Couldn't remove %DEST%.
  pause
  exit /b 1
)

echo Removed %DEST%
pause
