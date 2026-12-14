@echo off
setlocal
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0oxr.ps1" start -NoWait
set "EXE=%~dp0..\build-office\Release\CameraVFX.exe"
if not exist "%EXE%" (
    echo CameraVFX Office executable not found: %EXE%
    echo Build it first with: cmake --build --preset office
    pause
    exit /b 1
)
"%EXE%" %*
