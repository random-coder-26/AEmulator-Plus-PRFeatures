@echo off
setlocal
cd /d "%~dp0..\..\wpwork" || exit /b 1
set "PATH=%PATH%;C:\msys64\mingw64\bin"
set "TMP=%CD%"
set "TEMP=%CD%"
python "%~dp0wp8_windows.py" . rm820.raw %*
if errorlevel 1 pause
