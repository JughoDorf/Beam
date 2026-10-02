@echo off
setlocal
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvarsall.bat" AMD64 >nul
if not defined QTDIR set QTDIR=%USERPROFILE%\Qt\6.11.2\msvc2022_64
set PATH=%QTDIR%\bin;%~dp0..\..\libs\windows\lib\x64;%PATH%
set QT_QPA_PLATFORM=offscreen
cd /d "%~dp0"
qmake.exe discovery_test.pro
if errorlevel 1 exit /b 1
nmake /nologo release
if errorlevel 1 exit /b 1
release\beam-discovery-test.exe
exit /b %errorlevel%
