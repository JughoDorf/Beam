; Beam server installer: switches passed by the combined installer (BeamSetup).
;
; Needs: LogicLib, FileFunc, Sections, the sections SecAutostart, SecGamepad, SecVirtual and
; SecEasyTier, and AdminPasswordFromFile (admin_password.nsh). Tested by
; server/tests/windows/setup_options.py without installing anything.

; Switches from the combined installer (BeamSetup). Without them nothing changes.
;   /NOAUTOSTART /NOGAMEPAD /NOVIRTUAL  leave that component out
;   /EASYTIER /NOEASYTIER               add or leave out the EasyTier module
;   /ADMINPASSWORDFILE=<path>           admin password for a fresh install, in a UTF-16LE
;                                       file that is read once and deleted (never the command line)
Function ApplySetupOptions
  ${GetParameters} $R0
  ClearErrors
  ${GetOptions} $R0 "/NOAUTOSTART" $R1
  ${IfNot} ${Errors}
    !insertmacro UnselectSection ${SecAutostart}
  ${EndIf}
  ClearErrors
  ${GetOptions} $R0 "/NOGAMEPAD" $R1
  ${IfNot} ${Errors}
    !insertmacro UnselectSection ${SecGamepad}
  ${EndIf}
  ClearErrors
  ${GetOptions} $R0 "/NOVIRTUAL" $R1
  ${IfNot} ${Errors}
    !insertmacro UnselectSection ${SecVirtual}
  ${EndIf}
  ClearErrors
  ${GetOptions} $R0 "/EASYTIER" $R1
  ${IfNot} ${Errors}
    !insertmacro SelectSection ${SecEasyTier}
  ${EndIf}
  ClearErrors
  ${GetOptions} $R0 "/NOEASYTIER" $R1
  ${IfNot} ${Errors}
    !insertmacro UnselectSection ${SecEasyTier}
  ${EndIf}
  ClearErrors
  ${GetOptions} $R0 "/ADMINPASSWORDFILE=" $R1
  ${IfNot} ${Errors}
  ${AndIf} $R1 != ""
    Call AdminPasswordFromFile
  ${EndIf}
FunctionEnd
