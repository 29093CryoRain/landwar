@echo off
setlocal
pushd "%~dp0" || exit /b 1

if not exist "build-release\map_editor.exe" (
    echo [ERROR] build-release\map_editor.exe was not found.
    echo [INFO] Build the map_editor target with the release preset.
    popd
    pause
    exit /b 1
)

"build-release\map_editor.exe" %*
set "EXIT_CODE=%errorlevel%"
popd
if not "%EXIT_CODE%"=="0" (
    echo [ERROR] Map editor exited with code %EXIT_CODE%.
    pause
)
exit /b %EXIT_CODE%
