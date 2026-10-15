; Beam combined installer: one wizard for the server, the client and the EasyTier module.
;
; It carries BeamServerSetup and BeamClientSetup built from the same stage as the separate ones,
; only without their copy of the EasyTier module (BEAM_EXTERNAL_EASYTIER), and runs them silently
; with the chosen options. The module is stored here once and handed to them as /EASYTIERFROM.
; Installs, updates, settings and the two uninstall entries ("Beam Server", "Beam Client")
; therefore stay exactly as with the separate installers.
;
; Built by scripts/beam/package.sh after the two separate installers:
;   makensis -DVERSION=<bundle> -DSERVER_VERSION=... -DCLIENT_VERSION=... -DSERVER_SETUP=<exe>
;            -DCLIENT_SETUP=<exe> -DEASYTIER_STAGE=<verified module folder> -DICON=<ico>
;            [-DOUTFILE=<exe>] beam-setup.nsi
; -DPREVIEW builds a look-only copy for screenshots: no admin rights, nothing is installed.

Unicode true
SetFont "Segoe UI" 9
ManifestDPIAware true
; Not solid: the two setups are already LZMA archives and are stored as they are;
; the EasyTier module is compressed once here.
SetCompressor lzma
SetCompressorDictSize 32
!ifdef PREVIEW
  RequestExecutionLevel user
!else
  RequestExecutionLevel admin
!endif

!ifndef VERSION
  !error "VERSION is required"
!endif
!ifndef SERVER_VERSION
  !error "SERVER_VERSION is required"
!endif
!ifndef CLIENT_VERSION
  !error "CLIENT_VERSION is required"
!endif
!ifndef SERVER_SETUP
  !error "SERVER_SETUP must point at BeamServerSetup-<version>.exe"
!endif
!ifndef CLIENT_SETUP
  !error "CLIENT_SETUP must point at BeamClientSetup-<version>.exe"
!endif
!ifndef ICON
  !error "ICON must point at beam.ico"
!endif
!ifndef PREVIEW
  !ifndef EASYTIER_STAGE
    !error "EASYTIER_STAGE must point at the verified EasyTier module folder"
  !endif
!endif
!ifndef OUTFILE
  !define OUTFILE "BeamSetup-${VERSION}.exe"
!endif

!define SERVER_KEY "Software\Microsoft\Windows\CurrentVersion\Uninstall\BeamServer"
!define CLIENT_KEY "Software\Microsoft\Windows\CurrentVersion\Uninstall\BeamClient"
!define WEB_UI "https://localhost:49001"

Name "Beam ${VERSION}"
Caption "Установка Beam ${VERSION}"
OutFile "${OUTFILE}"
InstallDir "$PROGRAMFILES64\Beam"
BrandingText "Preject Beam"
ShowInstDetails show

!include "MUI2.nsh"
!include "LogicLib.nsh"
!include "x64.nsh"
!include "nsDialogs.nsh"
!include "FileFunc.nsh"
!include "Sections.nsh"

!define MUI_ICON "${ICON}"
!define MUI_ABORTWARNING
!define MUI_ABORTWARNING_TEXT "Прервать установку Beam?"
; makensis works in this script's folder, so the artwork paths are relative to it.
!define MUI_WELCOMEFINISHPAGE_BITMAP "art\wizard.bmp"
!define MUI_HEADERIMAGE
!define MUI_HEADERIMAGE_RIGHT
!define MUI_HEADERIMAGE_BITMAP "art\header.bmp"
!define MUI_COMPONENTSPAGE_SMALLDESC

Var FinishText
Var ServerDone
Var ClientDone
Var Problems
Var FreshServer

