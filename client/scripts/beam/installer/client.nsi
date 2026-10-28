; Standalone Beam client installer. No server, driver or service operations.
Unicode true
SetFont "Segoe UI" 9
ManifestDPIAware true
SetCompressor /SOLID lzma
SetCompressorDictSize 32
RequestExecutionLevel admin
!ifndef VERSION
  !define VERSION "2.3.2"
!endif
!ifndef STAGE
  !error "STAGE is required"
!endif
!ifndef OUTFILE
  !define OUTFILE "BeamClientSetup-${VERSION}.exe"
!endif
!define UNINSTALL_KEY "Software\Microsoft\Windows\CurrentVersion\Uninstall\BeamClient"
!include "MUI2.nsh"
!include "LogicLib.nsh"
!include "x64.nsh"
!include "FileFunc.nsh"
!include "Sections.nsh"
; The combined package stages the verified EasyTier module next to the client; the
; standalone client package does not, and then this installer has no such component.
!if /FileExists "${STAGE}\easytier\beam-easytier-host.exe"
  !define WITH_EASYTIER
  !define EASYTIER_STAGE "${STAGE}\easytier"
!endif
Name "Beam Client ${VERSION}"
OutFile "${OUTFILE}"
InstallDir "$PROGRAMFILES64\Beam"
BrandingText "Project Beam"
!define MUI_ICON "${STAGE}\beam.ico"
!define MUI_UNICON "${STAGE}\beam.ico"
!define MUI_ABORTWARNING
!define MUI_WELCOMEPAGE_TITLE "Установка клиента Beam ${VERSION}"
!define MUI_WELCOMEPAGE_TEXT "Клиент Beam подключается к удалённому компьютеру по локальной сети или VPN.$\r$\n$\r$\nНа удалённом компьютере установите сервер отдельной программой BeamServerSetup."
!define MUI_WELCOMEFINISHPAGE_BITMAP "..\..\..\..\server\scripts\beam\installer\art\wizard.bmp"
!define MUI_HEADERIMAGE
!define MUI_HEADERIMAGE_RIGHT
!define MUI_HEADERIMAGE_BITMAP "..\..\..\..\server\scripts\beam\installer\art\header.bmp"
!insertmacro MUI_PAGE_WELCOME
!ifdef WITH_EASYTIER
  !define MUI_COMPONENTSPAGE_SMALLDESC
  !define MUI_COMPONENTSPAGE_TEXT_TOP "Подключение по ID позволяет войти на компьютер через интернет без настройки роутера: введите его Beam ID вместо адреса."
  !insertmacro MUI_PAGE_COMPONENTS
!endif
!insertmacro MUI_PAGE_DIRECTORY
!insertmacro MUI_PAGE_INSTFILES
!define MUI_FINISHPAGE_RUN
!define MUI_FINISHPAGE_RUN_TEXT "Запустить клиент Beam"
!define MUI_FINISHPAGE_RUN_FUNCTION RunClient
!insertmacro MUI_PAGE_FINISH
!insertmacro MUI_UNPAGE_CONFIRM
!insertmacro MUI_UNPAGE_INSTFILES
!insertmacro MUI_LANGUAGE "Russian"
VIProductVersion "${VERSION}.0"
VIAddVersionKey /LANG=${LANG_RUSSIAN} "CompanyName" "Project Beam"
VIAddVersionKey /LANG=${LANG_RUSSIAN} "ProductName" "Beam Client"
VIAddVersionKey /LANG=${LANG_RUSSIAN} "FileDescription" "Установка клиента Beam"
VIAddVersionKey /LANG=${LANG_RUSSIAN} "FileVersion" "${VERSION}"
VIAddVersionKey /LANG=${LANG_RUSSIAN} "ProductVersion" "${VERSION}"
VIAddVersionKey /LANG=${LANG_RUSSIAN} "LegalCopyright" "GPL-3.0. Основано на Moonlight"

