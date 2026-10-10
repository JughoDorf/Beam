@echo off
rem Local UI/geometry tests only: owned hidden windows, no server or real input.
setlocal
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvarsall.bat" AMD64 >nul
if errorlevel 1 exit /b 1
for %%I in ("%~dp0..\..") do set SRC=%%~fI
set TEST=%SRC%\build\test-pip
if not exist "%TEST%" mkdir "%TEST%"
pushd "%TEST%"
for %%T in (pip_geometry pip_swap pip_mode) do (
    cl /nologo /utf-8 /std:c++17 /EHsc /W4 "%SRC%\tests\overlay\%%T.cpp" /Fe:%%T.exe
    if errorlevel 1 exit /b 1
    %%T.exe
    if errorlevel 1 exit /b 1
)
cl /nologo /utf-8 /std:c++17 /EHsc /W4 /DUNICODE /D_UNICODE /I"%SRC%\app" /I"%SRC%\libs\windows\include\x64\SDL2" "%SRC%\tests\overlay\pip_window.cpp" "%SRC%\app\streaming\pipwindow.cpp" /Fe:pip_window.exe /link /LIBPATH:"%SRC%\libs\windows\lib\x64" SDL2.lib user32.lib gdi32.lib
if errorlevel 1 exit /b 1
copy /y "%SRC%\libs\windows\lib\x64\SDL2.dll" . >nul
if errorlevel 1 exit /b 1
if exist "%SRC%\libs\windows\lib\x64\SDL3.dll" copy /y "%SRC%\libs\windows\lib\x64\SDL3.dll" . >nul
pip_window.exe
if errorlevel 1 exit /b 1
popd
exit /b 0
