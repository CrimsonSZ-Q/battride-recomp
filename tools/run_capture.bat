@echo off
cd /d "%~dp0\.."
del frame_*.bmp >nul 2>nul
set CELLMARK_DUMP=0
start /b build\krbw.exe > thread_dump_out.log 2> thread_dump_err.log
ping -n 12 127.0.0.1 >nul
taskkill /f /im krbw.exe >nul 2>nul
echo Done
