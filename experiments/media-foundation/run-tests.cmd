@echo off
setlocal
cd /d "%~dp0"
set "FAILED=0"
(
  echo Media Foundation decoder probe - synthetic clear H.264
  for %%F in (720p.mp4 1080p.mp4 1080i.mp4) do (
    echo.
    echo ===== %%F =====
    mf-probe.exe "%%F"
    if errorlevel 1 set "FAILED=1"
  )
) > mf-report.txt 2>&1
type mf-report.txt
exit /b %FAILED%
