# -*- coding: utf-8 -*-
"""快捷方式工具（纯 ctypes 调用 IShellLink，不依赖 Qt 与第三方库）。

为什么不用 NSIS 的 CreateShortCut / WScript.Shell：
本机环境下两者写出的 .lnk 中文路径会乱码，改用 IShellLinkW 直接落盘才可靠。
"""
import ctypes
import os
from ctypes import wintypes as w

CLSCTX_INPROC_SERVER = 0x1
CSIDL_DESKTOPDIRECTORY = 0x0010
CSIDL_PROGRAMS = 0x0002


class _GUID(ctypes.Structure):
    _fields_ = [("Data1", ctypes.c_ulong), ("Data2", ctypes.c_ushort),
                ("Data3", ctypes.c_ushort), ("Data4", ctypes.c_ubyte * 8)]


_CLSID_ShellLink = _GUID(0x00021401, 0, 0, (0xC0, 0, 0, 0, 0, 0, 0, 0x46))
_IID_IShellLinkW = _GUID(0x000214F9, 0, 0, (0xC0, 0, 0, 0, 0, 0, 0, 0x46))
_IID_IPersistFile = _GUID(0x0000010B, 0, 0, (0xC0, 0, 0, 0, 0, 0, 0, 0x46))


def _vfn(ptr, index, restype, argtypes):
    vtbl = ctypes.cast(ptr, ctypes.POINTER(ctypes.POINTER(ctypes.c_void_p)))[0]
    proto = ctypes.WINFUNCTYPE(restype, ctypes.c_void_p, *argtypes)
    return proto(vtbl[index])


def _known_folder(csidl):
    """取系统文件夹路径；SHGetFolderPathW 失败（HRESULT != 0）返回空串。"""
    buf = ctypes.create_unicode_buffer(512)
    hr = ctypes.windll.shell32.SHGetFolderPathW(None, csidl, None, 0, buf)
    return buf.value if hr == 0 else ""


def create_shortcut(lnk_path, target, icon=None, workdir=None, desc=None):
    """在 lnk_path 写入指向 target 的快捷方式。"""
    ole32 = ctypes.windll.ole32
    ole32.CoInitialize(None)
    link = ctypes.c_void_p()
    hr = ole32.CoCreateInstance(ctypes.byref(_CLSID_ShellLink), None,
                                CLSCTX_INPROC_SERVER,
                                ctypes.byref(_IID_IShellLinkW),
                                ctypes.byref(link))
    if hr != 0 or not link:
        raise OSError("CoCreateInstance 失败 0x%08x" % (hr & 0xFFFFFFFF))
    try:
        # IShellLinkW: 7=SetDescription 9=SetWorkingDirectory
        #              17=SetIconLocation 20=SetPath
        _vfn(link, 20, ctypes.c_long, [w.LPCWSTR])(link, ctypes.c_wchar_p(target))
        if icon:
            _vfn(link, 17, ctypes.c_long, [w.LPCWSTR, ctypes.c_int])(
                link, ctypes.c_wchar_p(icon), 0)
        if workdir:
            _vfn(link, 9, ctypes.c_long, [w.LPCWSTR])(link, ctypes.c_wchar_p(workdir))
        if desc:
            _vfn(link, 7, ctypes.c_long, [w.LPCWSTR])(link, ctypes.c_wchar_p(desc))

        persist = ctypes.c_void_p()
        hr = _vfn(link, 0, ctypes.c_long,
                  [ctypes.POINTER(_GUID), ctypes.POINTER(ctypes.c_void_p)])(
            link, ctypes.byref(_IID_IPersistFile), ctypes.byref(persist))
        if hr != 0:
            raise OSError("QueryInterface 失败 0x%08x" % (hr & 0xFFFFFFFF))
        try:
            d = os.path.dirname(lnk_path)
            if d and not os.path.isdir(d):
                os.makedirs(d, exist_ok=True)
            # IPersistFile: 6 = Save
            hr = _vfn(persist, 6, ctypes.c_long, [w.LPCWSTR, w.BOOL])(
                persist, ctypes.c_wchar_p(lnk_path), True)
            if hr != 0:
                raise OSError("Save 失败 0x%08x" % (hr & 0xFFFFFFFF))
        finally:
            _vfn(persist, 2, ctypes.c_ulong, [])(persist)
    finally:
        _vfn(link, 2, ctypes.c_ulong, [])(link)


def ensure_shortcuts(app_name, exe_path, icon=None, desktop=True, start_menu=True):
    """创建/刷新桌面与开始菜单快捷方式，返回写入的路径列表。"""
    icon = icon or exe_path
    workdir = os.path.dirname(exe_path)
    done = []
    if desktop:
        desk = _known_folder(CSIDL_DESKTOPDIRECTORY)
        if desk:
            p = os.path.join(desk, app_name + ".lnk")
            create_shortcut(p, exe_path, icon, workdir, app_name)
            done.append(p)
    if start_menu:
        prog = _known_folder(CSIDL_PROGRAMS)
        if prog:
            group = os.path.join(prog, app_name)
            p = os.path.join(group, app_name + ".lnk")
            create_shortcut(p, exe_path, icon, workdir, app_name)
            done.append(p)
    return done


if __name__ == "__main__":
    import sys
    name = sys.argv[1] if len(sys.argv) > 1 else "记事本"
    exe = sys.argv[2] if len(sys.argv) > 2 else sys.argv[0]
    for p in ensure_shortcuts(name, exe):
        print("ok:", p)
