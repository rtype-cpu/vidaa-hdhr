@echo off
rem Starts the Live TV HDHR installer. Double-click it, or run it from a command prompt with options.
cd /d "%~dp0"
where py >nul 2>nul
if not errorlevel 1 (
  py -3 installer\install.py %*
  goto done
)
where python >nul 2>nul
if not errorlevel 1 (
  python installer\install.py %*
  goto done
)
echo Python 3 is needed and was not found. Get it from https://www.python.org/downloads/
echo (tick "Add python.exe to PATH" when installing), then start this again.
:done
echo.
pause
