; Beam installer: server (Beam Server, a Windows service) and client (Beam).
;
; Built by scripts/beam/package.sh, which stages the files:
;   STAGE\server  - beam-server.exe, tools\beam-service.exe, assets, zlib1.dll
;   STAGE\client  - Beam.exe with Qt and the MSVC runtime
;   STAGE\sudovda - the virtual screen driver (scripts\beam\installer\sudovda)
;   STAGE\vigembus - the gamepad driver setup (scripts\beam\installer\vigembus)
;   STAGE\beam.ico
;
; It never touches Sunshine: its own service (BeamServer), firewall rules
; ("Beam Server", "Beam Client") and folder (Program Files\Beam). The old
; self-made Beam 0.x lives in the same folder and registry key; the installer
; offers to remove it first, with its own uninstaller.

Unicode true
CRCCheck force
SetFont "Segoe UI" 9
ManifestDPIAware true
SetCompressor /SOLID lzma
SetCompressorDictSize 32
RequestExecutionLevel admin

!ifndef VERSION
  !define VERSION "2.5.0"
!endif
!ifndef STAGE
  !error "STAGE must point at the staging folder"
!endif
!ifndef OUTFILE
  !define OUTFILE "BeamServerSetup-${VERSION}.exe"
!endif

!define UNINSTALL_KEY "Software\Microsoft\Windows\CurrentVersion\Uninstall\BeamServer"
!define SETTINGS_KEY "Software\Beam\Setup"
!define SERVICE "BeamServer"
!define WEB_UI "https://localhost:49001"

Name "Beam Server ${VERSION}"
OutFile "${OUTFILE}"
InstallDir "$PROGRAMFILES64\Beam"
BrandingText "Project Beam"

!include "MUI2.nsh"
!include "LogicLib.nsh"
!include "x64.nsh"
!include "nsDialogs.nsh"
!include "FileFunc.nsh"
!include "Sections.nsh"

!define MUI_ICON "${STAGE}\beam.ico"
!define MUI_UNICON "${STAGE}\beam.ico"
!define MUI_ABORTWARNING
!define MUI_COMPONENTSPAGE_SMALLDESC

; Declared before the pages: the finish page reads FinishText
Var FinishText
Var NewAccounts
Var AdminPasswordSet

!define MUI_WELCOMEPAGE_TITLE "Установка сервера Beam ${VERSION}"
!define MUI_WELCOMEPAGE_TEXT "Beam — удалённый доступ к рабочему столу по локальной сети, VPN и интернету.$\r$\n$\r$\nСервер Beam ставится на компьютер, к которому подключаются. Для прямого интернет-доступа настройте роутер в разделе «Интернет» веб-панели Beam. Клиент устанавливается отдельно программой BeamClientSetup.$\r$\n$\r$\nНажмите «Далее», чтобы продолжить."
!define MUI_WELCOMEFINISHPAGE_BITMAP "art\wizard.bmp"
!define MUI_HEADERIMAGE
!define MUI_HEADERIMAGE_RIGHT
!define MUI_HEADERIMAGE_BITMAP "art\header.bmp"
!insertmacro MUI_PAGE_WELCOME
!define MUI_COMPONENTSPAGE_TEXT_TOP "Выберите компоненты Beam. EasyTier нужен для соединения через интернет без настройки портов на роутере; сеть включается в веб-панели после установки."
!insertmacro MUI_PAGE_COMPONENTS
!insertmacro MUI_PAGE_DIRECTORY
; The admin password (admin_password.nsh): only for a fresh server install
Page custom AdminPasswordPage AdminPasswordLeave
!insertmacro MUI_PAGE_INSTFILES

!define MUI_FINISHPAGE_TEXT "$FinishText"
!define MUI_FINISHPAGE_SHOWREADME
!define MUI_FINISHPAGE_SHOWREADME_TEXT "Открыть панель сервера (пользователи и настройки)"
!define MUI_FINISHPAGE_SHOWREADME_FUNCTION OpenPanel
!define MUI_PAGE_CUSTOMFUNCTION_SHOW FinishPageShow
!insertmacro MUI_PAGE_FINISH