Function .onInit
  ${IfNot} ${RunningX64}
    MessageBox MB_ICONSTOP "Нужна 64-битная Windows." /SD IDOK
    Abort
  ${EndIf}
  SetRegView 64
  SetShellVarContext all
  !ifdef WITH_EASYTIER
    Call ApplyClientOptions
  !endif
FunctionEnd

Section "Клиент Beam" SecClient
  SectionIn RO
  Call EnsureBeamClientClosed
  ; Only obsolete vendor runtime files in Client are removed on upgrade.
  ; Settings, certificates, caches and the separate Server folder are preserved.
  RMDir /r "$INSTDIR\Client\qml\QtQuick\Controls\Fusion"
  RMDir /r "$INSTDIR\Client\qml\QtQuick\Controls\Imagine"
  RMDir /r "$INSTDIR\Client\qml\QtQuick\Controls\Universal"
  RMDir /r "$INSTDIR\Client\qml\QtQuick\Controls\Windows"
  RMDir /r "$INSTDIR\Client\qml\QtQuick\Controls\FluentWinUI3"
  RMDir /r "$INSTDIR\Client\qml\QtQuick\NativeStyle"
  RMDir /r "$INSTDIR\Client\translations"
  Delete "$INSTDIR\Client\avformat-63.dll"
  ; Keep upgrades as small as a fresh install: the package's PE import check
  ; verifies these obsolete vendor DLLs are unused before pruning them.
  Delete "$INSTDIR\Client\libssl-3-x64.dll"
  Delete "$INSTDIR\Client\vccorlib140.dll"
  Delete "$INSTDIR\Client\concrt140.dll"
  Delete "$INSTDIR\Client\msvcp140_atomic_wait.dll"
  Delete "$INSTDIR\Client\vcruntime140_threads.dll"
  Delete "$INSTDIR\Client\msvcp140_codecvt_ids.dll"
  SetOutPath "$INSTDIR\Client"
  SetOverwrite on
  ClearErrors
  File /r "${STAGE}\client\*"
  ${If} ${Errors}
    DetailPrint "Не удалось обновить файлы клиента. Установка прервана."
    SetErrorLevel 2
    Quit
  ${EndIf}
  SetOutPath "$INSTDIR"
  Delete "$INSTDIR\beam-client-*.ico"
  Delete "$INSTDIR\beam-client.ico"
  File "/oname=beam-client-${VERSION}.ico" "${STAGE}\beam.ico"
  WriteUninstaller "$INSTDIR\uninstall-client.exe"
  CreateDirectory "$SMPROGRAMS\Beam"
  CreateShortCut "$SMPROGRAMS\Beam\Beam.lnk" "$INSTDIR\Client\Beam.exe" "" "$INSTDIR\beam-client-${VERSION}.ico" 0
  CreateShortCut "$SMPROGRAMS\Beam\Удалить клиент Beam.lnk" "$INSTDIR\uninstall-client.exe"
  CreateShortCut "$DESKTOP\Beam.lnk" "$INSTDIR\Client\Beam.exe" "" "$INSTDIR\beam-client-${VERSION}.ico" 0
  System::Call 'shell32::SHChangeNotify(i 0x08000000, i 0, p 0, p 0)'
  nsExec::ExecToLog 'netsh advfirewall firewall delete rule name="Beam Client"'
  Pop $0
  nsExec::ExecToLog 'netsh advfirewall firewall add rule name="Beam Client" dir=in action=allow program="$INSTDIR\Client\Beam.exe" enable=yes profile=any'
  Pop $0
  WriteRegStr HKLM "${UNINSTALL_KEY}" "DisplayName" "Beam Client"
  WriteRegStr HKLM "${UNINSTALL_KEY}" "DisplayVersion" "${VERSION}"
  WriteRegStr HKLM "${UNINSTALL_KEY}" "Publisher" "Project Beam"
  WriteRegStr HKLM "${UNINSTALL_KEY}" "InstallLocation" "$INSTDIR\Client"
  WriteRegStr HKLM "${UNINSTALL_KEY}" "DisplayIcon" '"$INSTDIR\beam-client-${VERSION}.ico",0'
  WriteRegStr HKLM "${UNINSTALL_KEY}" "UninstallString" '"$INSTDIR\uninstall-client.exe"'
  WriteRegStr HKLM "${UNINSTALL_KEY}" "QuietUninstallString" '"$INSTDIR\uninstall-client.exe" /S'
  WriteRegDWORD HKLM "${UNINSTALL_KEY}" "NoModify" 1
  WriteRegDWORD HKLM "${UNINSTALL_KEY}" "NoRepair" 1
  ${GetSize} "$INSTDIR\Client" "/S=0K" $0 $1 $2
  WriteRegDWORD HKLM "${UNINSTALL_KEY}" "EstimatedSize" $0
