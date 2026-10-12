; Shared by the server component and the standalone runtime installer.
!ifndef BEAM_EASYTIER_INSTALL_INCLUDED
!define BEAM_EASYTIER_INSTALL_INCLUDED

!ifmacrondef ConfigureBeamEasyTierFirewall
!macro ConfigureBeamEasyTierFirewall Directory Component
  nsExec::ExecToLog 'netsh advfirewall firewall delete rule name="Beam EasyTier ${Component}"'
  Pop $0
  nsExec::ExecToLog 'netsh advfirewall firewall add rule name="Beam EasyTier ${Component}" dir=in action=allow protocol=UDP program="${Directory}\easytier\easytier-core.exe" enable=yes profile=any'
  Pop $0
  ${If} $0 != 0
    MessageBox MB_ICONEXCLAMATION "Не удалось создать правило брандмауэра для EasyTier ${Component}. Разрешите UDP для easytier-core.exe вручную." /SD IDOK
  ${EndIf}
!macroend
!endif

!macro InstallBeamEasyTier Payload Directory Component
  ${If} ${Directory} != ""
    SetOutPath "${Directory}\easytier"
    ; Profiles live in Beam's config directory and are never bundled or replaced.
    File /r "${Payload}\*"
    !insertmacro ConfigureBeamEasyTierFirewall "${Directory}" "${Component}"
  ${EndIf}
!macroend

; The server and client installers inside BeamSetup are built with BEAM_EXTERNAL_EASYTIER:
; they carry no module. BeamSetup unpacks its single copy and passes /EASYTIERFROM=<folder>;
; the installer copies it at the usual moment (the server service is stopped then).
; Standalone installers keep their own payload. Needs LogicLib and FileFunc.
!macro InstallBeamEasyTierPayload Payload Directory Component
  !ifdef BEAM_EXTERNAL_EASYTIER
    ${GetParameters} $R8
    ClearErrors
    ${GetOptions} $R8 "/EASYTIERFROM=" $R9
    ${If} ${Errors}
    ${OrIfNot} ${FileExists} "$R9\beam-easytier-host.exe"
      DetailPrint "EasyTier: модуль не передан установщику, прежний модуль не менялся."
    ${ElseIf} ${Directory} != ""
      CreateDirectory "${Directory}\easytier"
      ClearErrors
      CopyFiles /SILENT "$R9\*.*" "${Directory}\easytier"
      ${If} ${Errors}
        MessageBox MB_ICONEXCLAMATION "Не удалось обновить модуль EasyTier в ${Directory}\easytier. Закройте Beam и повторите установку." /SD IDOK
      ${EndIf}
      !insertmacro ConfigureBeamEasyTierFirewall "${Directory}" "${Component}"
    ${EndIf}
  !else
    !insertmacro InstallBeamEasyTier "${Payload}" "${Directory}" "${Component}"
  !endif
!macroend
!endif
