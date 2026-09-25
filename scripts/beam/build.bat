@echo off
rem Build beam-client (Moonlight-qt fork) release x64 without symbols/MSI.
rem Same steps as scripts\build-arch.bat: qmake, make, windeployqt, DLLs.
setlocal enableDelayedExpansion
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvarsall.bat" AMD64 >nul
if errorlevel 1 goto fail
if not defined QTDIR set QTDIR=%USERPROFILE%\Qt\6.11.2\msvc2022_64
set PATH=%QTDIR%\bin;%PATH%
set CL=/MP
for %%I in ("%~dp0..\..") do set SRC=%%~fI
set BUILD=%SRC%\build\build-x64-release
set DEPLOY=%SRC%\build\deploy-x64-release
if not exist "%BUILD%" mkdir "%BUILD%"
if not exist "%DEPLOY%" mkdir "%DEPLOY%"

pushd "%BUILD%"
qmake.exe "%SRC%\moonlight-qt.pro"
if errorlevel 1 goto fail
nmake /nologo release
if errorlevel 1 goto fail
popd

copy /y "%SRC%\libs\windows\lib\x64\*.dll" "%DEPLOY%" >nul
if errorlevel 1 goto fail
copy /y "%BUILD%\AntiHooking\release\AntiHooking.dll" "%DEPLOY%" >nul
if errorlevel 1 goto fail
copy /y "%SRC%\app\SDL_GameControllerDB\gamecontrollerdb.txt" "%DEPLOY%" >nul
if errorlevel 1 goto fail

set ARGS=--no-system-d3d-compiler --no-system-dxc-compiler --skip-plugin-types qmltooling,generic --no-ffmpeg
set ARGS=%ARGS% --no-quickcontrols2fusion --no-quickcontrols2imagine --no-quickcontrols2universal
set ARGS=%ARGS% --no-quickcontrols2fusionstyleimpl --no-quickcontrols2imaginestyleimpl --no-quickcontrols2universalstyleimpl --no-quickcontrols2windowsstyleimpl --no-quickcontrols2fluentwinui3styleimpl
windeployqt.exe --dir "%DEPLOY%" --release --qmldir "%SRC%\app\gui" --no-opengl-sw --no-compiler-runtime --no-sql %ARGS% "%BUILD%\app\release\Beam.exe"
if errorlevel 1 goto fail
copy /y "%BUILD%\app\release\Beam.exe" "%DEPLOY%" >nul
if errorlevel 1 goto fail
rem Beam: the client used to be Moonlight.exe
if exist "%DEPLOY%\Moonlight.exe" del "%DEPLOY%\Moonlight.exe"

rem Beam: ship the MSVC runtime next to the program (app-local), so the client
rem runs without the Visual C++ Redistributable installed
copy /y "%VCToolsRedistDir%x64\Microsoft.VC143.CRT\*.dll" "%DEPLOY%" >nul
if errorlevel 1 goto fail

echo CLIENT BUILD OK: %DEPLOY%
exit /b 0

:fail
echo CLIENT BUILD FAILED
exit /b 1
