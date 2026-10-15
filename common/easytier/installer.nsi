; Optional Windows x64 runtime. Installs files only; joining a network remains explicit.
Unicode true
SetFont "Segoe UI" 9
ManifestDPIAware true
RequestExecutionLevel admin
SetCompressor /SOLID lzma
SetCompressorDictSize 32
!include "MUI2.nsh"
!include "LogicLib.nsh"
!include "x64.nsh"
!include "FileFunc.nsh"
!ifndef STAGE
  !error "STAGE is required"
!endif
!ifndef OUTFILE
  !error "OUTFILE is required"
!endif
Name "Beam Connect 0.1.5"
OutFile "${OUTFILE}"
BrandingText "Project Beam"
!define MUI_ICON "${STAGE}\beam.ico"
!define MUI_WELCOMEPAGE_TITLE "Модуль интернет-соединения Beam"
!define MUI_WELCOMEPAGE_TEXT "Модуль Beam Connect для Beam Server и Beam Client: подключение по Beam ID и сеть через интернет без настройки роутера.$\r$\n$\r$\nОн будет добавлен к установленным компонентам Beam. После установки включите сеть в панели сервера или подключитесь по ID в клиенте.$\r$\n$\r$\nБудут добавлены правила брандмауэра Windows для UDP-соединений EasyTier. Роутер не перенастраивается."
!define MUI_WELCOMEFINISHPAGE_BITMAP "..\..\server\scripts\beam\installer\art\wizard.bmp"
!define MUI_HEADERIMAGE
!define MUI_HEADERIMAGE_RIGHT
!define MUI_HEADERIMAGE_BITMAP "..\..\server\scripts\beam\installer\art\header.bmp"
!insertmacro MUI_PAGE_WELCOME
!insertmacro MUI_PAGE_INSTFILES
!define MUI_FINISHPAGE_TEXT "На сервере откройте «Интернет» в веб-панели — там появится ID компьютера. В клиенте введите ID вместо адреса сервера.$\r$\n$\r$\nМодуль пока не подключён к сети. При переносе на другой компьютер установите модуль и там."
!insertmacro MUI_PAGE_FINISH
!insertmacro MUI_LANGUAGE "Russian"
VIProductVersion "0.1.5.0"
VIAddVersionKey /LANG=${LANG_RUSSIAN} "CompanyName" "Project Beam"
VIAddVersionKey /LANG=${LANG_RUSSIAN} "ProductName" "Beam Connect"
VIAddVersionKey /LANG=${LANG_RUSSIAN} "FileDescription" "Модуль интернет-соединения Beam"
VIAddVersionKey /LANG=${LANG_RUSSIAN} "FileVersion" "0.1.5"
VIAddVersionKey /LANG=${LANG_RUSSIAN} "LegalCopyright" "Лицензии и авторские уведомления — в папке licenses"
Var ServerDirectory
Var ClientDirectory
Function .onInit
  ${IfNot} ${RunningX64}
    MessageBox MB_ICONSTOP "Нужна 64-битная Windows." /SD IDOK
    Abort
  ${EndIf}
  SetRegView 64
  ReadRegStr $ServerDirectory HKLM "Software\Microsoft\Windows\CurrentVersion\Uninstall\BeamServer" "InstallLocation"
  ReadRegStr $ClientDirectory HKLM "Software\Microsoft\Windows\CurrentVersion\Uninstall\BeamClient" "InstallLocation"
  ${IfNot} ${FileExists} "$ServerDirectory\beam-server.exe"
    StrCpy $ServerDirectory ""
  ${EndIf}
  ${IfNot} ${FileExists} "$ClientDirectory\Beam.exe"
    StrCpy $ClientDirectory ""
  ${EndIf}
  ${If} $ServerDirectory == ""
  ${AndIf} $ClientDirectory == ""
    MessageBox MB_ICONSTOP "Сначала установите Beam Server или Beam Client. Для переносной версии используйте ZIP-пакет модуля." /SD IDOK
    Abort
  ${EndIf}
FunctionEnd
!include "install-module.nsh"
Section "Модуль Beam Connect"
  !insertmacro InstallBeamEasyTier "${STAGE}\easytier" $ServerDirectory Server
  !insertmacro InstallBeamEasyTier "${STAGE}\easytier" $ClientDirectory Client
  ${If} $ServerDirectory != ""
    ${GetParent} "$ServerDirectory" $INSTDIR
    !insertmacro UpdateBeamConnectSize
  ${EndIf}
  ${If} $ClientDirectory != ""
    ${GetParent} "$ClientDirectory" $INSTDIR
    !insertmacro UpdateBeamConnectSize
  ${EndIf}
SectionEnd