!insertmacro MUI_UNPAGE_CONFIRM
!insertmacro MUI_UNPAGE_INSTFILES

!insertmacro MUI_LANGUAGE "Russian"

VIProductVersion "${VERSION}.0"
VIAddVersionKey /LANG=${LANG_RUSSIAN} "ProductName" "Beam"
VIAddVersionKey /LANG=${LANG_RUSSIAN} "FileDescription" "Установка Beam"
VIAddVersionKey /LANG=${LANG_RUSSIAN} "FileVersion" "${VERSION}"
VIAddVersionKey /LANG=${LANG_RUSSIAN} "ProductVersion" "${VERSION}"
VIAddVersionKey /LANG=${LANG_RUSSIAN} "CompanyName" "Project Beam"
VIAddVersionKey /LANG=${LANG_RUSSIAN} "LegalCopyright" "GPL-3.0. Основано на Sunshine и Moonlight"


; ------------------------------------------------------------------ sections

Section "Сервер Beam" SecServer
  SetOutPath "$INSTDIR\Server"

  DetailPrint "Остановка работающего сервера Beam..."
  Call StopService

  ; These vendor images are absent from the new package and have no web/tray
  ; reader on Windows. Remove their old copies on upgrade; keep used icons.
  Delete "$INSTDIR\Server\assets\web\images\logo-beam.svg"
  Delete "$INSTDIR\Server\assets\web\images\beam.png"
  File /r "${STAGE}\server\*"

  DetailPrint "Разрешение сервера в брандмауэре Windows..."
  nsExec::ExecToLog 'netsh advfirewall firewall delete rule name="Beam Server"'
  Pop $0
  nsExec::ExecToLog 'netsh advfirewall firewall add rule name="Beam Server" dir=in action=allow program="$INSTDIR\Server\beam-server.exe" enable=yes profile=any'
  Pop $0

  ; A fresh install gets the default accounts, admin with the password from its page;
  ; an update keeps its users
  ${IfNot} ${FileExists} "$INSTDIR\Server\config\beam_users.json"
    DetailPrint "Создание пользователей admin и user..."
    nsExec::ExecToLog '"$INSTDIR\Server\beam-server.exe" --beam-defaults'
    Pop $0
    ${If} $0 == 0
      StrCpy $NewAccounts 1
      ; $0: empty - no password page (silent install), 0 - set, else the error code
      Call AdminPasswordApply
      ${If} $0 == 0
        StrCpy $AdminPasswordSet 1
      ${ElseIf} $0 != ""
        MessageBox MB_ICONEXCLAMATION "Не удалось задать пароль admin (код $0): остался пароль admin. Смените его в панели сервера → «Пользователи»." /SD IDOK
      ${EndIf}
    ${Else}
      MessageBox MB_ICONEXCLAMATION "Не удалось создать пользователей по умолчанию. Создайте их в панели сервера: меню «Пуск» → Beam → Панель сервера Beam." /SD IDOK
    ${EndIf}
  ${EndIf}

  ; Registered now, started after the drivers below (it looks for them at start)
  Call InstallService

  CreateDirectory "$SMPROGRAMS\Beam"
  CreateShortCut "$SMPROGRAMS\Beam\Панель сервера Beam.lnk" "$INSTDIR\Server\beam-server.exe" "--shortcut" "$INSTDIR\beam-server-${VERSION}.ico" 0
  WriteRegDWORD HKLM "${SETTINGS_KEY}" "Server" 1
SectionEnd

Section "Запускать сервер вместе с Windows" SecAutostart
  ; Handled in InstallService: the service start type
SectionEnd

