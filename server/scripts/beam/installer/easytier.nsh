!include "${__FILEDIR__}\..\..\..\..\common\easytier\install-module.nsh"

; Keep the payload separate from STAGE\server: declining this component must
; not copy VPN files or add its firewall rule as part of the base server.
Section /o "Интернет через EasyTier" SecEasyTier
  ${If} ${SectionIsSelected} ${SecServer}
    !insertmacro InstallBeamEasyTierPayload "${STAGE}\easytier" "$INSTDIR\Server" Server
  ${EndIf}
SectionEnd

!macro RestoreBeamEasyTierSelection ServerDirectory
  ${If} ${FileExists} "${ServerDirectory}\easytier\beam-easytier-host.exe"
    !insertmacro SelectSection ${SecEasyTier}
  ${EndIf}
!macroend

!macro RequireBeamServerForEasyTier
  ${IfNot} ${SectionIsSelected} ${SecServer}
    !insertmacro UnselectSection ${SecEasyTier}
  ${EndIf}
!macroend
