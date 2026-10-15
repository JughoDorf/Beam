; Executes the production optional section against a temporary directory.
; No service, registry, network, driver or account changes; no admin request.
Unicode true
RequestExecutionLevel user
SilentInstall silent
InstallDir "${TEST_DIRECTORY}"
OutFile "${OUTFILE}"
!include "LogicLib.nsh"
!include "Sections.nsh"
!include "FileFunc.nsh"
Var TestCase

!macro ConfigureBeamEasyTierFirewall Directory Component
  WriteINIStr "$INSTDIR\report.ini" "firewall" "component" "${Component}"
  WriteINIStr "$INSTDIR\report.ini" "firewall" "program" "${Directory}\easytier-core.exe"
!macroend

Section "Server" SecServer
SectionEnd
!include "${__FILEDIR__}\..\..\scripts\beam\installer\easytier.nsh"

Function .onInit
  ${GetParameters} $0
  ${GetOptions} $0 "/CASE=" $TestCase
  !insertmacro RestoreBeamEasyTierSelection "$INSTDIR\Server"
  ${If} $TestCase == "selected"
  ${OrIf} $TestCase == "without-server"
    !insertmacro SelectSection ${SecEasyTier}
  ${ElseIf} $TestCase == "update-declined"
    !insertmacro UnselectSection ${SecEasyTier}
  ${EndIf}
  ${If} $TestCase == "without-server"
    !insertmacro UnselectSection ${SecServer}
  ${EndIf}
  !insertmacro RequireBeamServerForEasyTier
  CreateDirectory "$INSTDIR"
  ; WritePrivateProfileString preserves the encoding of an existing INI file.
  FileOpen $0 "$INSTDIR\report.ini" w
  FileWriteUTF16LE /BOM $0 ""
  FileClose $0
  ${If} ${SectionIsSelected} ${SecEasyTier}
    WriteINIStr "$INSTDIR\report.ini" "selection" "easytier" "1"
  ${Else}
    WriteINIStr "$INSTDIR\report.ini" "selection" "easytier" "0"
  ${EndIf}
FunctionEnd
