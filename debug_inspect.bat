@echo off
cd /d "%~dp0"
set "EXE=dist\PresenceLock\PresenceLockInspect.exe"
if exist "%EXE%" (
  "%EXE%" %*
) else (
  set "PY=C:\Python313\python.exe"
  if exist "%PY%" (
    "%PY%" presence_lock.py --inspect %*
  ) else (
    python presence_lock.py --inspect %*
  )
)
echo.
echo Exited.
pause