!define MUI_WELCOMEPAGE_TITLE "Установка Beam ${VERSION}"
!define MUI_WELCOMEPAGE_TEXT "Beam — удалённый доступ для работы и игр.$\r$\n$\r$\nУстановите сервер, клиент или оба компонента. Интернет-модуль Beam Connect можно выбрать отдельно.$\r$\n$\r$\nЕсли Beam уже установлен, мастер обновит его с сохранением учётных записей и настроек."
!insertmacro MUI_PAGE_WELCOME
!define MUI_COMPONENTSPAGE_TEXT_TOP "Выберите, что установить. Сервер нужен на компьютере, к которому подключаются; клиент — на том, с которого подключаются. Можно поставить оба."
!define MUI_COMPONENTSPAGE_TEXT_COMPLIST "Компоненты:"
!define MUI_PAGE_CUSTOMFUNCTION_LEAVE ComponentsLeave
!insertmacro MUI_PAGE_COMPONENTS
!define MUI_DIRECTORYPAGE_TEXT_TOP "Сервер и клиент устанавливаются в одну папку (в подпапки Server и Client). Если Beam уже установлен, выбрана его папка."
!insertmacro MUI_PAGE_DIRECTORY
; The admin password page of the server installer (admin_password.nsh), shown for a fresh server install
Page custom AdminPasswordPage AdminPasswordLeave
!define MUI_FINISHPAGE_NOAUTOCLOSE
!define MUI_INSTFILESPAGE_FINISHHEADER_TEXT "Установка завершена"
!define MUI_INSTFILESPAGE_FINISHHEADER_SUBTEXT "Нажмите «Далее», чтобы посмотреть, как подключиться."
!insertmacro MUI_PAGE_INSTFILES

!define MUI_FINISHPAGE_TITLE "Beam готов"
!define MUI_FINISHPAGE_TEXT "$FinishText"
!define MUI_FINISHPAGE_TEXT_LARGE
!define MUI_FINISHPAGE_RUN
!define MUI_FINISHPAGE_RUN_TEXT "Запустить клиент Beam"
!define MUI_FINISHPAGE_RUN_FUNCTION RunClient
!define MUI_FINISHPAGE_SHOWREADME
!define MUI_FINISHPAGE_SHOWREADME_TEXT "Открыть панель сервера (пользователи и настройки)"
!define MUI_FINISHPAGE_SHOWREADME_FUNCTION OpenPanel
!define MUI_PAGE_CUSTOMFUNCTION_SHOW FinishPageShow
!insertmacro MUI_PAGE_FINISH

!insertmacro MUI_LANGUAGE "Russian"

VIProductVersion "${VERSION}.0"
VIAddVersionKey /LANG=${LANG_RUSSIAN} "ProductName" "Beam"
VIAddVersionKey /LANG=${LANG_RUSSIAN} "FileDescription" "Установка Beam: сервер и клиент"
VIAddVersionKey /LANG=${LANG_RUSSIAN} "FileVersion" "${VERSION}"
VIAddVersionKey /LANG=${LANG_RUSSIAN} "ProductVersion" "${VERSION}"
VIAddVersionKey /LANG=${LANG_RUSSIAN} "CompanyName" "Preject Beam"
VIAddVersionKey /LANG=${LANG_RUSSIAN} "LegalCopyright" "GPL-3.0. Основано на Sunshine, Apollo и Moonlight"

InstType "Всё: сервер и клиент"
InstType "Только сервер"
InstType "Только клиент"

; ------------------------------------------------------------------ components
; The server items only select options; the separate server installer does the work.

SectionGroup /e "Сервер Beam ${SERVER_VERSION}" GrpServer
  Section "Сервер" SecServer
    SectionIn 1 2
    AddSize 45000
    !ifndef PREVIEW
      Call InstallServer
    !endif
  SectionEnd
  Section "Запускать вместе с Windows" SecAutostart
    SectionIn 1 2
  SectionEnd
  Section "Драйвер геймпадов" SecGamepad
    SectionIn 1 2
  SectionEnd
  Section "Виртуальный экран" SecVirtual
    SectionIn 1 2
    AddSize 1000
  SectionEnd
  Section /o "Beam Connect" SecEasyTier
    AddSize 35000
  SectionEnd
SectionGroupEnd

SectionGroup /e "Клиент Beam ${CLIENT_VERSION}" GrpClient
  Section "Клиент" SecClient
    SectionIn 1 3
    AddSize 88000
    !ifndef PREVIEW
      Call InstallClient
    !endif
  SectionEnd
  ; Only an option for the client installer, which carries the module itself.
  Section "Подключение по ID через интернет" SecClientId
    SectionIn 1 3
    AddSize 35000
  SectionEnd
