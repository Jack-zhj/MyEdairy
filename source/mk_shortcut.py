# -*- coding: utf-8 -*-
"""生成 .lnk 快捷方式：复用 shortcuts.create_shortcut（ctypes 调用 IShellLinkW）。

避免与 shortcuts.py 重复维护两套 COM 调用代码。
参数：快捷方式路径、目标 exe、[图标]、[工作目录]、[描述]
"""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
try:
    from shortcuts import create_shortcut
except Exception:
    create_shortcut = None


def make_shortcut(lnk_path, target, icon=None, workdir=None, desc=None):
    if create_shortcut is None:
        raise RuntimeError("无法加载 shortcuts 模块")
    create_shortcut(lnk_path, target, icon=icon, workdir=workdir, desc=desc)
    return True


if __name__ == "__main__":
    if len(sys.argv) < 3:
        print("用法: mk_shortcut.py <lnk路径> <目标exe> [图标] [工作目录] [描述]")
        sys.exit(1)
    a = sys.argv[1:]
    make_shortcut(a[0], a[1],
                  a[2] if len(a) > 2 else None,
                  a[3] if len(a) > 3 else None,
                  a[4] if len(a) > 4 else None)
    print("ok:", a[0])
