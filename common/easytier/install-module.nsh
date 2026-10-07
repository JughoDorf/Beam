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
!endif
