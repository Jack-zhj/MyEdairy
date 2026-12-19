# -*- coding: utf-8 -*-
"""记事本 - .data 加密仓库文件关联（Windows 注册表）

借鉴成熟桌面软件做法：
  * 把 .data 后缀关联到本程序，图标用应用红色「记」图标（app.ico）；
  * 双击 .data 文件时，Windows 把文件路径作为命令行参数传给 exe，
    main() 识别后直接进入「账号密码解锁查看」流程。

只在当前用户（HKCU）写入，不需要管理员权限；纯标准库，打包无额外依赖。
"""
import os
import sys

PROG_ID = "JiShiBen.Vault.data"          # 文件类型标识
DESC = "记事本加密仓库"


def _exe_path():
    if getattr(sys, "frozen", False):
        return os.path.abspath(sys.executable)
    arg0 = sys.argv[0] if sys.argv else ""
    # 只有 argv[0] 确实是 .py/.pyw 脚本时才用它；python -c 等场景回退到解释器
    if arg0.lower().endswith((".py", ".pyw")) and os.path.isfile(arg0):
        return os.path.abspath(arg0)
    return os.path.abspath(sys.executable)


def _icon_path():
    exe = _exe_path()
    ico = os.path.join(os.path.dirname(exe), "app.ico")
    return ico if os.path.isfile(ico) else exe


def register():
    """写入 .data 文件关联（图标 + 双击打开）。失败返回 (False, 原因)，静默不影响主程序。"""
    if sys.platform != "win32":
        return (False, "非 Windows 平台")
    try:
        import winreg
    except Exception as e:
        return (False, "无法加载注册表模块：%s" % e)
    exe = _exe_path()
    ico = _icon_path()
    try:
        # 1) .data 后缀 -> ProgID
        k = winreg.CreateKeyEx(winreg.HKEY_CURRENT_USER, r"Software\Classes\.data",
                               0, winreg.KEY_WRITE)
        winreg.SetValueEx(k, "", 0, winreg.REG_SZ, PROG_ID)
        winreg.SetValueEx(k, "PerceivedType", 0, winreg.REG_SZ, "document")
        winreg.CloseKey(k)

        # 2) ProgID 描述 + 图标（与应用图标一致的红色「记」）
        k = winreg.CreateKeyEx(winreg.HKEY_CURRENT_USER,
                               r"Software\Classes\%s" % PROG_ID, 0, winreg.KEY_WRITE)
        winreg.SetValueEx(k, "", 0, winreg.REG_SZ, DESC)
        winreg.CloseKey(k)
        k = winreg.CreateKeyEx(winreg.HKEY_CURRENT_USER,
                               r"Software\Classes\%s\DefaultIcon" % PROG_ID,
                               0, winreg.KEY_WRITE)
        winreg.SetValueEx(k, "", 0, winreg.REG_SZ, '"%s",0' % ico)
        winreg.CloseKey(k)

        # 3) 双击打开：把文件路径 %1 作为命令行参数传给本程序
        k = winreg.CreateKeyEx(winreg.HKEY_CURRENT_USER,
                               r"Software\Classes\%s\shell\open\command" % PROG_ID,
                               0, winreg.KEY_WRITE)
        winreg.SetValueEx(k, "", 0, winreg.REG_SZ, '"%s" "%%1"' % exe)
        winreg.CloseKey(k)

        # 4) choices 中声明本程序为该类型的默认打开方式（Win10+ 用户选择页可识别）
        try:
            ck = winreg.CreateKeyEx(
                winreg.HKEY_CURRENT_USER,
                r"Software\Classes\.data\OpenWithProgids", 0, winreg.KEY_WRITE)
            winreg.SetValueEx(ck, PROG_ID, 0, winreg.REG_SZ, b"")
            winreg.CloseKey(ck)
        except Exception:
            pass
        return (True, "")
    except Exception as e:
        return (False, str(e))


def unregister():
    """卸载时移除本程序写入的文件关联（不动其它软件可能用的 .data 关联描述）。"""
    if sys.platform != "win32":
        return
    try:
        import winreg
        for sub in (r"Software\Classes\%s\shell\open\command" % PROG_ID,
                    r"Software\Classes\%s\DefaultIcon" % PROG_ID,
                    r"Software\Classes\%s" % PROG_ID):
            try:
                winreg.DeleteKey(winreg.HKEY_CURRENT_USER, sub)
            except OSError:
                pass
        # .data 关联值只有指向本 ProgID 时才删除，避免误删其它程序设置
        try:
            k = winreg.OpenKey(winreg.HKEY_CURRENT_USER, r"Software\Classes\.data",
                               0, winreg.KEY_READ | winreg.KEY_WRITE)
            val, _ = winreg.QueryValueEx(k, "")
            if val == PROG_ID:
                winreg.SetValueEx(k, "", 0, winreg.REG_SZ, "")
            winreg.CloseKey(k)
        except OSError:
            pass
    except Exception:
        pass


def vault_arg(argv=None):
    """从命令行参数中找出 .data 仓库文件路径（双击打开时由 Shell 传入）。"""
    argv = list(sys.argv[1:] if argv is None else argv)
    for a in argv:
        a = a.strip().strip('"')
        if a.lower().endswith(".data") and os.path.isfile(a):
            return os.path.abspath(a)
    return ""
