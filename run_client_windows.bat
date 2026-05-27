@echo off
setlocal

if not exist client.exe (
    call build_windows.bat
    if errorlevel 1 pause & exit /b 1
)

set /p SERVER_IP=Enter server IP: 
if "%SERVER_IP%"=="" (
    echo Server IP is empty.
    pause
    exit /b 1
)

client.exe %SERVER_IP% 9000
pause
