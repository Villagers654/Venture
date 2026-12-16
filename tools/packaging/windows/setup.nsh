!include nsDialogs.nsh
!addplugindir /x86-unicode "${UI_DIR}"
XPStyle on
ChangeUI all "${NSISDIR}\Contrib\UIs\modern.exe"
Page custom SetupPage DirectoryLeave
Page custom OnlinePage
Page instfiles "" ProgressPage
Page custom ReadyPage
UninstPage custom un.RemovePage
UninstPage instfiles "" un.ProgressPage
LoadLanguageFile "${NSISDIR}\Contrib\Language files\English.nlf"

; Roles in venture_ui.cpp. Coordinates are logical pixels at 96 DPI.
!define FRAME 0
!define PAGE 1
!define TITLE 2
!define SUCCESS 3
!define PRIMARY 6
!define SECONDARY 7
!define FOLDER 4
!define TOGGLE 5
!define NOTE 8
!define PROGRESS 9
!define PRIVACY 10

Var SkipUpdates
Var OfflineImports

Var Folder
Var CreateDesktop
Var EyeScale
Var SteamArt
Var Angle
Var Layoutlib
Var Dialog
Var Control

!macro Preference NAME DEFAULT
  ClearErrors
  ReadRegDWORD $${NAME} HKCU "${APP_KEY}" "${NAME}"
  ${If} ${Errors}
    StrCpy $${NAME} ${DEFAULT}
  ${EndIf}
!macroend

Function LoadComponents
  !insertmacro Preference EyeScale 1
  !insertmacro Preference SteamArt 1
  !insertmacro Preference Angle 1
  !insertmacro Preference Layoutlib 0
  StrCpy $CreateDesktop 0
  StrCpy $SkipUpdates 0
  StrCpy $OfflineImports 0
FunctionEnd

Function SelectedSize
  StrCpy $0 ${SIZE_KB}
  ${If} $EyeScale == 0
    IntOp $0 $0 - ${EYESCALE_KB}
  ${EndIf}
  ${If} $SteamArt == 0
    IntOp $0 $0 - ${STEAMART_KB}
  ${EndIf}
  ${If} $Angle == 0
    IntOp $0 $0 - ${ANGLE_KB}
  ${EndIf}
FunctionEnd

!macro UI PREFIX INIT
Function ${INIT}
  SetAutoClose true
  VentureUI::Style /NOUNLOAD $HWNDPARENT ${FRAME} 0
FunctionEnd

Function ${PREFIX}ProgressPage
  FindWindow $Dialog "#32770" "" $HWNDPARENT
  VentureUI::Style /NOUNLOAD $Dialog ${PAGE} 0
  GetDlgItem $Control $Dialog 1006
  VentureUI::Style /NOUNLOAD $Control ${NOTE} 108
  GetDlgItem $Control $Dialog 1004
  VentureUI::Style /NOUNLOAD $Control ${PROGRESS} 154
FunctionEnd
!macroend
!insertmacro UI "" .onGUIInit
!insertmacro UI "un." un.onGUIInit

!macro BeginPage ACTION
  nsDialogs::Create 1044
  Pop $Dialog
  VentureUI::Style /NOUNLOAD $Dialog ${PAGE} 0
  GetDlgItem $Control $HWNDPARENT 1
  SendMessage $Control ${WM_SETTEXT} 0 "STR:${ACTION}"
!macroend

!macro Header CAPTION ACTION Y
  !insertmacro BeginPage "${ACTION}"
  ${NSD_CreateLabel} 0 0 100% 24 "${CAPTION}"
  Pop $Control
  VentureUI::Style /NOUNLOAD $Control ${TITLE} ${Y}
!macroend

!macro Option NAME Y TEXT
  ${NSD_CreateCheckbox} 0 0 100% 24 "${TEXT}"
  Pop $Control
  ${NSD_SetState} $Control $${NAME}
  ${NSD_OnClick} $Control ${NAME}Changed
  VentureUI::Style /NOUNLOAD $Control ${TOGGLE} ${Y}
!macroend

!macro Changed NAME
Function ${NAME}Changed
  Pop $Control
  ${NSD_GetState} $Control $${NAME}
FunctionEnd
!macroend
!insertmacro Changed EyeScale
!insertmacro Changed SteamArt
!insertmacro Changed Angle
!ifdef LAYOUTLIB_MB
!insertmacro Changed Layoutlib
!endif
!insertmacro Changed CreateDesktop

