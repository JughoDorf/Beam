; Test build of the server installer's BeamSetup switches (setup_options.nsh) and the admin
; password hand-over (admin_password.nsh). User rights only; installs and changes nothing:
; .onInit applies the switches, writes the resulting selection to RESULT and quits.
Unicode true
RequestExecutionLevel user
SilentInstall silent
!ifndef OUTFILE
  !define OUTFILE "setup-options-test.exe"
!endif
OutFile "${OUTFILE}"
Name "Beam setup options test"

!include "MUI2.nsh"
!include "LogicLib.nsh"
!include "nsDialogs.nsh"
!include "FileFunc.nsh"
!include "Sections.nsh"

Section "Server" SecServer
SectionEnd
Section "Autostart" SecAutostart
SectionEnd
Section "Gamepad" SecGamepad
SectionEnd
Section "Virtual" SecVirtual
SectionEnd
Section /o "EasyTier" SecEasyTier
SectionEnd

!insertmacro MUI_LANGUAGE "English"
!include "${__FILEDIR__}\..\..\scripts\beam\installer\admin_password.nsh"
!include "${__FILEDIR__}\..\..\scripts\beam\installer\setup_options.nsh"

!macro WriteSelection Section Name
  ${If} ${SectionIsSelected} ${${Section}}
    FileWrite $9 "${Name}=1$\r$\n"
  ${Else}
    FileWrite $9 "${Name}=0$\r$\n"
  ${EndIf}
!macroend

Function .onInit
  Call ApplySetupOptions
  ${GetParameters} $R0
  ${GetOptions} $R0 "/RESULT=" $R1
  FileOpen $9 $R1 w
  !insertmacro WriteSelection SecAutostart autostart
  !insertmacro WriteSelection SecGamepad gamepad
  !insertmacro WriteSelection SecVirtual virtual
  !insertmacro WriteSelection SecEasyTier easytier
  ; Only the length leaves the test process, never the password itself.
  StrLen $R2 $AdminPassword
  FileWrite $9 "password_length=$R2$\r$\n"
  ${If} $AdminPassword == "Пароль 42 ✓"
    FileWrite $9 "password_matches=1$\r$\n"
  ${Else}
    FileWrite $9 "password_matches=0$\r$\n"
  ${EndIf}
  FileClose $9
  SetErrorLevel 0
  Quit
FunctionEnd
