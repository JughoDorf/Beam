; Shared Beam Connect payload; profiles remain in each component's config directory.
!ifndef BEAM_EASYTIER_INSTALL_INCLUDED
!define BEAM_EASYTIER_INSTALL_INCLUDED
Var BeamConnectDirectory

!ifmacrondef ConfigureBeamEasyTierFirewall
!macro ConfigureBeamEasyTierFirewall Directory Component
  nsExec::ExecToLog 'netsh advfirewall firewall delete rule name="Beam EasyTier ${Component}"'
  Pop $0
  nsExec::ExecToLog 'netsh advfirewall firewall add rule name="Beam EasyTier ${Component}" dir=in action=allow protocol=UDP program="${Directory}\easytier-core.exe" enable=yes profile=any'
  Pop $0
  ${If} $0 != 0
    MessageBox MB_ICONEXCLAMATION "Не удалось создать правило брандмауэра Beam Connect. Разрешите UDP для easytier-core.exe вручную." /SD IDOK
  ${EndIf}
!macroend
!endif

; The manifest identifies the complete payload, including the helper and licenses.
; An identical second component must not rewrite a running shared executable.
Function BeamConnectPayloadMatches
  Exch $R0
  Exch
  Exch $R1
  Push $0
  Push $1
  Push $2
  Push $3
  Push $4
  StrCpy $4 0
  ${IfNot} ${FileExists} "$R0\beam-easytier-host.exe"
  ${OrIfNot} ${FileExists} "$R0\easytier-core.exe"
  ${OrIfNot} ${FileExists} "$R0\easytier-cli.exe"
  ${OrIfNot} ${FileExists} "$R0\wintun.dll"
  ${OrIfNot} ${FileExists} "$R0\WinDivert64.sys"
    Goto connect_compare_done
  ${EndIf}
  ClearErrors
  FileOpen $0 "$R0\manifest.json" r
  ${If} ${Errors}
    Goto connect_compare_done
  ${EndIf}
  ClearErrors
  FileOpen $1 "$R1\manifest.json" r
  ${If} ${Errors}
    FileClose $0
    Goto connect_compare_done
  ${EndIf}
  ${Do}
    ClearErrors
    FileReadByte $0 $2
    ${If} ${Errors}
      ClearErrors
      FileReadByte $1 $3
      ${If} ${Errors}
        StrCpy $4 1
      ${EndIf}
      ${Break}
    ${EndIf}
    ClearErrors
    FileReadByte $1 $3
    ${If} ${Errors}
    ${OrIf} $2 != $3
      ${Break}
    ${EndIf}
  ${Loop}
  FileClose $0
  FileClose $1
  connect_compare_done:
  StrCpy $R0 $4
  Pop $4
  Pop $3
  Pop $2
  Pop $1
  Pop $0
  Pop $R1
  Exch $R0
FunctionEnd

; Remove only known old runtime files after the complete new copy was installed.
; Unknown files (including any manually stored profile) are deliberately retained.
!macro RemoveLegacyBeamConnect Directory
  Delete "${Directory}\easytier\beam-easytier-host.exe"
  Delete "${Directory}\easytier\easytier-core.exe"
  Delete "${Directory}\easytier\easytier-cli.exe"
  Delete "${Directory}\easytier\wintun.dll"
  Delete "${Directory}\easytier\WinDivert64.sys"
  Delete "${Directory}\easytier\manifest.json"
  Delete "${Directory}\easytier\README.md"
  Delete "${Directory}\easytier\EASYTIER-TESTING.md"
  Delete "${Directory}\easytier\licenses\Beam-GPL-3.0.txt"
  Delete "${Directory}\easytier\licenses\EasyTier-LGPL-3.0.txt"
  Delete "${Directory}\easytier\licenses\Wintun-binary-license.txt"
  Delete "${Directory}\easytier\licenses\WinDivert-license.txt"
  RMDir "${Directory}\easytier\licenses"
  RMDir "${Directory}\easytier"
!macroend

