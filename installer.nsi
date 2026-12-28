Unicode true
!include "MUI2.nsh"

!define APP_NAME "记事本"
!define APP_VERSION "2.10"
!define APP_VERSION_TAG "v2.10"
!define APP_UPDATE_DATE "2026-12-28"
!define UNINST_KEY "Software\Microsoft\Windows\CurrentVersion\Uninstall\MyEdairyNotepad"

Name "${APP_NAME} ${APP_VERSION_TAG}"
OutFile "release\记事本安装包_${APP_VERSION_TAG}.exe"
InstallDir "$LOCALAPPDATA\Programs\MyEdairy"
InstallDirRegKey HKCU "Software\MyEdairy\Notepad" "InstallDir"
RequestExecutionLevel user
SetCompressor /SOLID lzma
ShowInstDetails show
ShowUnInstDetails show

VIProductVersion "2.10.0.0"
VIAddVersionKey /LANG=2052 "ProductName" "${APP_NAME} ${APP_VERSION_TAG}"
VIAddVersionKey /LANG=2052 "FileDescription" "${APP_NAME} ${APP_VERSION_TAG} 安装程序（更新 ${APP_UPDATE_DATE}）"
VIAddVersionKey /LANG=2052 "FileVersion" "${APP_VERSION}"
VIAddVersionKey /LANG=2052 "ProductVersion" "${APP_VERSION}"
VIAddVersionKey /LANG=2052 "LegalCopyright" "MyEdairy"

!define MUI_ICON "res\app.ico"
!define MUI_UNICON "res\app.ico"
!define MUI_ABORTWARNING

!define MUI_WELCOMEPAGE_TITLE "${APP_NAME} ${APP_VERSION_TAG} 安装向导"
!define MUI_WELCOMEPAGE_TEXT "将安装 ${APP_NAME} ${APP_VERSION_TAG}（更新日期 ${APP_UPDATE_DATE}）。$\r$\n$\r$\nC++ / Qt5 原生版，与 Python 版加密仓库及数据格式完全兼容，包含日记与文档的层级管理、富文本编辑、图片与多格式导入导出。"
!insertmacro MUI_PAGE_WELCOME
!insertmacro MUI_PAGE_DIRECTORY
!insertmacro MUI_PAGE_INSTFILES
!define MUI_FINISHPAGE_TITLE "${APP_NAME} ${APP_VERSION_TAG} 安装完成"
!define MUI_FINISHPAGE_TEXT "已安装 ${APP_NAME} ${APP_VERSION_TAG}（更新日期 ${APP_UPDATE_DATE}）。$\r$\n原有 Config.ini 与加密仓库数据将完整保留。"
!define MUI_FINISHPAGE_RUN "$INSTDIR\记事本.exe"
!define MUI_FINISHPAGE_RUN_TEXT "立即运行记事本"
!insertmacro MUI_PAGE_FINISH

!insertmacro MUI_UNPAGE_CONFIRM
!insertmacro MUI_UNPAGE_INSTFILES
!insertmacro MUI_LANGUAGE "SimpChinese"

Function .onInit
  ; 静默安装时尊重命令行 /D 指定的目录
  IfSilent init_done
  ; 已有 MyEdairy 数据目录时优先安装到该目录，直接复用现有 Config.ini 与加密仓库
  IfFileExists "D:\MyEdairy\Config.ini" 0 init_done
  StrCpy $INSTDIR "D:\MyEdairy"
init_done:
FunctionEnd

Section "记事本主程序（必须）" SecMain
  SectionIn RO
  SetOutPath "$INSTDIR"
  File "dist\记事本.exe"
  File "dist\app.ico"
  File "dist\Qt5Core.dll"
  File "dist\Qt5Gui.dll"
  File "dist\Qt5Network.dll"
  File "dist\Qt5PrintSupport.dll"
  File "dist\Qt5Widgets.dll"
  File "dist\libgcc_s_seh-1.dll"
  File "dist\libstdc++-6.dll"
  File "dist\libwinpthread-1.dll"
  File /r "dist\platforms"
  File /r "dist\printsupport"
  File /r "dist\styles"
  File /r "dist\imageformats"
  WriteUninstaller "$INSTDIR\uninstall.exe"

  CreateShortCut "$DESKTOP\记事本.lnk" "$INSTDIR\记事本.exe" "" "$INSTDIR\app.ico" 0
  CreateDirectory "$SMPROGRAMS\记事本"
  CreateShortCut "$SMPROGRAMS\记事本\记事本.lnk" "$INSTDIR\记事本.exe" "" "$INSTDIR\app.ico" 0
  CreateShortCut "$SMPROGRAMS\记事本\卸载记事本.lnk" "$INSTDIR\uninstall.exe" "" "$INSTDIR\app.ico" 0

  WriteRegStr HKCU "Software\MyEdairy\Notepad" "InstallDir" "$INSTDIR"
  WriteRegStr HKCU "${UNINST_KEY}" "DisplayName" "${APP_NAME} ${APP_VERSION_TAG}"
  WriteRegStr HKCU "${UNINST_KEY}" "DisplayVersion" "${APP_VERSION}"
  WriteRegStr HKCU "${UNINST_KEY}" "Publisher" "MyEdairy"
  WriteRegStr HKCU "${UNINST_KEY}" "DisplayIcon" "$INSTDIR\app.ico"
  WriteRegStr HKCU "${UNINST_KEY}" "InstallLocation" "$INSTDIR"
  WriteRegStr HKCU "${UNINST_KEY}" "UninstallString" "$\"$INSTDIR\uninstall.exe$\""
  WriteRegDWORD HKCU "${UNINST_KEY}" "NoModify" 1
  WriteRegDWORD HKCU "${UNINST_KEY}" "NoRepair" 1
SectionEnd

Section "Uninstall"
  Delete "$DESKTOP\记事本.lnk"
  Delete "$SMPROGRAMS\记事本\记事本.lnk"
  Delete "$SMPROGRAMS\记事本\卸载记事本.lnk"
  RMDir "$SMPROGRAMS\记事本"
  DeleteRegKey HKCU "Software\MyEdairy\Notepad"
  DeleteRegKey HKCU "${UNINST_KEY}"

  ; 仅删除安装的程序文件与运行库，保留 Config.ini 与 Data（用户数据）
  Delete "$INSTDIR\uninstall.exe"
  Delete "$INSTDIR\app.ico"
  Delete "$INSTDIR\记事本.exe"
  Delete "$INSTDIR\Qt5Core.dll"
  Delete "$INSTDIR\Qt5Gui.dll"
  Delete "$INSTDIR\Qt5Network.dll"
  Delete "$INSTDIR\Qt5PrintSupport.dll"
  Delete "$INSTDIR\Qt5Widgets.dll"
  Delete "$INSTDIR\libgcc_s_seh-1.dll"
  Delete "$INSTDIR\libstdc++-6.dll"
  Delete "$INSTDIR\libwinpthread-1.dll"
  RMDir /r "$INSTDIR\platforms"
  RMDir /r "$INSTDIR\printsupport"
  RMDir /r "$INSTDIR\styles"
  RMDir /r "$INSTDIR\imageformats"
  RMDir "$INSTDIR"
SectionEnd
