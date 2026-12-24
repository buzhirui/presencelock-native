@echo off
cd /d "%~dp0"
set "EXE=dist\electron\PresenceLock-win32-x64\PresenceLock.exe"
if exist "%EXE%" (
  "%EXE%" %*
) else (
  set "PY=C:\Python313\python.exe"
  if exist "%PY%" (
    "%PY%" main_ui.py %*
  ) else (
    python main_ui.py %*
  )
)
echo.
echo Exited.
pause