Function SetupPage
  ; A fresh interactive install defaults to a desktop shortcut. Updates
  ; respect a shortcut the user has since removed.
  ${IfNot} ${FileExists} "$INSTDIR\uninstall.lst"
  ${OrIf} ${FileExists} "$DESKTOP\${APP}.lnk"
    StrCpy $CreateDesktop 1
  ${EndIf}
  !insertmacro BeginPage "&Next"
  ${NSD_CreateBrowseButton} 0 0 100% 24 "$INSTDIR"
  Pop $Folder
  ${NSD_OnClick} $Folder BrowseFolder
  VentureUI::Style /NOUNLOAD $Folder ${FOLDER} 24
  !insertmacro Option EyeScale 82 "&Eye scaling data"
  !insertmacro Option SteamArt 124 "&Steam art data"
  !insertmacro Option Angle 166 "&ANGLE (OpenGL ES)"
!ifdef LAYOUTLIB_MB
  !insertmacro Option Layoutlib 208 "&Layoutlib (Android 2D, ${LAYOUTLIB_MB} MB download)"
!endif
  !insertmacro Option CreateDesktop 250 "&Desktop shortcut"
  nsDialogs::Show
FunctionEnd

!insertmacro Changed SkipUpdates
!insertmacro Changed OfflineImports

!macro OnlineNote Y TEXT
  ${NSD_CreateLabel} 0 0 100% 24 "${TEXT}"
  Pop $Control
  VentureUI::Style /NOUNLOAD $Control ${NOTE} ${Y}
!macroend

Function OnlinePage
  !insertmacro Header "Online features" "&Install" 14
  !insertmacro OnlineNote 56 "You can change these options anytime in Settings."
  !insertmacro Option SkipUpdates 98 "&Skip automatic update checks"
  !insertmacro OnlineNote 124 "Venture checks GitHub and Maven Central for updates."
  !insertmacro Option OfflineImports 159 "&Keep imported game lookups offline"
  !insertmacro OnlineNote 185 "OculusDB uses the package name to find the store page."
  ${NSD_CreateButton} 0 0 100% 24 "&Privacy policy"
  Pop $Control
  ${NSD_OnClick} $Control OpenPrivacy
  VentureUI::Style /NOUNLOAD $Control ${PRIVACY} 239
  nsDialogs::Show
FunctionEnd

Function OpenPrivacy
  Pop $Control
  InitPluginsDir
  File "/oname=$PLUGINSDIR\privacy.txt" "${PRIVACY_FILE}"
  Exec '"$SYSDIR\notepad.exe" "$PLUGINSDIR\privacy.txt"'
FunctionEnd

Function BrowseFolder
  Pop $0
  nsDialogs::SelectFolderDialog "Choose a folder for Venture" "$INSTDIR"
  Pop $0
  ${If} $0 != error
  ${AndIf} $0 != ""
    ${GetFileName} "$0" $1
    ${If} $1 != "Venture"
      GetFullPathName $0 "$0\Venture"
    ${EndIf}
    StrCpy $INSTDIR $0
    ${NSD_SetText} $Folder "$INSTDIR"
  ${EndIf}
FunctionEnd

Function ReadyPage
  IfAbort 0 +2
    Abort
  !insertmacro BeginPage "&Close"
  ; Use the page's two actions instead of the wizard footer.
  ShowWindow $Control ${SW_HIDE}
  GetDlgItem $Control $HWNDPARENT 2
  ShowWindow $Control ${SW_HIDE}
  GetDlgItem $Control $HWNDPARENT 3
  ShowWindow $Control ${SW_HIDE}
  ${NSD_CreateLabel} 0 0 100% 24 "Venture is ready"
  Pop $Control
  VentureUI::Style /NOUNLOAD $Control ${SUCCESS} 72
  ${NSD_CreateButton} 0 0 100% 24 "&Close"
  Pop $Control
  ${NSD_OnClick} $Control CloseSetup
  VentureUI::Style /NOUNLOAD $Control ${SECONDARY} 242
  ${NSD_CreateButton} 0 0 100% 24 "&Launch Venture"
  Pop $Control
  ${NSD_OnClick} $Control LaunchVenture
  VentureUI::Style /NOUNLOAD $Control ${PRIMARY} 242
  ${NSD_SetFocus} $Control
  nsDialogs::Show
FunctionEnd

Function CloseSetup
  Pop $Control
  System::Call 'user32::PostMessageW(p $HWNDPARENT, i ${WM_COMMAND}, p 1, p 0)'
FunctionEnd

Function LaunchVenture
  Pop $Control
  Exec '"$INSTDIR\venture.exe"'
  System::Call 'user32::PostMessageW(p $HWNDPARENT, i ${WM_COMMAND}, p 1, p 0)'
FunctionEnd

Function un.RemovePage
  !insertmacro Header "Uninstall Venture?" "&Uninstall" 102
  ${NSD_CreateLabel} 0 0 100% 24 "Games, saves and settings will be kept."
  Pop $Control
  VentureUI::Style /NOUNLOAD $Control ${NOTE} 158
  nsDialogs::Show
FunctionEnd
