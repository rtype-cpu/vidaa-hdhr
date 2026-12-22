@echo off
rem Takes Live TV HDHR off the TV again: removes what the installer put there and puts back what it replaced.
cd /d "%~dp0"
where py >nul 2>nul
if not errorlevel 1 (
  py -3 installer\install.py --uninstall %*
  goto done
)
where python >nul 2>nul
if not errorlevel 1 (
  python installer\install.py --uninstall %*
  goto done
)
echo Python 3 is needed and was not found. Get it from https://www.python.org/downloads/
:done
echo.
pause