; ViGEmBus: virtual Xbox 360 / DualShock 4 gamepads (see vigembus\README.md)
Section "Драйвер геймпадов" SecGamepad
  ${DisableX64FSRedirection}
  ${If} ${FileExists} "$SYSDIR\drivers\ViGEmBus.sys"
    ${EnableX64FSRedirection}
    DetailPrint "Драйвер геймпадов ViGEmBus уже установлен."
    Return
  ${EndIf}
  ${EnableX64FSRedirection}

  DetailPrint "Установка драйвера геймпадов ViGEmBus..."
  InitPluginsDir
  File "/oname=$PLUGINSDIR\ViGEmBus_Setup.exe" "${STAGE}\vigembus\ViGEmBus_Setup_1.21.442.exe"
  ExecWait '"$PLUGINSDIR\ViGEmBus_Setup.exe" /exenoui /qn /norestart' $0
  Delete "$PLUGINSDIR\ViGEmBus_Setup.exe"
  ${If} $0 == 0
    DetailPrint "Драйвер геймпадов установлен."
  ${ElseIf} $0 == 3010
    DetailPrint "Драйвер геймпадов установлен и заработает после перезагрузки."
    SetRebootFlag true
  ${Else}
    MessageBox MB_ICONEXCLAMATION "Не удалось установить драйвер геймпадов ViGEmBus (код $0). Остальное работает, но геймпады клиента на этом компьютере работать не будут." /SD IDOK
  ${EndIf}
SectionEnd

; SudoVDA: the driver behind the client's "virtual screen" card (see sudovda\README.md)
Section "Виртуальный экран" SecVirtual
  SetOutPath "$INSTDIR\Server\drivers\sudovda"
  File /r "${STAGE}\sudovda\*"

  ; pnputil, certutil and device setup need the 64-bit system tools
  ${DisableX64FSRedirection}

  ; Already there (an earlier Beam, or another program that uses the same driver)
  nsExec::Exec '"$SYSDIR\cmd.exe" /c pnputil /enum-devices /class Display | find /i "SudoMaker Virtual Display"'
  Pop $0
  ${If} $0 == 0
    DetailPrint "Драйвер виртуального экрана уже установлен."
    ${EnableX64FSRedirection}
    Return
  ${EndIf}

  DetailPrint "Установка драйвера виртуального экрана..."
  nsExec::ExecToLog '"$SYSDIR\certutil.exe" -addstore -f Root "$INSTDIR\Server\drivers\sudovda\sudovda.cer"'
  Pop $0
  nsExec::ExecToLog '"$SYSDIR\certutil.exe" -addstore -f TrustedPublisher "$INSTDIR\Server\drivers\sudovda\sudovda.cer"'
  Pop $0
  WriteRegDWORD HKLM "${SETTINGS_KEY}" "VirtualDisplayCert" 1

  nsExec::ExecToLog '"$INSTDIR\Server\drivers\sudovda\nefconc.exe" --create-device-node --class-name Display --class-guid 4D36E968-E325-11CE-BFC1-08002BE10318 --hardware-id root\sudomaker\sudovda'
  Pop $0
  nsExec::ExecToLog '"$INSTDIR\Server\drivers\sudovda\nefconc.exe" --install-driver --inf-path "$INSTDIR\Server\drivers\sudovda\SudoVDA.inf"'
  Pop $0
  ${EnableX64FSRedirection}

  ${If} $0 == 0
    WriteRegDWORD HKLM "${SETTINGS_KEY}" "VirtualDisplay" 1
    DetailPrint "Драйвер виртуального экрана установлен."
  ${Else}
    MessageBox MB_ICONEXCLAMATION "Не удалось установить драйвер виртуального экрана (код $0). Остальное работает, но виртуальный экран будет недоступен." /SD IDOK
  ${EndIf}
SectionEnd

!include "easytier.nsh"

; Start after all selected components, including the optional VPN runtime.
Section "-StartServer"
  ${If} ${SectionIsSelected} ${SecServer}
    DetailPrint "Запуск сервера Beam..."
    nsExec::ExecToLog 'sc.exe start ${SERVICE}'
    Pop $0
  ${EndIf}
