; Beam installer: the admin password page, and passing the password to the server.
;
; A fresh server install asks for the password of "admin" (control, also the web panel
; login); "user" keeps 1111. The page has "Show password", "Make up" (6 to 10 letters and
; digits, the same alphabet as the web panel) and "Copy". The password goes to the
; server in a file (beam-server.exe --beam-setup), never on a command line; the server
; wipes and deletes the file.
;
; Needs: LogicLib, nsDialogs, MUI2, the section SecServer, and BEAM_SERVER_EXE (the
; server's path at install time) defined before this file.

!ifndef BEAM_SERVER_EXE
  !define BEAM_SERVER_EXE "$INSTDIR\Server\beam-server.exe"
!endif
!define BEAM_PASSWORD_MIN 4
; Letters and digits without the look-alikes (0/O, 1/l/I); the 8 digits come last
!define BEAM_PASSWORD_ALPHABET "ABCDEFGHJKLMNPQRSTUVWXYZabcdefghijkmnopqrstuvwxyz23456789"

Var AdminPassword
Var AdminPasswordField
Var AdminPasswordShow
Var AdminPasswordCopyButton

Function AdminPasswordPage
  ; Only a fresh server install asks: an update keeps its accounts
  ${IfNot} ${SectionIsSelected} ${SecServer}
    Abort
  ${EndIf}
  ${If} ${FileExists} "$INSTDIR\Server\config\beam_users.json"
    Abort
  ${EndIf}

  !insertmacro MUI_HEADER_TEXT "Пароль администратора" "Вход в Beam с полным доступом и в панель сервера"
  nsDialogs::Create 1018
  Pop $0
  ${If} $0 == error
    Abort
  ${EndIf}

  ${NSD_CreateLabel} 0 0 100% 24u "Задайте пароль пользователя admin: с ним входят в Beam с полным доступом и в панель сервера. Подойдёт любой, не короче ${BEAM_PASSWORD_MIN} символов."
  Pop $0

  ${NSD_CreateLabel} 0 32u 28% 10u "Пароль:"
  Pop $0
  ${NSD_CreatePassword} 28% 30u 44% 13u $AdminPassword
  Pop $AdminPasswordField
  ${NSD_CreateButton} 74% 29u 26% 15u "Придумать"
  Pop $0
  ${NSD_OnClick} $0 AdminPasswordGenerate

  ${NSD_CreateButton} 74% 49u 26% 15u "Копировать"
  Pop $AdminPasswordCopyButton
  ${NSD_OnClick} $AdminPasswordCopyButton AdminPasswordCopy

  ${NSD_CreateCheckBox} 28% 66u 72% 10u "Показать пароль"
  Pop $AdminPasswordShow
  ${NSD_OnClick} $AdminPasswordShow AdminPasswordToggle

  ${NSD_CreateLabel} 0 86u 100% 30u "Пользователь user (только просмотр) получит пароль 1111. Пароли меняются в панели сервера → «Пользователи»; там же можно задать новый пароль."
  Pop $0

  ${NSD_SetFocus} $AdminPasswordField
  nsDialogs::Show
FunctionEnd

Function AdminPasswordLeave
  ${NSD_GetText} $AdminPasswordField $0
  StrLen $2 $0
  ${If} $0 == ""
    MessageBox MB_ICONEXCLAMATION "Задайте пароль администратора."
    Abort
  ${EndIf}
  ${If} $2 < ${BEAM_PASSWORD_MIN}
    MessageBox MB_ICONEXCLAMATION "Пароль должен быть не короче ${BEAM_PASSWORD_MIN} символов."
    Abort
  ${EndIf}
  StrCpy $AdminPassword $0
FunctionEnd

; "Show password": the password field
Function AdminPasswordToggle
  Pop $0
  ${NSD_GetState} $AdminPasswordShow $1
  ${If} $1 == ${BST_CHECKED}
    StrCpy $2 0
  ${Else}
    StrCpy $2 9679 ; ●
  ${EndIf}
  SendMessage $AdminPasswordField ${EM_SETPASSWORDCHAR} $2 0
  System::Call "user32::InvalidateRect(p $AdminPasswordField, p 0, i 1)"
FunctionEnd

; Out: $0 - 6 to 10 characters of BEAM_PASSWORD_ALPHABET, one of them a digit,
; from the system's cryptographic random source (RtlGenRandom)
Function AdminPasswordMake
  System::Alloc 32
  Pop $1
  System::Call "advapi32::SystemFunction036(p r1, i 32)"
  ; Word 0: the length, word 1: where the digit goes, words 2..: the characters
  System::Call "*$1(&i2 .r3, &i2 .r4)"
  IntOp $3 $3 & 0xFFFF
  IntOp $3 $3 % 5
  IntOp $3 $3 + 6
  IntOp $4 $4 & 0xFFFF
  IntOp $4 $4 % $3
  StrCpy $0 ""
  StrCpy $5 0
  ${Do}
    IntOp $6 $5 * 2
    IntOp $6 $6 + 4
    IntOp $6 $1 + $6
    System::Call "*$6(&i2 .r7)"
    IntOp $7 $7 & 0xFFFF
    ${If} $5 == $4
      IntOp $7 $7 % 8
      IntOp $7 $7 + 49
    ${Else}
      IntOp $7 $7 % 57
    ${EndIf}
    StrCpy $8 "${BEAM_PASSWORD_ALPHABET}" 1 $7
    StrCpy $0 "$0$8"
    IntOp $5 $5 + 1
  ${LoopUntil} $5 >= $3
  System::Free $1
FunctionEnd

; "Make up": fills the field and shows the password, so it can be read or copied
Function AdminPasswordGenerate
  Pop $0
  Call AdminPasswordMake
  ${NSD_SetText} $AdminPasswordField $0
  ${NSD_Check} $AdminPasswordShow
  Push $AdminPasswordShow
  Call AdminPasswordToggle
FunctionEnd

; "Copy": the password to the clipboard as Unicode text
Function AdminPasswordCopy
  Pop $0
  ${NSD_GetText} $AdminPasswordField $0
  ${If} $0 == ""
    Return
  ${EndIf}
  StrLen $1 $0
  IntOp $1 $1 + 1
  IntOp $1 $1 * 2
  System::Call "kernel32::GlobalAlloc(i 2, i r1) p .r2" ; GMEM_MOVEABLE
  System::Call "kernel32::GlobalLock(p r2) p .r3"
  System::Call "kernel32::lstrcpyW(p r3, w r0)"
  System::Call "kernel32::GlobalUnlock(p r2)"
  StrCpy $5 0
  System::Call "user32::OpenClipboard(p $HWNDPARENT) i .r4"
  ${If} $4 != 0
    System::Call "user32::EmptyClipboard()"
    System::Call "user32::SetClipboardData(i 13, p r2) p .r5" ; CF_UNICODETEXT
    System::Call "user32::CloseClipboard()"
  ${EndIf}
  ${If} $5 == 0
    System::Call "kernel32::GlobalFree(p r2)"
    MessageBox MB_ICONEXCLAMATION "Не удалось скопировать пароль. Включите «Показать пароль», выделите его и нажмите Ctrl+C."
    Return
  ${EndIf}
  ${NSD_SetText} $AdminPasswordCopyButton "Скопировано"
  ${NSD_CreateTimer} AdminPasswordCopyDone 2000
FunctionEnd

Function AdminPasswordCopyDone
  ${NSD_KillTimer} AdminPasswordCopyDone
  ${NSD_SetText} $AdminPasswordCopyButton "Копировать"
FunctionEnd

!ifndef BEAM_PASSWORD_PAGE_ONLY
; The combined installer (BeamSetup) asks on its own page and hands the password over in a
; UTF-16LE file. In: $R1 - the file path, optionally quoted. The file is deleted at once.
Function AdminPasswordFromFile
  StrCpy $R2 $R1 1
  ${If} $R2 == '"'
    StrCpy $R1 $R1 "" 1
    StrCpy $R1 $R1 -1
  ${EndIf}
  ClearErrors
  FileOpen $R3 $R1 r
  ${IfNot} ${Errors}
    FileReadWord $R3 $R4
    ${If} $R4 != 65279 ; no byte order mark
      FileSeek $R3 0 SET
    ${EndIf}
    FileReadUTF16LE $R3 $R5 1024
    FileClose $R3
    ; A single line: drop a trailing line break if one was written
    StrCpy $R2 $R5 1 -1
    ${If} $R2 == "$\n"
      StrCpy $R5 $R5 -1
    ${EndIf}
    StrCpy $R2 $R5 1 -1
    ${If} $R2 == "$\r"
      StrCpy $R5 $R5 -1
    ${EndIf}
    StrLen $R2 $R5
    ${If} $R2 >= ${BEAM_PASSWORD_MIN}
      StrCpy $AdminPassword $R5
    ${EndIf}
    StrCpy $R5 ""
  ${EndIf}
  Delete $R1
FunctionEnd

; After --beam-defaults: admin gets the password from the page. Out: $0 - empty when the
; page was not shown (silent install), 0 when set, else the server's exit code.
Function AdminPasswordApply
  ${If} $AdminPassword == ""
    StrCpy $0 ""
    Return
  ${EndIf}
  InitPluginsDir
  DetailPrint "Пароль администратора..."
  StrCpy $1 "$PLUGINSDIR\beam-admin.txt"
  FileOpen $2 $1 w
  FileWriteWord $2 0xFEFF
  FileWriteUTF16LE $2 "admin$\r$\n"
  FileWriteUTF16LE $2 $AdminPassword
  FileClose $2
  StrCpy $AdminPassword ""
  nsExec::ExecToLog '"${BEAM_SERVER_EXE}" --beam-setup "$1"'
  Pop $0
  ; The server deletes it; in case it could not even start
  Delete $1
FunctionEnd
!endif
