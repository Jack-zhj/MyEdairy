# -*- coding: utf-8 -*-
"""流式处理基础设施（记事本）。

目的：导入（含 PDF 识别）、导出、打印大文件时，不再「一次性把整个文件
读进内存 + 一次性生成超大字符串 + UI 线程长时间无响应」。

提供的能力：
  * 分块读写：iter_chunks / stream_copy / stream_b64_chunks / write_text_stream
  * 进度驱动：StreamTask —— 每个分块/每页之间把控制权交还 Qt 事件循环，
    显示可取消的进度框，界面始终保持响应（不会出现「未响应/假死」）
  * 富文本保护：split_html_chunks / clamp_html / stream_embed_images

设计约定：所有新增参数都是可选的。不传 progress/task 时行为与旧版一致
（同步全速执行），因此既有测试、独立调用与打包自检完全兼容。
"""
import os
import re
import base64
import mimetypes

CHUNK = 1 << 20                       # 1 MiB：文件分块大小
STREAM_LIMIT = 4 * 1024 * 1024       # 原始文件超过 4MB 走流式外置（不进 JSON）
TEXT_PREVIEW_LIMIT = 1024 * 1024     # 超大纯文本只把前 1MB 放进界面
HTML_LIMIT = 512 * 1024              # 单篇正文 HTML 上限（超出截断显示）
HTML_CHUNK = 64 * 1024               # 富文本分块大小
SEG_SIZE = 1 << 20                   # 加密导出分段大小


class StreamCancelled(Exception):
    """用户在进度框里点了「取消」。"""


class StreamTask(object):
    """流式任务上下文：分块之间 processEvents，界面保持响应、可取消。

    total=0 表示不确定进度（只显示滚动条与文字），适合「文件数 + PDF 页数」
    混合推进的场景。离屏测试环境自动不弹框，只让出事件循环。
    """

    def __init__(self, parent=None, title="处理中", total=0, label="", ui=None):
        self.total = int(total or 0)
        self.determinate = self.total > 0
        self.done = 0
        self.cancelled = False
        self._dlg = None
        self._app = None
        try:
            from PyQt5.QtWidgets import QApplication
            self._app = QApplication.instance()
        except Exception:
            pass
        if ui is None:
            ui = (self._app is not None and parent is not None
                  and os.environ.get("QT_QPA_PLATFORM") != "offscreen")
        if ui:
            try:
                from PyQt5.QtWidgets import QProgressDialog
                from PyQt5.QtCore import Qt
                d = QProgressDialog(label or title, "取消", 0,
                                    self.total if self.determinate else 0, parent)
                d.setWindowTitle(title)
                d.setWindowModality(Qt.WindowModal)
                d.setMinimumDuration(0)
                if self.determinate:
                    d.setValue(0)
                d.show()
                self._dlg = d
                self._pump()
            except Exception:
                self._dlg = None

    def _pump(self):
        if self._app is not None:
            try:
                self._app.processEvents()
            except Exception:
                pass

    def tick(self, step=1, label=None):
        """推进一小步并让 UI 保持响应；被取消则抛 StreamCancelled。"""
        if self.determinate and step:
            self.done += step
        if self._dlg is not None:
            try:
                if self.determinate:
                    self._dlg.setValue(min(self.done, self.total))
                if label:
                    self._dlg.setLabelText(label)
                if self._dlg.wasCanceled():
                    self.cancelled = True
            except Exception:
                pass
        self._pump()
        if self.cancelled:
            raise StreamCancelled()
        return self

    def finish(self):
        if self._dlg is not None:
            try:
                self._dlg.close()
                self._dlg.deleteLater()
            except Exception:
                pass
            self._dlg = None

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        self.finish()
        return False


# ---------------- 分块读写 ----------------

def file_size(path):
    try:
        return os.path.getsize(path)
    except OSError:
        return 0


def iter_chunks(path, chunk=CHUNK, limit=None):
    """分块读文件（生成器）。limit 可限制最多读取的字节数。"""
    read = 0
    with open(path, "rb") as f:
        while True:
            n = chunk
            if limit is not None:
                n = min(n, limit - read)
                if n <= 0:
                    break
            b = f.read(n)
            if not b:
                break
            read += len(b)
            yield b
            if limit is not None and read >= limit:
                break


