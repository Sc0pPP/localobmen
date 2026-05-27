@echo off
setlocal

where gcc >nul 2>nul
if errorlevel 1 (
    echo GCC is not found.
    echo Install MSYS2 MinGW-w64 and run this file from "MSYS2 MinGW x64" terminal.
    echo Download: https://www.msys2.org/
    exit /b 1
)

gcc -Wall -Wextra -std=c11 -O2 src\server.c src\common.c -o server.exe -lws2_32
if errorlevel 1 exit /b 1

gcc -Wall -Wextra -std=c11 -O2 src\client.c src\common.c -o client.exe -lws2_32
if errorlevel 1 exit /b 1

echo Built server.exe and client.exe
