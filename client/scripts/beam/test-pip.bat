@echo off
rem Local UI/geometry tests only: owned hidden windows, no server or real input.
setlocal enableDelayedExpansion
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvarsall.bat" AMD64 >nul
if not "!errorlevel!"=="0" exit /b !errorlevel!
for %%I in ("%~dp0..\..") do set SRC=%%~fI
set TEST=%SRC%\build\test-pip
if not exist "%TEST%" mkdir "%TEST%"
pushd "%TEST%"
for %%T in (pip_geometry pip_swap pip_mode) do (
    cl /nologo /utf-8 /std:c++17 /EHsc /W4 "%SRC%\tests\overlay\%%T.cpp" /Fe:%%T.exe
    if not "!errorlevel!"=="0" exit /b !errorlevel!
    .\%%T.exe
    if not "!errorlevel!"=="0" exit /b !errorlevel!
)
cl /nologo /utf-8 /std:c++17 /EHsc /W4 /DUNICODE /D_UNICODE /I"%SRC%\app" /I"%SRC%\libs\windows\include\x64\SDL2" "%SRC%\tests\overlay\pip_window.cpp" "%SRC%\app\streaming\pipwindow.cpp" /Fe:pip_window.exe /link /LIBPATH:"%SRC%\libs\windows\lib\x64" SDL2.lib user32.lib gdi32.lib dwmapi.lib
if not "!errorlevel!"=="0" exit /b !errorlevel!
copy /y "%SRC%\libs\windows\lib\x64\SDL2.dll" . >nul
if not "!errorlevel!"=="0" exit /b !errorlevel!
if exist "%SRC%\libs\windows\lib\x64\SDL3.dll" copy /y "%SRC%\libs\windows\lib\x64\SDL3.dll" . >nul
.\pip_window.exe
if not "!errorlevel!"=="0" exit /b !errorlevel!
cl /nologo /utf-8 /std:c++17 /EHsc /W4 /DUNICODE /D_UNICODE /I"%SRC%\app" /I"%SRC%\libs\windows\include\x64\SDL2" "%SRC%\tests\overlay\pip_live.cpp" "%SRC%\app\streaming\pipwindow.cpp" /Fe:pip_live.exe /link /LIBPATH:"%SRC%\libs\windows\lib\x64" SDL2.lib user32.lib gdi32.lib dwmapi.lib
if not "!errorlevel!"=="0" exit /b !errorlevel!
rem pip_live requires an isolated, already paired loopback fixture. Never run on installed Beam.
popd
exit /b 0
