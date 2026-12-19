; 记事本 - NSIS 安装脚本
; 全项目唯一路径：D:\release\MyEdairy

Unicode true

!include "MUI2.nsh"
!include "LogicLib.nsh"

; ==================== 基本信息 ====================
Name "记事本"
OutFile "..\记事本_安装包_崩溃修复版.exe"
; 固定唯一路径，不读旧注册表、不找 D:\日记本
InstallDir "D:\release\MyEdairy"
RequestExecutionLevel admin

; 强制覆盖为唯一路径，忽略任何旧版本写入的 InstallDir
Function .onInit
  StrCpy $INSTDIR "D:\release\MyEdairy"
FunctionEnd

; 品牌图标
!define MUI_ICON "..\app.ico"
!define MUI_UNICON "..\app.ico"

; ==================== 界面配置 ====================
!define MUI_ABORTWARNING
!define MUI_WELCOMEPAGE_TITLE "欢迎使用 记事本 安装向导"
!define MUI_WELCOMEPAGE_TEXT "本向导将把 记事本 安装到唯一目录 D:\release\MyEdairy。$\r$\n$\r$\n桌面与开始菜单图标会自动替换为新版本入口，原有日记与文档数据不会丢失。$\r$\n$\r$\n点击“下一步”继续。"
!define MUI_LICENSEPAGE_TEXT_TOP "请仔细阅读以下许可说明："
!define MUI_COMPONENTSPAGE_SMALLDESC
!define MUI_FINISHPAGE_TITLE "安装完成"
!define MUI_FINISHPAGE_TEXT "记事本 已安装到 D:\release\MyEdairy。$\r$\n$\r$\n桌面与开始菜单图标已自动替换为新版本入口，数据仍在程序所在目录，原有日记与文档不会丢失。$\r$\n$\r$\n若桌面图标仍显示旧样式，注销后重新登录即可彻底刷新图标缓存。"
; 立即运行必须指向真实存在的 exe（此前指向 记事本.exe 是坏的）
!define MUI_FINISHPAGE_RUN "$INSTDIR\记事本_免安装版.exe"
!define MUI_FINISHPAGE_RUN_TEXT "立即运行 记事本"

!insertmacro MUI_PAGE_WELCOME
!insertmacro MUI_PAGE_LICENSE "LICENSE.txt"
!insertmacro MUI_PAGE_DIRECTORY
!insertmacro MUI_PAGE_INSTFILES
!insertmacro MUI_PAGE_FINISH

!insertmacro MUI_UNPAGE_WELCOME
!insertmacro MUI_UNPAGE_CONFIRM
!insertmacro MUI_UNPAGE_INSTFILES
!insertmacro MUI_UNPAGE_FINISH

!insertmacro MUI_LANGUAGE "SimpChinese"

; 刷新 Shell 图标缓存：桌面/开始菜单图标当场替换，不再显示旧图标
!macro REFRESH_ICONS
  System::Call 'shell32::SHChangeNotify(i 0x08000000, i 0x0000, p 0, p 0)'
!macroend

