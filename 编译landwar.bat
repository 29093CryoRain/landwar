@echo off
chcp 65001 >nul
cd /d "%~dp0"

echo [1/2] CMake configure (Ninja Release - UCRT64)...
cmake --preset release
if errorlevel 1 (
    echo [ERROR] CMake configure failed.
)

echo [2/2] CMake build...
cmake --build --preset release
if errorlevel 1 (
    echo [ERROR] CMake build failed.
)

if not exist "build-release\landwar.exe" (
    echo [ERROR] build-release\landwar.exe not found after build.
)

echo.
echo [OK] build-release\landwar.exe is ready.

pause