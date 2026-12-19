# -*- coding: utf-8 -*-
"""日记本 - 富文本编辑组件。

DiaryDocument  让 Qt 富文本能真正"加载"图片：正文里只存
               图片/xxx.png 这样的相对路径，由 loadResource 到
               数据目录/图片/ 里取图；同时也支持 base64(data URI)，
               所以历史上按内嵌方式导入的图片也能正常显示 / 打印 / 导出。

RichTextEdit   编辑器：接管剪贴板与拖拽里的图片，粘贴即落盘插入；
               右键菜单在图片上额外提供「另存为 / 复制 / 缩放 / 删除」。
"""
import os

from PyQt5.QtCore import QUrl
from PyQt5.QtGui import (
    QImage, QTextDocument, QTextCursor, QTextFormat, QTextOption,
)
from PyQt5.QtWidgets import QTextEdit

import image_support

# ---------------------------------------------------------------- 超长行保护
# Qt 富文本在 QTextOption.WordWrap 下对「一整行没有空格的超长串」（粘贴的
# base64、单行日志、压缩过的 JSON/JS）做断行计算是 O(n²)：10 万字符约 3 秒，
# 30 万字符约 17 秒，50 万字符近 30 秒，用户会以为程序卡死/崩溃。
# QTextOption.WrapAnywhere 允许在任意字符处换行，同样内容只要 0.2~0.4 秒。
# 为避免影响正常文档的英文单词断行观感，只在检测到超长行时才切换。
LONG_LINE_LIMIT = 4000


def _longest_line(text):
    if not text:
        return 0
    # splitlines()/max 在 C 层完成，比逐字符 Python 循环快一个数量级
    # （1.28MB 文档实测 254ms -> 约 5ms）。
    try:
        return max((len(line) for line in text.splitlines()), default=0)
    except Exception:
        return 0


def needs_anywhere_wrap(text):
    """是否包含会导致 O(n²) 布局的超长行。"""
    return isinstance(text, str) and len(text) >= LONG_LINE_LIMIT \
        and _longest_line(text) >= LONG_LINE_LIMIT


def set_smart_wrap(doc, anywhere):
    """按需切换换行模式（幂等，避免无谓的重排）。"""
    try:
        opt = doc.defaultTextOption()
        want = QTextOption.WrapAnywhere if anywhere else QTextOption.WordWrap
        if opt.wrapMode() != want:
            opt.setWrapMode(want)
            doc.setDefaultTextOption(opt)
    except Exception:
        pass


class DiaryDocument(QTextDocument):
    """带图片资源解析的富文本文档。"""

    def __init__(self, parent=None, base_dir=None):
        super().__init__(parent)
        self.set_base_dir(base_dir)

    def set_base_dir(self, base_dir):
        d = base_dir or image_support.base_dir()
        try:
            self.setBaseUrl(QUrl.fromLocalFile(os.path.join(d, "")))
        except Exception:
            pass

    def setHtml(self, text):
        set_smart_wrap(self, needs_anywhere_wrap(text))
        return super().setHtml(text)

    def setPlainText(self, text):
        set_smart_wrap(self, needs_anywhere_wrap(text))
        return super().setPlainText(text)

    def loadResource(self, rtype, url):
        if rtype == QTextDocument.ImageResource:
            try:
                cands = [url.toString()]
                if url.isLocalFile():
                    cands.append(url.toLocalFile())
                cands.append(url.toEncoded().data().decode("ascii", "ignore"))
            except Exception:
                cands = [str(url)]
            for src in cands:
                if not src:
                    continue
                try:
                    img = image_support.load_image(src)
                except Exception:
                    img = None
                if img is not None and not img.isNull():
                    return img
        return super().loadResource(rtype, url)


def image_format_at(doc, pos):
    """取某个字符位置上图片的格式；不是图片返回 None。"""
    if doc is None or pos is None:
        return None
    for p in (pos, pos - 1):
        if p < 0 or p >= doc.characterCount():
            continue
        cur = QTextCursor(doc)
        cur.setPosition(p)
        cur.setPosition(p + 1, QTextCursor.KeepAnchor)
        fmt = cur.charFormat()
        try:
            if fmt.objectType() == QTextFormat.ImageObject:
                return fmt.toImageFormat(), p
        except Exception:
            continue
    return None, -1


class RichTextEdit(QTextEdit):
    """正文编辑器：支持粘贴 / 拖入图片文件，右键图片菜单。"""

    def __init__(self, parent=None, base_dir=None):
        super().__init__(parent)
        self.setDocument(DiaryDocument(self, base_dir))
        self.image_paster = None            # callable(QImage) -> bool
        self.image_files_handler = None      # callable([path]) -> int
        self.menu_hook = None                # callable(menu, cursor)
        self.setAcceptDrops(True)

    def setHtml(self, text):
        # 必须在 super() **之前** 设置换行模式：布局发生在 setHtml 内部，
        # 之后设置已经来不及了（超长行会先卡住几十秒）。
        smart = needs_anywhere_wrap(text)
        set_smart_wrap(self.document(), smart)
        super().setHtml(text)
        # setHtml 会重建文档内容，再确认一次，避免 QTextEdit 覆写 option
        if smart:
            set_smart_wrap(self.document(), True)

    def setPlainText(self, text):
        smart = needs_anywhere_wrap(text)
        set_smart_wrap(self.document(), smart)
        super().setPlainText(text)
        if smart:
            set_smart_wrap(self.document(), True)

    # ---------- 剪贴板 / 拖拽 ----------
    def _url_paths(self, source):
        paths = []
        try:
            if source.hasUrls():
                for u in source.urls():
                    if u.isLocalFile():
                        p = u.toLocalFile()
                        if image_support.is_image_file(p):
                            paths.append(p)
        except Exception:
            pass
        return paths

    def canInsertFromMimeData(self, source):
        if self._url_paths(source):
            return True
        if source.hasImage() and not self._has_text(source):
            return True
        return super().canInsertFromMimeData(source)

    @staticmethod
    def _has_text(source):
        try:
            return bool(source.hasText() and (source.text() or "").strip())
        except Exception:
            return False

    def insertFromMimeData(self, source):
        # 1) 剪贴板 / 拖拽里是图片文件（资源管理器复制、拖入）
        paths = self._url_paths(source)
        if paths and self.image_files_handler:
            if self.image_files_handler(paths):
                return
        # 2) 剪贴板里是位图（截图、网页里复制的图片）—— 只有纯图片时才接管，
        #    避免把「带格式的富文本」误当成图片粘贴
        if source.hasImage() and self.image_paster and not self._has_text(source):
            try:
                img = QImage(source.imageData())
            except Exception:
                img = QImage()
            if not img.isNull() and self.image_paster(img):
                return
        super().insertFromMimeData(source)

    # ---------- 右键菜单 ----------
    def contextMenuEvent(self, ev):
        menu = self.createStandardContextMenu()
        if self.menu_hook:
            try:
                cur = self.cursorForPosition(ev.pos())
                self.menu_hook(menu, cur)
            except Exception:
                pass
        menu.exec_(ev.globalPos())