SectionGroupEnd

Section "-Summary"
  !ifdef PREVIEW
    ${If} ${SectionIsSelected} ${SecServer}
      StrCpy $ServerDone 1
    ${EndIf}
    ${If} ${SectionIsSelected} ${SecClient}
      StrCpy $ClientDone 1
    ${EndIf}
    DetailPrint "Просмотр оформления: ничего не установлено."
  !endif
  Call BuildFinishText
SectionEnd

!define BEAM_PASSWORD_PAGE_ONLY
!include "admin_password.nsh"

!insertmacro MUI_FUNCTION_DESCRIPTION_BEGIN
  !insertmacro MUI_DESCRIPTION_TEXT ${GrpServer} "Позволяет подключаться к этому компьютеру. Работает как служба Windows и появляется в трее."
  !insertmacro MUI_DESCRIPTION_TEXT ${SecServer} "Служба Beam Server, панель управления и брандмауэр. Нужен на компьютере, к которому подключаются."
  !insertmacro MUI_DESCRIPTION_TEXT ${SecAutostart} "Сервер запускается при включении компьютера, ещё до входа в Windows."
  !insertmacro MUI_DESCRIPTION_TEXT ${SecGamepad} "Драйвер ViGEmBus: геймпады клиента работают на этом компьютере как Xbox 360 / DualShock 4."
  !insertmacro MUI_DESCRIPTION_TEXT ${SecVirtual} "Драйвер SudoVDA: экран нужного разрешения и частоты на время сеанса, например для игр или без монитора."
  !insertmacro MUI_DESCRIPTION_TEXT ${SecEasyTier} "Необязательный модуль интернет-соединения (около 34 МБ): ID этого компьютера для подключения через интернет. Сеть включается в панели сервера → «Интернет»."
  !insertmacro MUI_DESCRIPTION_TEXT ${GrpClient} "Программа Beam для подключения к другим компьютерам."
  !insertmacro MUI_DESCRIPTION_TEXT ${SecClient} "Программа Beam для подключения к другим компьютерам: ярлыки в меню «Пуск» и на рабочем столе."
  !insertmacro MUI_DESCRIPTION_TEXT ${SecClientId} "Модуль Beam Connect для клиента (около 34 МБ): вход на компьютер по Beam ID через интернет, без настройки роутера. Сеть включается только при подключении по ID."
!insertmacro MUI_FUNCTION_DESCRIPTION_END

; ------------------------------------------------------------------ setup

Function .onInit
  ${IfNot} ${RunningX64}
    MessageBox MB_ICONSTOP "Beam работает только на 64-битной Windows." /SD IDOK
    Abort
  ${EndIf}
  SetRegView 64
  SetShellVarContext all

  ; Keep the folder of an installed Beam (server first, then client), including a custom path.
  ReadRegStr $0 HKLM "${SERVER_KEY}" "InstallLocation"
  ${If} $0 != ""
  ${AndIf} ${FileExists} "$0\beam-server.exe"
    ${GetParent} "$0" $INSTDIR
  ${Else}
    ReadRegStr $0 HKLM "${CLIENT_KEY}" "InstallLocation"
    ${If} $0 != ""
    ${AndIf} ${FileExists} "$0\Beam.exe"
      ${GetParent} "$0" $INSTDIR
    ${EndIf}
  ${EndIf}
  ${If} ${FileExists} "$INSTDIR\Server\easytier\beam-easytier-host.exe"
  ${OrIf} ${FileExists} "$INSTDIR\Connect\beam-easytier-host.exe"
    !insertmacro SelectSection ${SecEasyTier}
  ${EndIf}
FunctionEnd

