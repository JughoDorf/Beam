!ifndef BEAM_CLOSE_CLIENT_INCLUDED
!define BEAM_CLOSE_CLIENT_INCLUDED

; Close only the client at the selected installation path, before replacing DLLs.
; No force termination; a refused/failed update must not be reported as successful.
Function EnsureBeamClientClosed
  InitPluginsDir
  SetOutPath "$PLUGINSDIR"
  File /oname=beam-close-client.ps1 "${__FILEDIR__}\close-client.ps1"
  Push $R0
  Push $R1
  Push $R2
  StrCpy $R2 "$SYSDIR\WindowsPowerShell\v1.0\powershell.exe"
  ${If} ${FileExists} "$WINDIR\SysNative\WindowsPowerShell\v1.0\powershell.exe"
    StrCpy $R2 "$WINDIR\SysNative\WindowsPowerShell\v1.0\powershell.exe"
  ${EndIf}
  beam_client_close_retry:
  nsExec::ExecToStack /TIMEOUT=20000 '"$R2" -NoProfile -NonInteractive -ExecutionPolicy Bypass -WindowStyle Hidden -File "$PLUGINSDIR\beam-close-client.ps1" -ClientExe "$INSTDIR\Client\Beam.exe"'
  Pop $R0
  Pop $R1
  DetailPrint "$R1"
  ${If} $R0 != 0
    MessageBox MB_ICONEXCLAMATION|MB_RETRYCANCEL "Клиент Beam продолжает работать или недоступен для обновления.$\r$\nЗакройте все его сеансы через «Выход» и нажмите «Повторить»." /SD IDCANCEL IDRETRY beam_client_close_retry
    SetErrorLevel 2
    Quit
  ${EndIf}
  Pop $R2
  Pop $R1
  Pop $R0
FunctionEnd
!endif
