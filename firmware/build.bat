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
echo ============================================================
echo  Building BLE Mesh Health Monitor...
echo ============================================================
idf.py build
if errorlevel 1 (
    echo [FAIL] Build failed.
    pause
    exit /b 1
)

echo [OK] Build finished. Output: build\ble_mesh_health.bin
pause