SectionEnd

Section "-Registration"
  SetOutPath "$INSTDIR"
  Delete "$INSTDIR\beam-server-*.ico"
  File "/oname=$INSTDIR\beam-server-${VERSION}.ico" "${STAGE}\beam.ico"
  System::Call 'shell32::SHChangeNotify(i 0x08000000, i 0, p 0, p 0)'
  WriteUninstaller "$INSTDIR\uninstall-server.exe"
  CreateShortCut "$SMPROGRAMS\Beam\Удалить сервер Beam.lnk" "$INSTDIR\uninstall-server.exe"

  WriteRegStr HKLM "${UNINSTALL_KEY}" "DisplayName" "Beam Server"
  WriteRegStr HKLM "${UNINSTALL_KEY}" "DisplayVersion" "${VERSION}"
  WriteRegStr HKLM "${UNINSTALL_KEY}" "Publisher" "Project Beam"
  WriteRegStr HKLM "${UNINSTALL_KEY}" "DisplayIcon" '"$INSTDIR\beam-server-${VERSION}.ico",0'
  WriteRegStr HKLM "${UNINSTALL_KEY}" "InstallLocation" "$INSTDIR\Server"
  WriteRegStr HKLM "${UNINSTALL_KEY}" "UninstallString" '"$INSTDIR\uninstall-server.exe"'
  WriteRegStr HKLM "${UNINSTALL_KEY}" "QuietUninstallString" '"$INSTDIR\uninstall-server.exe" /S'
  WriteRegDWORD HKLM "${UNINSTALL_KEY}" "NoModify" 1
  WriteRegDWORD HKLM "${UNINSTALL_KEY}" "NoRepair" 1
  ; Marks the Sunshine/Moonlight based Beam, as opposed to the old Beam 0.x
  WriteRegDWORD HKLM "${UNINSTALL_KEY}" "BeamGeneration" 2

  ; Count only this component. The shared Beam folder may contain the client.
  ${GetSize} "$INSTDIR\Server" "/S=0K" $0 $1 $2
  ${GetSize} "$INSTDIR" "/M=beam-server-${VERSION}.ico /S=0K /G=0" $3 $1 $2
  IntOp $0 $0 + $3
  ${GetSize} "$INSTDIR" "/M=uninstall-server.exe /S=0K /G=0" $3 $1 $2
  IntOp $0 $0 + $3
  IntFmt $0 "0x%08X" $0
  WriteRegDWORD HKLM "${UNINSTALL_KEY}" "EstimatedSize" "$0"
  !insertmacro UpdateBeamConnectSize

  ${If} ${SectionIsSelected} ${SecServer}
    Call WaitForServer
  ${EndIf}
  ${If} $AdminPasswordSet == 1
    StrCpy $FinishText "Beam установлен.$\r$\n$\r$\nВход на этот компьютер (и в панель сервера):$\r$\n  admin / пароль, заданный при установке — полный доступ$\r$\n  user / 1111 — только просмотр$\r$\n$\r$\nПароль user смените в панели сервера → «Пользователи»: его знает любой, кто знает Beam."
  ${ElseIf} $NewAccounts == 1
    StrCpy $FinishText "Beam установлен.$\r$\n$\r$\nВход на этот компьютер (и в панель сервера):$\r$\n  admin / admin — полный доступ$\r$\n  user / 1111 — только просмотр$\r$\n$\r$\nСмените пароли в панели сервера → «Пользователи»: их знает любой, кто знает Beam."
  ${Else}
    StrCpy $FinishText "Beam установлен."
  ${EndIf}
SectionEnd

!include "admin_password.nsh"

