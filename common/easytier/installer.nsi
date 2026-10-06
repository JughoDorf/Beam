; Optional Windows x64 runtime. Installs files only; joining a network remains explicit.
Unicode true
ManifestDPIAware true
RequestExecutionLevel admin
SetCompressor /SOLID lzma
SetCompressorDictSize 32
!include "MUI2.nsh"
!include "LogicLib.nsh"
!include "x64.nsh"
!ifndef STAGE
  !error "STAGE is required"
!endif
!ifndef OUTFILE
  !error "OUTFILE is required"
!endif
Name "Beam EasyTier 0.1.0"
OutFile "${OUTFILE}"
BrandingText "Beam · EasyTier 2.6.4"
!define MUI_ICON "${STAGE}\beam.ico"
!define MUI_WELCOMEPAGE_TITLE "Модуль интернет-соединения Beam"
!define MUI_WELCOMEPAGE_TEXT "Экспериментальный модуль EasyTier для Beam Server 2.0.13 и Beam Client 2.0.9.$\r$\n$\r$\nОн будет добавлен к установленным компонентам Beam. После установки включите сеть в настройках Beam.$\r$\n$\r$\nБудут добавлены правила брандмауэра Windows для UDP-соединений EasyTier. Роутер не перенастраивается."
!insertmacro MUI_PAGE_WELCOME
!insertmacro MUI_PAGE_INSTFILES
!define MUI_FINISHPAGE_TEXT "Откройте «Интернет → EasyTier» в веб-панели сервера или «Интернет через EasyTier» в настройках клиента.$\r$\n$\r$\nМодуль пока не подключён к сети. При переносе на другой компьютер установите модуль и там."
!insertmacro MUI_PAGE_FINISH
!insertmacro MUI_LANGUAGE "Russian"
VIProductVersion "0.1.0.0"
VIAddVersionKey /LANG=${LANG_RUSSIAN} "ProductName" "Beam EasyTier"
VIAddVersionKey /LANG=${LANG_RUSSIAN} "FileDescription" "Модуль интернет-соединения Beam"
VIAddVersionKey /LANG=${LANG_RUSSIAN} "FileVersion" "0.1.0"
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
    MessageBox MB_ICONSTOP "Сначала установите Beam Server 2.0.13 или Beam Client 2.0.9. Для переносной версии используйте ZIP-пакет модуля." /SD IDOK
    Abort
  ${EndIf}
FunctionEnd
!macro InstallModule Directory Component
  ${If} ${Directory} != ""
    SetOutPath "${Directory}\easytier"
    File /r "${STAGE}\easytier\*"
    nsExec::ExecToLog 'netsh advfirewall firewall delete rule name="Beam EasyTier ${Component}"'
    Pop $0
    nsExec::ExecToLog 'netsh advfirewall firewall add rule name="Beam EasyTier ${Component}" dir=in action=allow protocol=UDP program="${Directory}\easytier\easytier-core.exe" enable=yes profile=any'
    Pop $0
    ${If} $0 != 0
      MessageBox MB_ICONEXCLAMATION "Не удалось создать правило брандмауэра для EasyTier ${Component}. Разрешите UDP для easytier-core.exe вручную." /SD IDOK
    ${EndIf}
  ${EndIf}
!macroend
Section "Модуль EasyTier"
  !insertmacro InstallModule $ServerDirectory Server
  !insertmacro InstallModule $ClientDirectory Client
SectionEnd
