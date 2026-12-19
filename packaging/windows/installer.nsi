; OctoSkim Windows installer (0.28.0). Built on Linux by build-windows.sh with makensis (NSIS 3):
;   makensis -DVERSION=x.y.z -DSRC=<folder with the files> -DOUT=<setup.exe> installer.nsi
; Installs into one fixed folder (Program Files\OctoSkim), so Windows Firewall and antivirus exclusions keep working
; across updates (a new unzipped folder per version asked again every time). Settings stay in %APPDATA%\OctoSkim.

Unicode true
Target amd64-unicode   ; a 64-bit installer (OctoSkim is 64-bit only)
SetCompressor /SOLID lzma
RequestExecutionLevel admin

!include "MUI2.nsh"
!include "x64.nsh"
!include "LogicLib.nsh"

Name "OctoSkim ${VERSION}"
OutFile "${OUT}"
InstallDir "$PROGRAMFILES64\OctoSkim"
InstallDirRegKey HKLM "Software\OctoSkim" "InstallDir"
BrandingText "OctoSkim ${VERSION} - Designed and tested by VE6KDX. Code written by Claude (Anthropic) using Claude Code"
VIProductVersion "${VERSION}.0"
VIAddVersionKey "ProductName" "OctoSkim"
VIAddVersionKey "FileDescription" "OctoSkim installer"
VIAddVersionKey "FileVersion" "${VERSION}"
VIAddVersionKey "LegalCopyright" "VE6KDX, GPL-3.0"

!define MUI_ICON "${SRC}\octoskim.ico"
!define MUI_UNICON "${SRC}\octoskim.ico"
!define MUI_ABORTWARNING
!define MUI_WELCOMEPAGE_TEXT "This installs OctoSkim ${VERSION}, the WSPR, FST4, FT8/FT4 and CW skimmer for FlexRadio.$\r$\n$\r$\nIf OctoSkim is running, it will be closed first. Your settings are kept.$\r$\n$\r$\nOctoSkim used to be called FlexSkim. If FlexSkim is installed, it is removed first and OctoSkim takes over its settings."
!define MUI_FINISHPAGE_RUN "$INSTDIR\OctoSkim.exe"
!define MUI_FINISHPAGE_RUN_TEXT "Start OctoSkim now"
!define MUI_FINISHPAGE_SHOWREADME "$INSTDIR\HELP.html"
!define MUI_FINISHPAGE_SHOWREADME_TEXT "Open the Help guide"
!define MUI_FINISHPAGE_SHOWREADME_NOTCHECKED

!insertmacro MUI_PAGE_WELCOME
!insertmacro MUI_PAGE_LICENSE "${SRC}\LICENSE.txt"
!insertmacro MUI_PAGE_COMPONENTS
!insertmacro MUI_PAGE_DIRECTORY
!insertmacro MUI_PAGE_INSTFILES
!insertmacro MUI_PAGE_FINISH
!insertmacro MUI_UNPAGE_CONFIRM
!insertmacro MUI_UNPAGE_INSTFILES
!insertmacro MUI_LANGUAGE "English"

Function .onInit
  ${IfNot} ${RunningX64}
    MessageBox MB_ICONSTOP "OctoSkim needs 64-bit Windows."
    Abort
  ${EndIf}
  SetRegView 64
  SetShellVarContext all ; shortcuts for every user of this PC
FunctionEnd
Function un.onInit
  SetRegView 64
  SetShellVarContext all
FunctionEnd

