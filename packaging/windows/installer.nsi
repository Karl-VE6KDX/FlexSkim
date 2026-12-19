; FlexSkim Windows installer (0.28.0). Built on Linux by build-windows.sh with makensis (NSIS 3):
;   makensis -DVERSION=x.y.z -DSRC=<folder with the files> -DOUT=<setup.exe> installer.nsi
; Installs into one fixed folder (Program Files\FlexSkim), so Windows Firewall and antivirus exclusions keep working
; across updates (a new unzipped folder per version asked again every time). Settings stay in %APPDATA%\FlexSkim.

Unicode true
Target amd64-unicode   ; a 64-bit installer (FlexSkim is 64-bit only)
SetCompressor /SOLID lzma
RequestExecutionLevel admin

!include "MUI2.nsh"
!include "x64.nsh"

Name "FlexSkim ${VERSION}"
OutFile "${OUT}"
InstallDir "$PROGRAMFILES64\FlexSkim"
InstallDirRegKey HKLM "Software\FlexSkim" "InstallDir"
BrandingText "FlexSkim ${VERSION} - Designed and tested by VE6KDX. Code written by Claude (Anthropic) using Claude Code"
VIProductVersion "${VERSION}.0"
VIAddVersionKey "ProductName" "FlexSkim"
VIAddVersionKey "FileDescription" "FlexSkim installer"
VIAddVersionKey "FileVersion" "${VERSION}"
VIAddVersionKey "LegalCopyright" "VE6KDX, GPL-3.0"

!define MUI_ICON "${SRC}\flexskim.ico"
!define MUI_UNICON "${SRC}\flexskim.ico"
!define MUI_ABORTWARNING
!define MUI_WELCOMEPAGE_TEXT "This installs FlexSkim ${VERSION}, the WSPR, FST4, FT8/FT4 and CW skimmer for FlexRadio.$\r$\n$\r$\nIf FlexSkim is running, it will be closed first. Your settings are kept."
!define MUI_FINISHPAGE_RUN "$INSTDIR\FlexSkim.exe"
!define MUI_FINISHPAGE_RUN_TEXT "Start FlexSkim now"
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
    MessageBox MB_ICONSTOP "FlexSkim needs 64-bit Windows."
    Abort
  ${EndIf}
  SetRegView 64
  SetShellVarContext all ; shortcuts for every user of this PC
FunctionEnd
Function un.onInit
  SetRegView 64
  SetShellVarContext all
FunctionEnd

Section "FlexSkim (required)" SecMain
  SectionIn RO
  ; close a running copy, or its files can't be replaced
  nsExec::Exec 'taskkill /IM FlexSkim.exe'
  Sleep 1500
  nsExec::Exec 'taskkill /F /IM FlexSkim.exe'
  SetOutPath "$INSTDIR"
  File "${SRC}\FlexSkim.exe"
  File "${SRC}\libfftw3f-3.dll"
  File "${SRC}\onnxruntime.dll"
  File "${SRC}\flexskim.ico"
  File "${SRC}\HELP.html"
  File "${SRC}\README.txt"
  File "${SRC}\CHANGELOG.txt"
  File "${SRC}\LICENSE.txt"
  File "${SRC}\*-LICENSE.txt"
  File "${SRC}\*-COPYRIGHT.txt"
  File "${SRC}\ONNXRUNTIME-ThirdPartyNotices.txt"
  WriteUninstaller "$INSTDIR\Uninstall.exe"
  CreateDirectory "$SMPROGRAMS\FlexSkim"
  CreateShortcut "$SMPROGRAMS\FlexSkim\FlexSkim.lnk" "$INSTDIR\FlexSkim.exe" "" "$INSTDIR\flexskim.ico"
  CreateShortcut "$SMPROGRAMS\FlexSkim\FlexSkim Help.lnk" "$INSTDIR\HELP.html"
  CreateShortcut "$SMPROGRAMS\FlexSkim\Uninstall FlexSkim.lnk" "$INSTDIR\Uninstall.exe"
  ; Windows Firewall: allow FlexSkim on private (home) networks, so there is no prompt on first start
  nsExec::Exec 'netsh advfirewall firewall delete rule name="FlexSkim"'
  nsExec::Exec 'netsh advfirewall firewall add rule name="FlexSkim" dir=in action=allow program="$INSTDIR\FlexSkim.exe" enable=yes profile=private'
  WriteRegStr HKLM "Software\FlexSkim" "InstallDir" "$INSTDIR"
  !define UNKEY "Software\Microsoft\Windows\CurrentVersion\Uninstall\FlexSkim"
  WriteRegStr HKLM "${UNKEY}" "DisplayName" "FlexSkim"
  WriteRegStr HKLM "${UNKEY}" "DisplayVersion" "${VERSION}"
  WriteRegStr HKLM "${UNKEY}" "Publisher" "VE6KDX"
  WriteRegStr HKLM "${UNKEY}" "DisplayIcon" "$INSTDIR\flexskim.ico"
  WriteRegStr HKLM "${UNKEY}" "UninstallString" '"$INSTDIR\Uninstall.exe"'
  WriteRegStr HKLM "${UNKEY}" "URLInfoAbout" "https://github.com/Karl-VE6KDX/FlexSkim"
  WriteRegDWORD HKLM "${UNKEY}" "NoModify" 1
  WriteRegDWORD HKLM "${UNKEY}" "NoRepair" 1
SectionEnd

Section "Desktop shortcut" SecDesk
  CreateShortcut "$DESKTOP\FlexSkim.lnk" "$INSTDIR\FlexSkim.exe" "" "$INSTDIR\flexskim.ico"
SectionEnd

Section /o "Start FlexSkim when I sign in to Windows" SecStart
  CreateShortcut "$SMSTARTUP\FlexSkim.lnk" "$INSTDIR\FlexSkim.exe" "" "$INSTDIR\flexskim.ico" 0 SW_SHOWMINIMIZED
SectionEnd

!insertmacro MUI_FUNCTION_DESCRIPTION_BEGIN
  !insertmacro MUI_DESCRIPTION_TEXT ${SecMain} "FlexSkim, its Help guide and a Start menu entry. Also lets FlexSkim through Windows Firewall on private networks."
  !insertmacro MUI_DESCRIPTION_TEXT ${SecDesk} "A FlexSkim icon on the desktop."
  !insertmacro MUI_DESCRIPTION_TEXT ${SecStart} "Starts FlexSkim (minimised) every time you sign in. Tick 'Start skimming when FlexSkim starts' in Settings > Advanced to have it skim straight away."
!insertmacro MUI_FUNCTION_DESCRIPTION_END

Section "Uninstall"
  SetRegView 64
  nsExec::Exec 'taskkill /IM FlexSkim.exe'
  Sleep 1500
  nsExec::Exec 'taskkill /F /IM FlexSkim.exe'
  nsExec::Exec 'netsh advfirewall firewall delete rule name="FlexSkim"'
  Delete "$INSTDIR\*.*"
  RMDir "$INSTDIR"
  Delete "$SMPROGRAMS\FlexSkim\*.lnk"
  RMDir "$SMPROGRAMS\FlexSkim"
  Delete "$DESKTOP\FlexSkim.lnk"
  Delete "$SMSTARTUP\FlexSkim.lnk"
  DeleteRegKey HKLM "Software\Microsoft\Windows\CurrentVersion\Uninstall\FlexSkim"
  DeleteRegKey HKLM "Software\FlexSkim"
  ; settings in %APPDATA%\FlexSkim are kept, in case FlexSkim is installed again
SectionEnd