!insertmacro MUI_FUNCTION_DESCRIPTION_BEGIN
  !insertmacro MUI_DESCRIPTION_TEXT ${SecServer} "Позволяет подключаться к этому компьютеру. Работает как служба Windows и появляется в трее."
  !insertmacro MUI_DESCRIPTION_TEXT ${SecAutostart} "Сервер запускается при включении компьютера, ещё до входа в Windows."
  !insertmacro MUI_DESCRIPTION_TEXT ${SecGamepad} "Драйвер ViGEmBus: геймпады клиента работают на этом компьютере как Xbox 360 / DualShock 4."
  !insertmacro MUI_DESCRIPTION_TEXT ${SecVirtual} "Драйвер SudoVDA: экран нужного разрешения и частоты создаётся на время сеанса, например для игр или без монитора. Добавляет сертификат драйвера в доверенные."
  !insertmacro MUI_DESCRIPTION_TEXT ${SecEasyTier} "Необязательный модуль интернет-соединения (около 34 МБ). Добавляет файлы и правило UDP брандмауэра. Сеть включается в разделе «Интернет → EasyTier»; подключение зависит от доступности узлов и обхода NAT."
!insertmacro MUI_FUNCTION_DESCRIPTION_END

; ------------------------------------------------------------------ install helpers

Function .onInit
  ${IfNot} ${RunningX64}
    MessageBox MB_ICONSTOP "Beam работает только на 64-битной Windows." /SD IDOK
    Abort
  ${EndIf}
  SetRegView 64
  SetShellVarContext all

  StrCpy $FinishText "Beam установлен."

  ; The old self-made Beam 0.x uses the same folder and registry key.
  ClearErrors
  ReadRegStr $0 HKLM "${UNINSTALL_KEY}" "DisplayVersion"
  ReadRegDWORD $1 HKLM "${UNINSTALL_KEY}" "BeamGeneration"
  ${If} $0 != ""
  ${AndIf} $1 == ""
    MessageBox MB_YESNO|MB_ICONQUESTION "На компьютере установлен прежний Beam $0.$\r$\n$\r$\nНовый Beam заменяет его, поэтому прежнюю версию нужно удалить. Её настройки и пароли к новому Beam не подходят.$\r$\n$\r$\nУдалить прежний Beam сейчас?" /SD IDYES IDYES remove_old
    Abort
    remove_old:
    Call RemoveOldBeam
  ${EndIf}

  ; Reuse the registered server directory, including a custom installation path.
  ReadRegStr $3 HKLM "${UNINSTALL_KEY}" "InstallLocation"
  ${If} $INSTDIR == "$PROGRAMFILES64\Beam"
  ${AndIf} $3 != ""
  ${AndIf} ${FileExists} "$3\beam-server.exe"
    ${GetParent} "$3" $INSTDIR
  ${EndIf}
  ; Respect an explicit /D override; recognize portable/restored modules as well.
  !insertmacro RestoreBeamEasyTierSelection "$INSTDIR\Server"

  Call ApplySetupOptions
FunctionEnd

!include "setup_options.nsh"

Function .onSelChange
  ${IfNot} ${SectionIsSelected} ${SecServer}
    !insertmacro UnselectSection ${SecAutostart}
    !insertmacro UnselectSection ${SecGamepad}
    !insertmacro UnselectSection ${SecVirtual}
  ${EndIf}
  !insertmacro RequireBeamServerForEasyTier
FunctionEnd

Function RemoveOldBeam
  ReadRegStr $0 HKLM "${UNINSTALL_KEY}" "QuietUninstallString"
  ${If} $0 == ""
    ReadRegStr $0 HKLM "${UNINSTALL_KEY}" "UninstallString"
    StrCpy $0 "$0 /S"
  ${EndIf}
  ExecWait '$0' $1

  ; The old uninstaller may carry on from a temporary copy: wait until its registration is gone
  StrCpy $2 0
  ${Do}
    ClearErrors
    ReadRegStr $3 HKLM "${UNINSTALL_KEY}" "DisplayVersion"
    ${If} ${Errors}
      ${Break}
    ${EndIf}
    ${If} $2 >= 120
      MessageBox MB_ICONSTOP "Не удалось удалить прежний Beam. Удалите его через «Параметры → Приложения» и запустите установку снова." /SD IDOK
      Abort
    ${EndIf}
    Sleep 500
    IntOp $2 $2 + 1
  ${Loop}
