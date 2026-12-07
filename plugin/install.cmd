@echo off
setlocal
rem Gamepad Background Input: installs the OBS plugin for every user of this PC.
set "NAME=gamepad-background-input"
set "SRC=%~dp0%NAME%"
set "DEST=%ProgramData%\obs-studio\plugins\%NAME%"

if not exist "%SRC%\%NAME%.dll" (
  echo Can't find %NAME%\%NAME%.dll next to this file.
  echo Unzip the whole download first, then run install.cmd from the unzipped folder.
  pause
  exit /b 1
)

tasklist /FI "IMAGENAME eq obs64.exe" /NH 2>nul | find /I "obs64.exe" >nul
if not errorlevel 1 (
  echo OBS is open. Close OBS, then run install.cmd again.
  pause
  exit /b 1
)

robocopy "%SRC%" "%DEST%" /E /NFL /NDL /NJH /NJS /NP >nul
if errorlevel 8 (
  echo Copying to %DEST% failed.
  pause
  exit /b 1
)

echo Installed to %DEST%
echo.
echo Start OBS. Controller overlays in browser sources now keep working
echo while you're in a game. To check: Help, Log Files, View Current Log,
echo and look for lines starting with [gamepad-background-input].
pause
