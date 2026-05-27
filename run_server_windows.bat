@echo off
setlocal

if not exist server.exe (
    call build_windows.bat
    if errorlevel 1 pause & exit /b 1
)

echo Server will start on port 9000.
echo If Windows Firewall asks for access, click Allow.
echo.
server.exe 9000
pause