FunctionEnd

; Stop the Beam service and any server process so its files can be replaced
Function StopService
  nsExec::Exec 'sc.exe query ${SERVICE}'
  Pop $0
  ${If} $0 == 0
    nsExec::Exec 'sc.exe stop ${SERVICE}'
    Pop $0
    StrCpy $1 0
    ${Do}
      nsExec::Exec '"$SYSDIR\cmd.exe" /c sc.exe query ${SERVICE} | find "STOPPED"'
      Pop $0
      ${If} $0 == 0
        ${Break}
      ${EndIf}
      ${If} $1 >= 60
        ${Break}
      ${EndIf}
      Sleep 500
      IntOp $1 $1 + 1
    ${Loop}
  ${EndIf}
FunctionEnd

; Called only after SCM successfully creates or updates the server service.
Function EnableServiceSAS
  !define BEAM_SAS_POLICY "SOFTWARE\Microsoft\Windows\CurrentVersion\Policies\System"
  ClearErrors
  ReadRegDWORD $0 HKLM "${BEAM_SAS_POLICY}" "SoftwareSASGeneration"
  ${If} ${Errors}
    StrCpy $0 0
  ${EndIf}
  IntOp $1 $0 | 1
  ${If} $1 != $0
    ClearErrors
    WriteRegDWORD HKLM "${BEAM_SAS_POLICY}" "SoftwareSASGeneration" $1
    ${If} ${Errors}
      MessageBox MB_ICONSTOP "Не удалось разрешить службе Beam отправку Ctrl+Alt+Del в политике Windows." /SD IDOK
      SetErrorLevel 1
      Quit
    ${EndIf}
  ${EndIf}
  !undef BEAM_SAS_POLICY
FunctionEnd

Function InstallService
  ${If} ${SectionIsSelected} ${SecAutostart}
    StrCpy $1 "auto"
  ${Else}
    StrCpy $1 "demand"
  ${EndIf}

  DetailPrint "Регистрация службы Beam Server..."
  nsExec::Exec 'sc.exe query ${SERVICE}'
  Pop $0
  ${If} $0 == 0
    nsExec::ExecToLog 'sc.exe config ${SERVICE} binPath= "\"$INSTDIR\Server\tools\beam-service.exe\"" start= $1 DisplayName= "Beam Server"'
  ${Else}
    nsExec::ExecToLog 'sc.exe create ${SERVICE} binPath= "\"$INSTDIR\Server\tools\beam-service.exe\"" start= $1 DisplayName= "Beam Server"'
  ${EndIf}
  Pop $0
  ${If} $0 != 0
    MessageBox MB_ICONEXCLAMATION "Не удалось зарегистрировать службу Beam Server (код $0)." /SD IDOK
    Return
  ${EndIf}

  Call EnableServiceSAS
  nsExec::ExecToLog 'sc.exe description ${SERVICE} "Сервер удалённого доступа Beam"'
  Pop $0
  nsExec::ExecToLog 'sc.exe failure ${SERVICE} reset= 86400 actions= restart/5000/restart/10000/restart/30000'
  Pop $0
FunctionEnd

; The server needs a few seconds to probe the encoders before its panel answers
Function WaitForServer
  DetailPrint "Ожидание запуска сервера..."
  StrCpy $1 0
  ${Do}
    nsExec::Exec '"$SYSDIR\cmd.exe" /c netstat -an -p tcp | find ":49001 " | find "LISTENING"'
    Pop $0
    ${If} $0 == 0
      DetailPrint "Сервер Beam запущен."
      ${Break}
    ${EndIf}
    ${If} $1 >= 60
      DetailPrint "Сервер ещё запускается; панель станет доступна через несколько секунд."
      ${Break}
    ${EndIf}
    Sleep 1000
    IntOp $1 $1 + 1
  ${Loop}