; ==================== 安装组件 ====================
Section "记事本（必装）" SecMain
  SectionIn RO

  ; 结束正在运行的进程（含绿色版真实进程名），避免文件被占用
  DetailPrint "正在关闭正在运行的进程..."
  nsExec::ExecToStack 'taskkill /F /IM "记事本_免安装版.exe" /T'
  Pop $0
  nsExec::ExecToStack 'taskkill /F /IM "记事本.exe" /T'
  Pop $0
  nsExec::ExecToStack 'taskkill /F /IM "日记本.exe" /T'
  Pop $0
  Sleep 800

  SetOutPath "$INSTDIR"
  ; 完整内嵌程序本体：编译期把 记事本_免安装版.exe 压入安装包，安装时解压到目标目录。
  ; 目标与源同名同目录属于正常覆盖（内容一致），不会损坏文件；这样拷到新电脑也能装出可用程序。
  File "..\记事本_免安装版.exe"
  File "..\app.ico"
  File "..\Readme.txt"

  ; ---- eDiary 风格目录结构：Data（仓库+Backup）/ Papers / Skins / Config.ini ----
  CreateDirectory "$INSTDIR\Data"
  CreateDirectory "$INSTDIR\Data\Backup"
  CreateDirectory "$INSTDIR\Papers"
  CreateDirectory "$INSTDIR\Skins"
  SetOutPath "$INSTDIR\Skins"
  File /oname=app.ico "..\app.ico"
  SetOutPath "$INSTDIR"
  ; 已有 Config.ini 时保留用户上次选择的仓库位置，不覆盖
  IfFileExists "$INSTDIR\Config.ini" +2 0
    WriteIniStr "$INSTDIR\Config.ini" "Vault" "path" "$INSTDIR\Data\我的记事本.data"

  ; ---- 一次性清掉旧目录/旧图标留下的所有入口 ----
  Delete "$DESKTOP\日记本.lnk"
  Delete "$DESKTOP\记事本.lnk"
  Delete "$SMPROGRAMS\日记本\日记本.lnk"
  Delete "$SMPROGRAMS\日记本\卸载日记本.lnk"
  RMDir "$SMPROGRAMS\日记本"
  Delete "$SMPROGRAMS\记事本\记事本.lnk"
  Delete "$SMPROGRAMS\记事本\卸载记事本.lnk"

  ; 写注册表（用于卸载与版本信息）
  WriteRegStr HKCU "Software\记事本" "InstallDir" "$INSTDIR"
  WriteRegStr HKCU "Software\Microsoft\Windows\CurrentVersion\Uninstall\记事本" "DisplayName" "记事本"
  WriteRegStr HKCU "Software\Microsoft\Windows\CurrentVersion\Uninstall\记事本" "UninstallString" "$INSTDIR\uninst.exe"
  WriteRegStr HKCU "Software\Microsoft\Windows\CurrentVersion\Uninstall\记事本" "DisplayIcon" "$INSTDIR\app.ico"
  WriteRegStr HKCU "Software\Microsoft\Windows\CurrentVersion\Uninstall\记事本" "Publisher" "记事本"
  WriteRegStr HKCU "Software\Microsoft\Windows\CurrentVersion\Uninstall\记事本" "DisplayVersion" "1.5"
  WriteRegDWORD HKCU "Software\Microsoft\Windows\CurrentVersion\Uninstall\记事本" "NoModify" 1
  WriteRegDWORD HKCU "Software\Microsoft\Windows\CurrentVersion\Uninstall\记事本" "NoRepair" 1
  DeleteRegKey HKCU "Software\Microsoft\Windows\CurrentVersion\Uninstall\日记本"

  ; .data 加密仓库文件关联：红色记事本图标 + 双击用本程序打开
  WriteRegStr HKCU "Software\Classes\.data" "" "JiShiBen.Vault.data"
  WriteRegStr HKCU "Software\Classes\.data" "PerceivedType" "document"
  WriteRegStr HKCU "Software\Classes\JiShiBen.Vault.data" "" "记事本加密仓库"
  WriteRegStr HKCU "Software\Classes\JiShiBen.Vault.data\DefaultIcon" "" "$INSTDIR\app.ico,0"
  WriteRegStr HKCU "Software\Classes\JiShiBen.Vault.data\shell\open\command" "" '"$INSTDIR\记事本_免安装版.exe" "%1"'
  WriteRegStr HKCU "Software\Classes\.data\OpenWithProgids" "JiShiBen.Vault.data" ""

  ; 快捷方式由 NSIS 直接创建，目标必须是真实存在的 记事本_免安装版.exe
  SetOutPath "$INSTDIR"
  CreateShortCut "$DESKTOP\记事本.lnk" "$INSTDIR\记事本_免安装版.exe" "" "$INSTDIR\app.ico" 0 SW_SHOWNORMAL "" "记事本"
  CreateDirectory "$SMPROGRAMS\记事本"
  CreateShortCut "$SMPROGRAMS\记事本\记事本.lnk" "$INSTDIR\记事本_免安装版.exe" "" "$INSTDIR\app.ico" 0 SW_SHOWNORMAL "" "记事本"
  CreateShortCut "$SMPROGRAMS\记事本\卸载记事本.lnk" "$INSTDIR\uninst.exe" "" "" 0 SW_SHOWNORMAL "" "卸载 记事本"

  ; 立即刷新图标缓存，桌面/开始菜单图标当场替换
  !insertmacro REFRESH_ICONS

  WriteUninstaller "$INSTDIR\uninst.exe"
SectionEnd

; ==================== 卸载 ====================
Section "Uninstall"
  Delete "$DESKTOP\记事本.lnk"
  Delete "$DESKTOP\日记本.lnk"
  Delete "$SMPROGRAMS\记事本\记事本.lnk"
  Delete "$SMPROGRAMS\记事本\卸载记事本.lnk"
  RMDir "$SMPROGRAMS\记事本"
  Delete "$SMPROGRAMS\日记本\日记本.lnk"
  Delete "$SMPROGRAMS\日记本\卸载日记本.lnk"
  RMDir "$SMPROGRAMS\日记本"

  ; 只删卸载器本身；exe / app.ico / 数据 / 源码都是项目文件，绝不删除
  Delete "$INSTDIR\uninst.exe"

  ; 清理 .data 文件关联（只删指向本程序的 ProgID）
  DeleteRegKey HKCU "Software\Classes\JiShiBen.Vault.data"
  DeleteRegValue HKCU "Software\Classes\.data\OpenWithProgids" "JiShiBen.Vault.data"
  ReadRegStr $0 HKCU "Software\Classes\.data" ""
  StrCmp $0 "JiShiBen.Vault.data" 0 +3
    DeleteRegValue HKCU "Software\Classes\.data" ""
    DeleteRegValue HKCU "Software\Classes\.data" "PerceivedType"

  DeleteRegKey HKCU "Software\Microsoft\Windows\CurrentVersion\Uninstall\记事本"
  DeleteRegKey HKCU "Software\记事本"

  !insertmacro REFRESH_ICONS
SectionEnd
