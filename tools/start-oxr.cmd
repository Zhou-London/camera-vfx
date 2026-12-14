@echo off
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0oxr.ps1" start
if errorlevel 1 pause