!macro CopyBeamConnectPayload Payload Directory Component
  ${GetParent} "${Directory}" $BeamConnectDirectory
  StrCpy $BeamConnectDirectory "$BeamConnectDirectory\Connect"
  Push "${Payload}"
  Push "$BeamConnectDirectory"
  Call BeamConnectPayloadMatches
  Pop $R7
  ${If} ${FileExists} "${Payload}\manifest.json"
  ${AndIf} ${FileExists} "${Payload}\beam-easytier-host.exe"
  ${AndIf} ${FileExists} "${Payload}\easytier-core.exe"
  ${AndIf} ${FileExists} "${Payload}\easytier-cli.exe"
  ${AndIf} ${FileExists} "${Payload}\wintun.dll"
  ${AndIf} ${FileExists} "${Payload}\WinDivert64.sys"
  ${If} $R7 != 1
    ; Build a complete sibling first. Never mix a partial update into a working runtime.
    RMDir /r "$BeamConnectDirectory.pending"
    CreateDirectory "$BeamConnectDirectory.pending"
    ClearErrors
    CopyFiles /SILENT "${Payload}\*.*" "$BeamConnectDirectory.pending"
    ${IfNot} ${Errors}
      StrCpy $R6 1
      ${If} ${FileExists} "$BeamConnectDirectory\manifest.json"
        RMDir /r "$BeamConnectDirectory.previous"
        ClearErrors
        Rename "$BeamConnectDirectory" "$BeamConnectDirectory.previous"
        ${If} ${Errors}
          StrCpy $R6 0
        ${EndIf}
      ${EndIf}
      ${If} $R6 == 1
        ClearErrors
        Rename "$BeamConnectDirectory.pending" "$BeamConnectDirectory"
        ${If} ${Errors}
          Rename "$BeamConnectDirectory.previous" "$BeamConnectDirectory"
        ${Else}
          StrCpy $R7 1
        ${EndIf}
      ${EndIf}
    ${EndIf}
    ${If} $R7 != 1
      MessageBox MB_ICONEXCLAMATION "Не удалось обновить Beam Connect. Закройте Beam и повторите установку. Прежние файлы и настройки сохранены." /SD IDOK
    ${EndIf}
  ${EndIf}
  ${If} $R7 == 1
    RMDir /r "$BeamConnectDirectory.previous"
    !insertmacro RemoveLegacyBeamConnect "${Directory}"
    !insertmacro ConfigureBeamEasyTierFirewall "$BeamConnectDirectory" "${Component}"
  ${EndIf}
  ${Else}
    DetailPrint "Beam Connect: неполный модуль, прежние файлы сохранены."
  ${EndIf}
!macroend

!macro InstallBeamEasyTier Payload Directory Component
  ${If} ${Directory} != ""
    ; Extract once into the private installer staging area; the installed copy is shared.
    InitPluginsDir
    SetOutPath "$PLUGINSDIR\beam-connect-payload"
    File /r "${Payload}\*"
    !insertmacro CopyBeamConnectPayload "$PLUGINSDIR\beam-connect-payload" "${Directory}" "${Component}"
  ${EndIf}
!macroend

!macro InstallBeamEasyTierPayload Payload Directory Component
  !ifdef BEAM_EXTERNAL_EASYTIER
    ${GetParameters} $R8
    ClearErrors
    ${GetOptions} $R8 "/EASYTIERFROM=" $R9
    ${If} ${Errors}
    ${OrIfNot} ${FileExists} "$R9\beam-easytier-host.exe"
      DetailPrint "Beam Connect: модуль не передан, прежние файлы сохранены."
    ${ElseIf} ${Directory} != ""
      !insertmacro CopyBeamConnectPayload "$R9" "${Directory}" "${Component}"
    ${EndIf}
  !else
    !insertmacro InstallBeamEasyTier "${Payload}" "${Directory}" "${Component}"
  !endif
!macroend

; Attribute the shared disk space to one installed product, never both.
!macro UpdateBeamConnectSize
  ${If} ${FileExists} "$INSTDIR\Server\beam-server.exe"
    ${GetSize} "$INSTDIR\Server" "/S=0K" $0 $1 $2
    ${GetSize} "$INSTDIR\Connect" "/S=0K" $3 $1 $2
    IntOp $0 $0 + $3
    WriteRegDWORD HKLM "Software\Microsoft\Windows\CurrentVersion\Uninstall\BeamServer" "EstimatedSize" $0
    ${If} ${FileExists} "$INSTDIR\Client\Beam.exe"
      ${GetSize} "$INSTDIR\Client" "/S=0K" $0 $1 $2
      WriteRegDWORD HKLM "Software\Microsoft\Windows\CurrentVersion\Uninstall\BeamClient" "EstimatedSize" $0
    ${EndIf}
  ${ElseIf} ${FileExists} "$INSTDIR\Client\Beam.exe"
    ${GetSize} "$INSTDIR\Client" "/S=0K" $0 $1 $2
    ${GetSize} "$INSTDIR\Connect" "/S=0K" $3 $1 $2
    IntOp $0 $0 + $3
    WriteRegDWORD HKLM "Software\Microsoft\Windows\CurrentVersion\Uninstall\BeamClient" "EstimatedSize" $0
  ${EndIf}
!macroend

!macro RemoveUnusedBeamConnect
  ${IfNot} ${FileExists} "$INSTDIR\Server\beam-server.exe"
  ${AndIfNot} ${FileExists} "$INSTDIR\Client\Beam.exe"
    ; No profiles are stored in the shared program directory.
    RMDir /r "$INSTDIR\Connect"
    RMDir /r "$INSTDIR\Connect.pending"
    RMDir /r "$INSTDIR\Connect.previous"
  ${EndIf}
!macroend
!endif