Function .onSelChange
  ${IfNot} ${SectionIsSelected} ${SecServer}
    !insertmacro UnselectSection ${SecAutostart}
    !insertmacro UnselectSection ${SecGamepad}
    !insertmacro UnselectSection ${SecVirtual}
    !insertmacro UnselectSection ${SecEasyTier}
  ${EndIf}
  ${IfNot} ${SectionIsSelected} ${SecClient}
    !insertmacro UnselectSection ${SecClientId}
  ${EndIf}
FunctionEnd

Function ComponentsLeave
  ${IfNot} ${SectionIsSelected} ${SecServer}
  ${AndIfNot} ${SectionIsSelected} ${SecClient}
    MessageBox MB_ICONINFORMATION "Выберите сервер, клиент или оба."
    Abort
  ${EndIf}
FunctionEnd

!ifndef PREVIEW
; The verified EasyTier module, stored once for both components.
Function ExtractEasyTier
  ${IfNot} ${FileExists} "$PLUGINSDIR\easytier\beam-easytier-host.exe"
    SetOutPath "$PLUGINSDIR\easytier"
    File /r "${EASYTIER_STAGE}\*"
    SetOutPath "$PLUGINSDIR"
  ${EndIf}
FunctionEnd

; Runs the separate server installer silently with the chosen options. The admin password
; travels in a file in this installer's private temporary folder, never on a command line.
Function InstallServer
  InitPluginsDir
  ; The old self-made Beam 0.x shares the folder; the server installer removes it when allowed.
  ClearErrors
  ReadRegStr $0 HKLM "${SERVER_KEY}" "DisplayVersion"
  ReadRegDWORD $1 HKLM "${SERVER_KEY}" "BeamGeneration"
  ${If} $0 != ""
  ${AndIf} $1 == ""
    MessageBox MB_YESNO|MB_ICONQUESTION "На компьютере установлен прежний Beam $0.$\r$\n$\r$\nНовый сервер заменяет его, поэтому прежнюю версию нужно удалить. Её настройки и пароли к новому Beam не подходят.$\r$\n$\r$\nУдалить прежний Beam и установить сервер?" /SD IDYES IDYES remove_old
    DetailPrint "Сервер не установлен: прежний Beam оставлен."
    StrCpy $Problems "$Problems$\r$\n•  Сервер не установлен: прежний Beam оставлен на компьютере."
    Return
    remove_old:
  ${EndIf}

  ${IfNot} ${FileExists} "$INSTDIR\Server\config\beam_users.json"
    StrCpy $FreshServer 1
  ${EndIf}
  DetailPrint "Установка сервера Beam ${SERVER_VERSION}. Это может занять до минуты…"
  SetOutPath "$PLUGINSDIR"
  SetCompress off
  File "/oname=$PLUGINSDIR\BeamServerSetup.exe" "${SERVER_SETUP}"
  SetCompress auto
  StrCpy $2 "/S"
  ${IfNot} ${SectionIsSelected} ${SecAutostart}
    StrCpy $2 "$2 /NOAUTOSTART"
  ${EndIf}
  ${IfNot} ${SectionIsSelected} ${SecGamepad}
    StrCpy $2 "$2 /NOGAMEPAD"
  ${EndIf}
  ${IfNot} ${SectionIsSelected} ${SecVirtual}
    StrCpy $2 "$2 /NOVIRTUAL"
  ${EndIf}
  ${If} ${SectionIsSelected} ${SecEasyTier}
    Call ExtractEasyTier
    StrCpy $2 '$2 /EASYTIER /EASYTIERFROM="$PLUGINSDIR\easytier"'
  ${Else}
    StrCpy $2 "$2 /NOEASYTIER"
  ${EndIf}
  StrCpy $3 "$PLUGINSDIR\beam-admin-setup.txt"
  ${If} $AdminPassword != ""
    FileOpen $4 $3 w
    FileWriteWord $4 0xFEFF
    FileWriteUTF16LE $4 $AdminPassword
    FileClose $4
    StrCpy $AdminPassword ""
    StrCpy $2 '$2 /ADMINPASSWORDFILE="$3"'
  ${EndIf}
  ; /D must come last and unquoted.
  ExecWait '"$PLUGINSDIR\BeamServerSetup.exe" $2 /D=$INSTDIR' $0
  Delete $3
  Delete "$PLUGINSDIR\BeamServerSetup.exe"
  ${If} $0 == 0
    StrCpy $ServerDone 1
    DetailPrint "Сервер Beam ${SERVER_VERSION} установлен."
  ${Else}
    DetailPrint "Установка сервера завершилась с кодом $0."
    StrCpy $Problems "$Problems$\r$\n•  Сервер не установился (код $0). Запустите BeamServerSetup отдельно, чтобы увидеть подробности."
  ${EndIf}