FunctionEnd

Function FinishPageShow
  ${IfNot} ${SectionIsSelected} ${SecServer}
    SendMessage $mui.FinishPage.ShowReadme ${BM_SETCHECK} 0 0
    ShowWindow $mui.FinishPage.ShowReadme ${SW_HIDE}
  ${EndIf}
FunctionEnd

; Start programs as the signed-in user, not with the installer's admin rights

Function OpenPanel
  Exec '"$WINDIR\explorer.exe" "${WEB_UI}"'
FunctionEnd

; ------------------------------------------------------------------ uninstall

Function un.onInit
  SetRegView 64
  SetShellVarContext all
FunctionEnd

; SudoVDA is shared with other software; retain the driver when uninstalling Beam.
Function un.RemoveVirtualDisplay
  DetailPrint "Общий драйвер виртуального экрана сохранён."
FunctionEnd

Section "Uninstall"
  ${If} ${FileExists} "$INSTDIR\Server\beam-server.exe"
    DetailPrint "Остановка и удаление службы Beam Server..."
    nsExec::Exec 'sc.exe stop ${SERVICE}'
    Pop $0
    StrCpy $1 0
    ${Do}
      nsExec::Exec '"$SYSDIR\cmd.exe" /c sc.exe query ${SERVICE} | find "RUNNING"'
      Pop $0
      ${If} $0 != 0
      ${OrIf} $1 >= 60
        ${Break}
      ${EndIf}
      Sleep 500
      IntOp $1 $1 + 1
    ${Loop}
    nsExec::Exec 'sc.exe delete ${SERVICE}'
    Pop $0

    ; Undo the NVIDIA profile changes the server made
    nsExec::Exec '"$INSTDIR\Server\beam-server.exe" --restore-nvprefs-undo'
    Pop $0

    nsExec::ExecToLog 'netsh advfirewall firewall delete rule name="Beam Server"'
    Pop $0
    nsExec::ExecToLog 'netsh advfirewall firewall delete rule name="Beam EasyTier Server"'
    Pop $0
    RMDir /r "$INSTDIR\Server\easytier"

    Call un.RemoveVirtualDisplay

    MessageBox MB_YESNO|MB_ICONQUESTION "Удалить и настройки сервера: пользователей, вошедшие устройства, сертификат?$\r$\n$\r$\nЕсли их оставить, после повторной установки всё будет работать без нового входа." /SD IDNO IDYES delete_config
      ; Keep Server\config, remove everything else
      Delete "$INSTDIR\Server\*.exe"
      Delete "$INSTDIR\Server\*.dll"
      RMDir /r "$INSTDIR\Server\assets"
      RMDir /r "$INSTDIR\Server\tools"
      RMDir /r "$INSTDIR\Server\drivers"
      Goto server_done
    delete_config:
      RMDir /r "$INSTDIR\Server"
    server_done:
  ${EndIf}

  Delete "$SMPROGRAMS\Beam\Панель сервера Beam.lnk"
  Delete "$SMPROGRAMS\Beam\Удалить сервер Beam.lnk"
  RMDir "$SMPROGRAMS\Beam"

  Delete "$INSTDIR\beam-server-*.ico"
  System::Call 'shell32::SHChangeNotify(i 0x08000000, i 0, p 0, p 0)'
  Delete "$INSTDIR\uninstall-server.exe"
  !insertmacro RemoveUnusedBeamConnect
  !insertmacro UpdateBeamConnectSize
  RMDir "$INSTDIR"

  DeleteRegKey HKLM "${UNINSTALL_KEY}"
  DeleteRegValue HKLM "${SETTINGS_KEY}" "Server"
  DeleteRegValue HKLM "${SETTINGS_KEY}" "VirtualDisplay"
  DeleteRegValue HKLM "${SETTINGS_KEY}" "VirtualDisplayCert"
SectionEnd
