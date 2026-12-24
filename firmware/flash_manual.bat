@echo off
chcp 65001 >nul
setlocal

if not defined IDF_PATH set "IDF_PATH=D:\esp-idf"
call "%IDF_PATH%\export.bat"
if errorlevel 1 (
    echo [FAIL] ESP-IDF environment not found: %IDF_PATH%
    pause
    exit /b 1
)

cd /d "%~dp0"
set /p PORT="Enter COM port (e.g. COM5): "
if "%PORT%"=="" (
    echo [FAIL] COM port is required.
    pause
    exit /b 1
)

echo ============================================================
echo  Hold BOOT, tap RST once, then release BOOT.
echo  Port: %PORT%
echo ============================================================
pause

idf.py -p %PORT% flash
if errorlevel 1 (
    echo [FAIL] Flash failed. Check COM port / BOOT timing.
    pause
    exit /b 1
)

echo [OK] Flash done. Unplug and replug USB to boot normally.
echo Run monitor.bat to view logs.
pause