def stream_copy(src, dst, task=None, label="已复制"):
    """分块复制文件（临时文件 + 原子替换），返回字节数。"""
    tmp = dst + ".tmp"
    total = 0
    try:
        with open(src, "rb") as fi, open(tmp, "wb") as fo:
            while True:
                b = fi.read(CHUNK)
                if not b:
                    break
                fo.write(b)
                total += len(b)
                if task:
                    task.tick(0, "%s %.1f MB" % (label, total / 1048576.0))
            fo.flush()
            os.fsync(fo.fileno())
        os.replace(tmp, dst)
    except Exception:
        try:
            if os.path.exists(tmp):
                os.remove(tmp)
        except Exception:
            pass
        raise
    return total


def stream_b64_chunks(path, chunk=768 * 1024):
    """分块 base64 编码（生成器）。

    每块读取长度取 3 的倍数，保证相邻块拼接后仍是合法 base64；
    只有最后一块可能不是 3 的倍数（它在末尾，无需对齐）。
    """
    unit = (chunk // 3) * 3
    with open(path, "rb") as f:
        while True:
            b = f.read(unit)
            if not b:
                break
            yield base64.b64encode(b).decode("ascii")


def write_text_stream(path, text_or_iter, task=None, label="已写入"):
    """分块写文本（可传字符串或字符串生成器），临时文件 + 原子替换。"""
    tmp = path + ".tmp"
    total = 0
    if isinstance(text_or_iter, str):
        it = (text_or_iter[i:i + CHUNK]
              for i in range(0, len(text_or_iter), CHUNK))
    else:
        it = text_or_iter
    try:
        with open(tmp, "w", encoding="utf-8") as f:
            for s in it:
                f.write(s)
                total += len(s)
                if task:
                    task.tick(0, "%s %.1f MB" % (label, total / 1048576.0))
            f.flush()
            os.fsync(f.fileno())
        os.replace(tmp, path)
    except Exception:
        try:
            if os.path.exists(tmp):
                os.remove(tmp)
        except Exception:
            pass
        raise
    return total


# ---------------- 富文本 ----------------

_BLOCK_END = re.compile(
    r"</(?:p|div|table|h[1-6]|li|tr|pre|blockquote|ul|ol|section)\s*>", re.I)
_IMG_SRC_RE = re.compile(
    r'(<img\b[^>]*?\bsrc\s*=\s*["\'])([^"\']+)(["\'])', re.I)


def split_html_chunks(html, size=HTML_CHUNK):
    """按块级标签边界切 HTML，避免从标签或文字中间截断。"""
    if not html:
        return []
    out, pos, n = [], 0, len(html)
    while pos < n:
        end = min(n, pos + size)
        if end < n:
            window = html[pos:end]
            last = None
            for m in _BLOCK_END.finditer(window):
                last = m
            if last and last.end() > size // 2:
                end = pos + last.end()
            else:
                gt = html.rfind(">", pos, end)
                if gt > pos + size // 2:
                    end = gt + 1
        out.append(html[pos:end])
        pos = end
    return out


def clamp_html(html, limit=HTML_LIMIT):
    """超大正文 HTML 截断到 limit 内（块边界）并追加提示。

    完整原文件仍保存在「原文件」目录，用户可右键导出原始文件。
    返回 (html, truncated)。
    """
    if not html or len(html) <= limit:
        return html, False
    kept, size = [], 0
    for c in split_html_chunks(html, max(4096, limit // 4)):
        if size + len(c) > limit:
            break
        kept.append(c)
        size += len(c)
    tip = ('<p style="color:#a89f92;">（内容较大，为保证界面流畅仅显示前约 '
           '%.0f KB；完整文件已保存在「原文件」目录，可右键导出原始文件。）</p>'
           % (size / 1024.0))
    return "".join(kept) + tip, True


def stream_embed_images(html, resolver, out, task=None):
    """流式把 HTML 里的图片引用替换为 base64 data URI 并写入 out。

    图片分块读取/编码，不生成整份内嵌大字符串；导出的 HTML 仍是单文件。
    """
    pos = 0
    for m in _IMG_SRC_RE.finditer(html):
        out.write(html[pos:m.start()])
        src = m.group(2)
        if src.startswith("data:") or resolver is None:
            out.write(m.group(0))
        else:
            try:
                p = resolver(src)
            except Exception:
                p = None
            if p and os.path.isfile(p):
                mime = mimetypes.guess_type(p)[0] or "image/png"
                out.write(m.group(1) + "data:%s;base64," % mime)
                for b in stream_b64_chunks(p):
                    out.write(b)
                    if task:
                        task.tick(0, "内嵌图片中…")
                out.write(m.group(3))
            else:
                out.write(m.group(0))
        pos = m.end()
    out.write(html[pos:])
