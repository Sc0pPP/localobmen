@echo off
setlocal

if "%1"=="clean" goto clean
if "%1"=="server" goto server
if "%1"=="client" goto client
if "%1"=="" goto all

echo Usage:
echo   make
echo   make server
echo   make client
echo   make clean
exit /b 1

:all
call :server
if errorlevel 1 exit /b 1
call :client
if errorlevel 1 exit /b 1
echo Built server.exe and client.exe
exit /b 0

:server
where gcc >nul 2>nul
if errorlevel 1 goto no_gcc
gcc -Wall -Wextra -std=c11 -O2 src\server.c src\common.c -o server.exe -lws2_32
exit /b %errorlevel%

:client
where gcc >nul 2>nul
if errorlevel 1 goto no_gcc
gcc -Wall -Wextra -std=c11 -O2 src\client.c src\common.c -o client.exe -lws2_32
exit /b %errorlevel%

:clean
del server.exe 2>nul
del client.exe 2>nul
echo Cleaned
exit /b 0

:no_gcc
echo GCC is not found.
echo Install MSYS2 MinGW-w64:
echo   pacman -S --needed mingw-w64-x86_64-gcc
exit /b 1