SectionEnd

!ifdef WITH_EASYTIER
!include "${__FILEDIR__}\..\..\..\..\common\easytier\install-module.nsh"
; The network starts only when the user connects by ID and confirms the Windows prompt.
Section "Подключение по ID через интернет" SecEasyTier
  !insertmacro InstallBeamEasyTierPayload "${EASYTIER_STAGE}" "$INSTDIR\Client" Client
  !insertmacro UpdateBeamConnectSize
SectionEnd

!insertmacro MUI_FUNCTION_DESCRIPTION_BEGIN
  !insertmacro MUI_DESCRIPTION_TEXT ${SecClient} "Программа Beam для подключения к другим компьютерам."
  !insertmacro MUI_DESCRIPTION_TEXT ${SecEasyTier} "Beam Connect (общий модуль, около 35 МБ): вход на компьютер по Beam ID через интернет. Добавляет правило UDP брандмауэра; сеть включается только при подключении по ID."
!insertmacro MUI_FUNCTION_DESCRIPTION_END

; Switch from the combined installer (BeamSetup): /NOEASYTIER leaves the module out.
Function ApplyClientOptions
  ${GetParameters} $R0
  ClearErrors
  ${GetOptions} $R0 "/NOEASYTIER" $R1
  ${IfNot} ${Errors}
    !insertmacro UnselectSection ${SecEasyTier}
  ${EndIf}
FunctionEnd
!endif

!include "${__FILEDIR__}\..\..\..\..\server\scripts\beam\installer\close-client.nsh"

Function RunClient
  Exec '"$WINDIR\explorer.exe" "$INSTDIR\Client\Beam.exe"'
FunctionEnd

!include "${__FILEDIR__}\..\..\..\..\common\easytier\install-module.nsh"

Function un.onInit
  SetRegView 64
  SetShellVarContext all
FunctionEnd

Section "Uninstall"
  nsExec::ExecToLog 'netsh advfirewall firewall delete rule name="Beam Client"'
  Pop $0
  nsExec::ExecToLog 'netsh advfirewall firewall delete rule name="Beam Connect Client"'
  Pop $0
  RMDir /r "$INSTDIR\Client"
  Delete "$SMPROGRAMS\Beam\Beam.lnk"
  Delete "$SMPROGRAMS\Beam\Удалить клиент Beam.lnk"
  RMDir "$SMPROGRAMS\Beam"
  Delete "$DESKTOP\Beam.lnk"
  Delete "$INSTDIR\uninstall-client.exe"
  Delete "$INSTDIR\beam-client.ico"
  Delete "$INSTDIR\beam-client-*.ico"
  System::Call 'shell32::SHChangeNotify(i 0x08000000, i 0, p 0, p 0)'
  !insertmacro RemoveUnusedBeamConnect
  !insertmacro UpdateBeamConnectSize
  RMDir "$INSTDIR"
  DeleteRegKey HKLM "${UNINSTALL_KEY}"
SectionEnd