Section "OctoSkim (required)" SecMain
  SectionIn RO
  ; OctoSkim was called FlexSkim up to 0.31.0: remove the old program (its uninstaller keeps %APPDATA%\FlexSkim,
  ; which OctoSkim copies into %APPDATA%\OctoSkim on its first start)
  ReadRegStr $0 HKLM "Software\Microsoft\Windows\CurrentVersion\Uninstall\FlexSkim" "UninstallString"
  ReadRegStr $1 HKLM "Software\FlexSkim" "InstallDir"
  ${If} $0 != ""
  ${AndIf} $1 != ""
    DetailPrint "Removing FlexSkim (the old name of OctoSkim)"
    nsExec::Exec 'taskkill /IM FlexSkim.exe'
    Sleep 1500
    nsExec::Exec 'taskkill /F /IM FlexSkim.exe'
    ExecWait '"$1\Uninstall.exe" /S _?=$1'
    Delete "$1\Uninstall.exe"
    RMDir "$1"
  ${EndIf}
  ; close a running copy, or its files can't be replaced
  nsExec::Exec 'taskkill /IM OctoSkim.exe'
  Sleep 1500
  nsExec::Exec 'taskkill /F /IM OctoSkim.exe'
  SetOutPath "$INSTDIR"
  File "${SRC}\OctoSkim.exe"
  File "${SRC}\libfftw3f-3.dll"
  File "${SRC}\onnxruntime.dll"
  File "${SRC}\octoskim.ico"
  File "${SRC}\HELP.html"
  File "${SRC}\README.txt"
  File "${SRC}\CHANGELOG.txt"
  File "${SRC}\LICENSE.txt"
  File "${SRC}\*-LICENSE.txt"
  File "${SRC}\*-COPYRIGHT.txt"
  File "${SRC}\ONNXRUNTIME-ThirdPartyNotices.txt"
  WriteUninstaller "$INSTDIR\Uninstall.exe"
  CreateDirectory "$SMPROGRAMS\OctoSkim"
  CreateShortcut "$SMPROGRAMS\OctoSkim\OctoSkim.lnk" "$INSTDIR\OctoSkim.exe" "" "$INSTDIR\octoskim.ico"
  CreateShortcut "$SMPROGRAMS\OctoSkim\OctoSkim Help.lnk" "$INSTDIR\HELP.html"
  CreateShortcut "$SMPROGRAMS\OctoSkim\Uninstall OctoSkim.lnk" "$INSTDIR\Uninstall.exe"
  ; Windows Firewall: allow OctoSkim on private (home) networks, so there is no prompt on first start
  nsExec::Exec 'netsh advfirewall firewall delete rule name="OctoSkim"'
  nsExec::Exec 'netsh advfirewall firewall add rule name="OctoSkim" dir=in action=allow program="$INSTDIR\OctoSkim.exe" enable=yes profile=private'
  WriteRegStr HKLM "Software\OctoSkim" "InstallDir" "$INSTDIR"
  !define UNKEY "Software\Microsoft\Windows\CurrentVersion\Uninstall\OctoSkim"
  WriteRegStr HKLM "${UNKEY}" "DisplayName" "OctoSkim"
  WriteRegStr HKLM "${UNKEY}" "DisplayVersion" "${VERSION}"
  WriteRegStr HKLM "${UNKEY}" "Publisher" "VE6KDX"
  WriteRegStr HKLM "${UNKEY}" "DisplayIcon" "$INSTDIR\octoskim.ico"
  WriteRegStr HKLM "${UNKEY}" "UninstallString" '"$INSTDIR\Uninstall.exe"'
  WriteRegStr HKLM "${UNKEY}" "URLInfoAbout" "https://github.com/Karl-VE6KDX/OctoSkim"
  WriteRegDWORD HKLM "${UNKEY}" "NoModify" 1
  WriteRegDWORD HKLM "${UNKEY}" "NoRepair" 1
SectionEnd

Section "Desktop shortcut" SecDesk
  CreateShortcut "$DESKTOP\OctoSkim.lnk" "$INSTDIR\OctoSkim.exe" "" "$INSTDIR\octoskim.ico"
SectionEnd

Section /o "Start OctoSkim when I sign in to Windows" SecStart
  CreateShortcut "$SMSTARTUP\OctoSkim.lnk" "$INSTDIR\OctoSkim.exe" "" "$INSTDIR\octoskim.ico" 0 SW_SHOWMINIMIZED
SectionEnd

!insertmacro MUI_FUNCTION_DESCRIPTION_BEGIN
  !insertmacro MUI_DESCRIPTION_TEXT ${SecMain} "OctoSkim, its Help guide and a Start menu entry. Also lets OctoSkim through Windows Firewall on private networks."
  !insertmacro MUI_DESCRIPTION_TEXT ${SecDesk} "A OctoSkim icon on the desktop."
  !insertmacro MUI_DESCRIPTION_TEXT ${SecStart} "Starts OctoSkim (minimised) every time you sign in. Tick 'Start skimming when OctoSkim starts' in Settings > Advanced to have it skim straight away."
!insertmacro MUI_FUNCTION_DESCRIPTION_END

Section "Uninstall"
  SetRegView 64
  nsExec::Exec 'taskkill /IM OctoSkim.exe'
  Sleep 1500
  nsExec::Exec 'taskkill /F /IM OctoSkim.exe'
  nsExec::Exec 'netsh advfirewall firewall delete rule name="OctoSkim"'
  Delete "$INSTDIR\*.*"
  RMDir "$INSTDIR"
  Delete "$SMPROGRAMS\OctoSkim\*.lnk"
  RMDir "$SMPROGRAMS\OctoSkim"
  Delete "$DESKTOP\OctoSkim.lnk"
  Delete "$SMSTARTUP\OctoSkim.lnk"
  DeleteRegKey HKLM "Software\Microsoft\Windows\CurrentVersion\Uninstall\OctoSkim"
  DeleteRegKey HKLM "Software\OctoSkim"
  ; settings in %APPDATA%\OctoSkim are kept, in case OctoSkim is installed again
SectionEnd
