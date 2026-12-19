# -*- coding: utf-8 -*-
"""正文 HTML 的压缩存储。

为什么要压缩：从 Word/Excel 导入的文档，富文本 HTML 通常是正文的 10 倍左右
（每个段落/单元格都带一长串内联样式），1.2MB 的 HTML 会让目录树 JSON 涨到几 MB，
每次自动保存都要重新序列化、写盘——这是「越用越卡」的主要原因。
HTML 的重复度很高，zlib 实测能压到 1/40，而且是无损的，读取时透明还原。

存储格式：普通 HTML 原样保存；超过 HTML_PACK_LIMIT 的存成 "z1:" + base64(zlib)。
"""
import base64
import re
import zlib

MAGIC = "z1:"
HTML_PACK_LIMIT = 64 * 1024     # 64KB 以上才压，短正文压缩没意义

# Qt QTextEdit.toHtml() 会给每个段落 / 单元格塞一长串默认排版样式，
# 还会用大量只带默认字号的 <span> 包一层。它们与默认值一致，去掉后
# 纯文本、表格、标题层级完全不变，但 HTML 体积可降 4~5 倍，setHtml
# 解析与 JSON 写盘都明显变快（实测 1.28MB -> 288KB）。
_QT_JUNK_STYLE_RE = re.compile(
    r'\s*(?:margin-top|margin-bottom|margin-left|margin-right|'
    r'-qt-block-indent|text-indent|-qt-user-state)\s*:\s*[^;"]+;', re.I)
_QT_DEFAULT_SIZE_RE = re.compile(r'\s*style="\s*font-size:\s*15px;?\s*"', re.I)
_QT_EMPTY_STYLE_RE = re.compile(r'\s*style\s*=\s*"\s*"', re.I)
_QT_PLAIN_SPAN_RE = re.compile(r'<span\s*>(.*?)</span>', re.I | re.S)


def minify_qt_html(html):
    """精简 Qt 富文本 HTML 的冗余样式；非 Qt 文档或短文档原样返回。"""
    if not isinstance(html, str) or len(html) < HTML_PACK_LIMIT:
        return html
    if 'qrichtext' not in html[:800]:
        return html
    try:
        x = re.sub(r'<!DOCTYPE[^>]*>', '', html, count=1, flags=re.I)
        x = re.sub(r'<head>.*?</head>', '', x, count=1, flags=re.I | re.S)
        x = re.sub(r'</?html[^>]*>', '', x, flags=re.I)
        x = _QT_JUNK_STYLE_RE.sub('', x)
        x = _QT_DEFAULT_SIZE_RE.sub('', x)
        x = _QT_EMPTY_STYLE_RE.sub('', x)
        x = _QT_PLAIN_SPAN_RE.sub(r'\1', x)
        x = _QT_EMPTY_STYLE_RE.sub('', x)
        return x
    except Exception:
        return html


def pack(html):
    """先精简 Qt 冗余样式，再按需压缩 HTML（幂等：已压缩的原样返回）。"""
    if not isinstance(html, str) or not html:
        return html or ""
    if html.startswith(MAGIC):
        return html
    html = minify_qt_html(html)
    if len(html) < HTML_PACK_LIMIT:
        return html
    try:
        raw = html.encode("utf-8")
        return MAGIC + base64.b64encode(zlib.compress(raw, 6)).decode("ascii")
    except Exception:
        return html


def unpack(value):
    """还原 HTML（普通字符串原样返回）。"""
    if not isinstance(value, str) or not value:
        return value or ""
    if not value.startswith(MAGIC):
        return value
    try:
        return zlib.decompress(base64.b64decode(value[len(MAGIC):])).decode("utf-8")
    except Exception:
        return ""


def is_packed(value):
    return isinstance(value, str) and value.startswith(MAGIC)