FunctionEnd

Function InstallClient
  InitPluginsDir
  DetailPrint "Установка клиента Beam ${CLIENT_VERSION}…"
  SetOutPath "$PLUGINSDIR"
  SetCompress off
  File "/oname=$PLUGINSDIR\BeamClientSetup.exe" "${CLIENT_SETUP}"
  SetCompress auto
  StrCpy $2 "/S"
  ${If} ${SectionIsSelected} ${SecClientId}
    Call ExtractEasyTier
    StrCpy $2 '$2 /EASYTIERFROM="$PLUGINSDIR\easytier"'
  ${Else}
    StrCpy $2 "$2 /NOEASYTIER"
  ${EndIf}
  ; /D must come last and unquoted.
  ExecWait '"$PLUGINSDIR\BeamClientSetup.exe" $2 /D=$INSTDIR' $0
  Delete "$PLUGINSDIR\BeamClientSetup.exe"
  ${If} $0 == 0
    StrCpy $ClientDone 1
    DetailPrint "Клиент Beam ${CLIENT_VERSION} установлен."
  ${Else}
    DetailPrint "Установка клиента завершилась с кодом $0."
    StrCpy $Problems "$Problems$\r$\n•  Клиент не установился (код $0). Запустите BeamClientSetup отдельно, чтобы увидеть подробности."
  ${EndIf}
FunctionEnd
!endif

Function BuildFinishText
  ${If} $ServerDone == 1
  ${AndIf} $ClientDone == 1
    StrCpy $FinishText "Установлены сервер ${SERVER_VERSION} и клиент ${CLIENT_VERSION}."
  ${ElseIf} $ServerDone == 1
    StrCpy $FinishText "Установлен сервер Beam ${SERVER_VERSION}."
  ${ElseIf} $ClientDone == 1
    StrCpy $FinishText "Установлен клиент Beam ${CLIENT_VERSION}."
  ${Else}
    StrCpy $FinishText "Beam не установлен."
  ${EndIf}
  ${If} $ServerDone == 1
  ${AndIf} $FreshServer == 1
    StrCpy $FinishText "$FinishText$\r$\n$\r$\nВход: admin — пароль из установки (полный доступ), user / 1111 — только просмотр; пароли меняются в панели сервера."
  ${EndIf}
  ${If} $Problems != ""
    StrCpy $FinishText "$FinishText$\r$\n$\r$\nНе получилось:$Problems"
  ${Else}
    StrCpy $FinishText "$FinishText$\r$\n$\r$\nСервер и клиент удаляются по отдельности в «Параметры → Приложения»."
  ${EndIf}
FunctionEnd

Function FinishPageShow
  ${If} $ClientDone != 1
    SendMessage $mui.FinishPage.Run ${BM_SETCHECK} 0 0
    ShowWindow $mui.FinishPage.Run ${SW_HIDE}
  ${EndIf}
  ${If} $ServerDone != 1
    SendMessage $mui.FinishPage.ShowReadme ${BM_SETCHECK} 0 0
    ShowWindow $mui.FinishPage.ShowReadme ${SW_HIDE}
  ${EndIf}
FunctionEnd

; Started through Explorer: as the signed-in user, not with the installer's admin rights.
Function RunClient
  !ifndef PREVIEW
    Exec '"$WINDIR\explorer.exe" "$INSTDIR\Client\Beam.exe"'
  !endif
FunctionEnd

Function OpenPanel
  !ifndef PREVIEW
    Exec '"$WINDIR\explorer.exe" "${WEB_UI}"'
  !endif
FunctionEnd
