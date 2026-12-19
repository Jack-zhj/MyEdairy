# -*- coding: utf-8 -*-
"""日记本 - 文档模块：导入 / 展示 / 编辑 / 保存 / 导出各类文件。

支持格式：
  文本  txt md log csv json xml ini py js ...
  网页  html htm
  文档  docx（python-docx）
  表格  xlsx xlsm（openpyxl）
  PDF   pdf（版面/表格还原 + 扫描件 Tesseract OCR 只读展示）
  图片  png/jpg/gif/bmp/webp/svg ...（Qt 原生，嵌入 base64 展示）

数据独立存放于 文档数据.json，与日记数据隔离。
"""
import os, re, json, html as htmlmod, base64, time, mimetypes, secrets, shutil, io, hashlib

try:
    import html_store
except Exception:                       # 没有压缩模块时退化为原样读写
    class _NoPack(object):
        @staticmethod
        def pack(v): return v or ""
        @staticmethod
        def unpack(v): return v or ""
    html_store = _NoPack()

from PyQt5.QtCore import Qt, QSize, QTimer, QEvent
from PyQt5.QtGui import QFont, QTextDocument, QTextFormat
from PyQt5.QtWidgets import (
    QDialog, QWidget, QVBoxLayout, QHBoxLayout, QLabel, QPushButton,
    QLineEdit, QTextEdit, QListWidget, QListWidgetItem, QFileDialog,
    QMessageBox, QAbstractItemView, QComboBox, QApplication,
)

try:
    from docx import Document as DocxDocument
except Exception:
    DocxDocument = None
try:
    from openpyxl import load_workbook as xlsx_load
    from openpyxl import Workbook as XlsxWorkbook
except Exception:
    xlsx_load = XlsxWorkbook = None
try:
    from PyPDF2 import PdfReader
except Exception:
    PdfReader = None

# PDF 增强解析：版面 / 表格还原 + 扫描件 OCR（模块不可用时自动退回 PyPDF2）
try:
    import pdf_support
except Exception:
    pdf_support = None


DOC_STYLE = """
/* 全界面统一：微软雅黑 12 号（16px）+ 中等字重，仅标题保留放大层级 */
QWidget{font-family:'Microsoft YaHei',sans-serif;font-size:16px;font-weight:500;color:#3a332e;}
QDialog{background:#f6f3ee;}
#dRoot{background:#fffdf9;border:1px solid #e9e2d8;border-radius:12px;}
#dSide{background:#fbf8f3;border-right:1px solid #e9e2d8;}
#dBrand{font-size:22px;font-weight:600;color:#3a332e;}
#dSub{font-size:16px;color:#928780;}
#dHead{font-size:16px;color:#928780;}
QLineEdit#dSearch{padding:7px 10px;border:1px solid #e9e2d8;border-radius:8px;background:#fff;}
QLineEdit#dSearch:focus{border-color:#b4704a;}
QListWidget#dList{border:none;background:transparent;}
QListWidget#dList::item{border-radius:8px;padding:6px;}
QListWidget#dList::item:selected{background:#f6e9dd;color:#3a332e;}
#dItemName{font-size:16px;color:#3a332e;}
#dItemMeta{font-size:16px;color:#928780;}
QPushButton#dTool{border:1px solid #e9e2d8;background:#fff;border-radius:7px;
    padding:6px 12px;font-weight:600;}
QPushButton#dTool:hover{border-color:#b4704a;color:#b4704a;}
QPushButton#dDanger:hover{border-color:#c0504d;color:#c0504d;}
QPushButton#dPrimary{border:none;background:#b4704a;color:#fff;border-radius:7px;
    padding:7px 14px;font-weight:600;}
QPushButton#dPrimary:hover{background:#a3623f;}
QLineEdit#dTitle{border:none;border-bottom:1px solid #e9e2d8;background:transparent;
    font-size:22px;font-weight:600;padding:5px 0 10px;}
QLineEdit#dTitle:focus{border-bottom-color:#b4704a;}
QTextEdit#dContent{border:1px solid #e9e2d8;border-radius:8px;background:#fff;
    padding:8px;font-size:16px;line-height:170%;}
#dFoot{font-size:16px;color:#928780;}
QScrollBar:vertical{width:8px;background:transparent;}
QScrollBar::handle:vertical{background:#dcd4c9;border-radius:4px;}
"""


def atomic_write_json(path, obj):
    """原子写入：先写临时文件再替换，避免写入中断导致数据损坏。"""
    tmp = path + ".tmp"
    with open(tmp, "w", encoding="utf-8") as f:
        json.dump(obj, f, ensure_ascii=False, indent=2)
        f.flush()
        os.fsync(f.fileno())
    os.replace(tmp, path)


def _read_text_bytes(raw):
    for enc in ("utf-8-sig", "utf-8", "gb18030", "gbk", "utf-16", "latin-1"):
        try:
            return raw.decode(enc)
        except Exception:
            continue
    return raw.decode("utf-8", "replace")


_DOC_HEADING_RE = None   # 惰性编译：Word 标题样式名 → HTML 标题级别


def _img_support():
    """惰性获取图片支持模块（独立使用 docs_module 时可能没有 Qt）。"""
    try:
        import image_support
        return image_support
    except Exception:
        return None


# ---------------------------------------------------------------- 内嵌图片提取
# 导入 HTML / Markdown / DOCX 等「文件里内嵌图片」的文档时，把 data URI、
# 文件内相对/绝对路径、Word 媒体文件全部落盘到 图片/，正文只保留
# 「图片/xxx.png」相对路径。这样：
#   * 正文 HTML 不会因数 MB base64 超过 512KB 上限被截断（图片不再缺失）；
#   * 源文件删除/换目录后图片仍在加密仓库里；
#   * 预览、编辑、导出、打印走同一套图片解析逻辑。
_MIME_IMG_EXT = {
    "image/png": ".png", "image/jpeg": ".jpg", "image/jpg": ".jpg",
    "image/gif": ".gif", "image/bmp": ".bmp", "image/webp": ".webp",
    "image/tiff": ".tif", "image/tif": ".tif", "image/x-icon": ".ico",
    "image/vnd.microsoft.icon": ".ico", "image/svg+xml": ".svg",
}
_IMG_REMOTE_PREFIX = ("http://", "https://", "//", "cid:", "about:", "javascript:")


def _local_image_path(src, base_dir):
    """把文档里的本地图片引用解析成磁盘路径；相对路径相对源文件所在目录。"""
    s = htmlmod.unescape(str(src or "")).strip().strip('"\'')
    if not s:
        return ""
    variants = [s]
    try:
        from urllib.parse import unquote
        if "%" in s:
            variants.append(unquote(s))
    except Exception:
        pass
    for v in variants:
        low = v.lower()
        if low.startswith(("data:",) + _IMG_REMOTE_PREFIX):
            continue
        q = v
        if q.lower().startswith("file:"):
            try:
                from PyQt5.QtCore import QUrl
                q = QUrl(q).toLocalFile() or q[5:].lstrip("/")
            except Exception:
                q = q[5:].lstrip("/")
        q = re.split(r'[?#]', q, 1)[0].replace("\\", os.sep)
        cands = []
        if os.path.isabs(q):
            cands.append(q)
        else:
            if base_dir:
                cands.append(os.path.join(base_dir, q))
            cands.append(os.path.join(os.getcwd(), q))
        for c in cands:
            try:
                if c and os.path.isfile(c):
                    return os.path.abspath(c)
            except Exception:
                continue
    return ""


def _import_embedded_src(src, base_dir, cache, IS=None, only_data=False):
    """把图片引用（data URI / 本地文件）存进 图片/，返回相对路径；失败返回 ""。"""
    IS = IS or _img_support()
    if IS is None:
        return ""
    s = str(src or "").strip()
    if not s:
        return ""
    if s in cache:
        return cache[s]
    rel = ""
    low = s.lower()
    try:
        if low.startswith("data:"):
            mime, raw = IS.decode_data_uri(s)
            if raw:
                mime = (mime or "").lower()
                if mime.startswith("image/") or not mime:
                    saved = IS.save_image_bytes(raw, _MIME_IMG_EXT.get(mime, ""), mime)
                    if saved:
                        rel = IS.rel_path(saved)
        elif not only_data and not low.startswith(_IMG_REMOTE_PREFIX):
            p = _local_image_path(s, base_dir)
            if p:
                saved = IS.import_file(p)
                if saved:
                    rel = IS.rel_path(saved)
    except Exception:
        rel = ""
    cache[s] = rel
    return rel


_HTML_IMG_TAG_RE = re.compile(r'<img\b[^>]*>', re.I)
_HTML_IMG_SRC_Q_RE = re.compile(r'(\bsrc\s*=\s*)(["\'])(.*?)\2', re.I | re.S)
_HTML_IMG_SRC_UQ_RE = re.compile(r'(\bsrc\s*=\s*)(?!["\'])([^\s>]+)', re.I)


def _rewrite_img_tag(tag, base_dir, cache, IS, only_data=False):
    done = [False]

    def _fix_q(m):
        rel = _import_embedded_src(m.group(3), base_dir, cache, IS, only_data)
        if not rel:
            return m.group(0)
        done[0] = True
        return m.group(1) + m.group(2) + rel + m.group(2)

    new = _HTML_IMG_SRC_Q_RE.sub(_fix_q, tag, count=1)

    if not done[0]:
        def _fix_uq(m):
            rel = _import_embedded_src(m.group(2), base_dir, cache, IS, only_data)
            if not rel:
                return m.group(0)
            return m.group(1) + '"' + rel + '"'

        new = _HTML_IMG_SRC_UQ_RE.sub(_fix_uq, new, count=1)
    return new


def _rewrite_html_embedded_images(html_text, base_dir, cache=None, IS=None, only_data=False):
    """HTML 里的 <img src> 与 CSS url(data:image/...) 落盘并改写为 图片/xxx。

    only_data=True 时只处理 data:image（用于修复已存储正文，避免把已有的
    图片/xxx 相对路径再次复制一份）。
    """
    if not html_text:
        return html_text
    IS = IS or _img_support()
    if IS is None:
        return html_text
    cache = {} if cache is None else cache
    out = _HTML_IMG_TAG_RE.sub(
        lambda m: _rewrite_img_tag(m.group(0), base_dir, cache, IS, only_data), html_text)

    def _fix_css(m):
        quote, src = m.group(1) or "", m.group(2)
        rel = _import_embedded_src(src, base_dir, cache, IS, only_data)
        if not rel:
            return m.group(0)
        return "url(%s%s%s)" % (quote, rel, quote)

    out = re.sub(r'url\(\s*(["\']?)(data:image/[^)"\']+)\1\s*\)', _fix_css, out, flags=re.I)
    return out


_MD_IMG_FULL_RE = re.compile(
    r'!\[([^\]]*)\]\(\s*(?:<([^>\n]+)>|([^)\s]+))(\s+(?:"[^"]*"|\'[^\']*\'))?\s*\)')


def _rewrite_markdown_embedded_images(md_text, base_dir, cache=None, IS=None):
    """Markdown 里 ![alt](src) 与内嵌 <img> 的图片落盘并改写为 ![](图片/xxx)。"""
    if not md_text:
        return md_text
    IS = IS or _img_support()
    if IS is None:
        return md_text
    cache = {} if cache is None else cache
    out = _rewrite_html_embedded_images(md_text, base_dir, cache, IS)

    def rep(m):
        alt, src = m.group(1), (m.group(2) or m.group(3) or "")
        title = m.group(4) or ""
        rel = _import_embedded_src(src, base_dir, cache, IS)
        if not rel:
            return m.group(0)
        return "![%s](%s%s)" % (alt, rel, title)

    return _MD_IMG_FULL_RE.sub(rep, out)


# ---------------------------------------------------------------- DOCX 解析
_W_NS = "{http://schemas.openxmlformats.org/wordprocessingml/2006/main}"
_A_NS = "{http://schemas.openxmlformats.org/drawingml/2006/main}"
_R_NS = "{http://schemas.openxmlformats.org/officeDocument/2006/relationships}"
_MC_NS = "{http://schemas.openxmlformats.org/markup-compatibility/2006}"
_V_NS = "{urn:schemas-microsoft-com:vml}"


def _docx_rids(el):
    """取一个 drawing/pict 元素里引用的全部图片关系 id。"""
    rids = []
    try:
        for node in el.iter():
            tag = node.tag
            rid = ""
            if tag == _A_NS + "blip":
                rid = node.get(_R_NS + "embed") or node.get(_R_NS + "link") or ""
            elif tag == _V_NS + "imagedata":
                rid = node.get(_R_NS + "id") or node.get(_R_NS + "embed") or ""
            if rid and rid not in rids:
                rids.append(rid)
    except Exception:
        pass
    return rids


def _docx_image_html(part, rid, image_dir, cache, IS):
    """把 Word 关系里的图片字节存进 图片/，返回 <img> 片段（失败返回 ""）。"""
    if rid in cache:
        return cache[rid]
    html = ""
    try:
        rel = part.related_parts.get(rid)
        blob = getattr(rel, "blob", None) if rel is not None else None
        if blob and IS is not None:
            pn = str(getattr(rel, "partname", "") or "")
            ext = os.path.splitext(pn)[1].lower()
            saved = IS.save_image_bytes(blob, ext)
            if saved:
                rpath = IS.rel_path(saved)
                try:
                    w, h = IS.image_size(saved)
                    nw, nh = IS.fit_size(w, h, IS.MAX_INSERT_WIDTH)
                except Exception:
                    nw = nh = 0
                if nw:
                    html = '<img src="%s" width="%d" height="%d" />' % (rpath, nw, nh)
                else:
                    html = '<img src="%s" />' % rpath
    except Exception:
        html = ""
    cache[rid] = html
    return html


def _docx_xml_to_html(el, part, image_dir, cache, IS):
    """按 XML 顺序把 Word 段落/单元格转成 HTML，保留文字、换行与内嵌图片位置。"""
    out = []

    def walk(node):
        for ch in list(node):
            tag = ch.tag
            if not isinstance(tag, str):
                continue
            if tag == _MC_NS + "AlternateContent":
                # 同一图片在 Choice 与 Fallback 里各有一份，只取 Choice 防止重复
                choice = ch.find(_MC_NS + "Choice")
                if choice is not None:
                    walk(choice)
                continue
            if tag == _W_NS + "t":
                if ch.text:
                    out.append(htmlmod.escape(ch.text))
            elif tag == _W_NS + "tab":
                out.append("&emsp;")
            elif tag in (_W_NS + "br", _W_NS + "cr"):
                out.append("<br>")
            elif tag == _W_NS + "noBreakHyphen":
                out.append("-")
            elif tag in (_W_NS + "drawing", _W_NS + "pict", _W_NS + "object"):
                for rid in _docx_rids(ch):
                    img = _docx_image_html(part, rid, image_dir, cache, IS) if image_dir else ""
                    if img:
                        out.append(img)
                # 文本框内容（drawing 内嵌 w:txbxContent）
                for sub in ch.iter():
                    if isinstance(sub.tag, str) and sub.tag.endswith("}txbxContent"):
                        walk(sub)
                continue
            elif tag in (_W_NS + "pPr", _W_NS + "rPr", _W_NS + "tblPr",
                         _W_NS + "trPr", _W_NS + "tcPr", _W_NS + "sectPr",
                         _W_NS + "instrText", _W_NS + "delText"):
                continue
            else:
                walk(ch)

    walk(el)
    return "".join(out)


def _docx_paragraph_html(p, part, image_dir, cache, IS):
    try:
        return _docx_xml_to_html(p._p, part, image_dir, cache, IS)
    except Exception:
        return htmlmod.escape(p.text or "")


def _cell_html(cell, part=None, image_dir=None, cache=None, IS=None):
    """表格单元格 → HTML：保留段落数（多段用 <br> 分隔）与内嵌图片。"""
    paras = []
    if part is not None and image_dir and IS is not None:
        for p in cell.paragraphs:
            h = _docx_paragraph_html(p, part, image_dir, cache, IS)
            plain = re.sub(r'<[^>]+>', '', h).replace("&nbsp;", "").strip()
            if plain or "<img" in h:
                paras.append(h)
    else:
        paras = [htmlmod.escape(p.text.strip()) for p in cell.paragraphs if p.text.strip()]
    inner = "<br>".join(paras)
    # 嵌套表格：把嵌套内容按行拼接为文本，避免完全丢失
    for t in cell.tables:
        for row in t.rows:
            line = " | ".join(c.text.strip() for c in row.cells)
            if line:
                inner += ("<br>" if inner else "") + htmlmod.escape(line)
    return inner or "&nbsp;"


def _docx_to_html(path, progress=None, image_dir=None):
    """docx → HTML：按文档真实顺序输出段落 / 标题 / 表格 / 内嵌图片。

    旧实现先遍历 doc.paragraphs 再遍历 doc.tables，表格全部被挪到文档末尾，
    段落与表格的相对位置丢失；这里用 iter_inner_content（python-docx 1.1+）
    按 body 顺序混合迭代，表格位置与 Word 原文一致，表格内容完整保留。
    传入 image_dir 时，Word 内嵌图片（word/media/*）全部落盘到 图片/，
    正文改写为相对路径引用。
    """
    doc = DocxDocument(path)
    part = doc.part
    IS = _img_support() if image_dir else None
    use_img = bool(image_dir) and IS is not None
    img_cache = {}
    global _DOC_HEADING_RE
    if _DOC_HEADING_RE is None:
        _DOC_HEADING_RE = re.compile(r"[Hh]eading (\d)")
    parts, n = [], 0
    for item in doc.iter_inner_content():
        n += 1
        if progress and n % 100 == 0:
            progress.tick(0, "解析 Word 内容 %d 项" % n)
        kind = type(item).__name__
        if kind == "Table":
            parts.append("<table border='1' cellpadding='5' cellspacing='0'>")
            for row in item.rows:
                parts.append("<tr>" + "".join(
                    "<td>%s</td>" % _cell_html(
                        c, part if use_img else None,
                        image_dir if use_img else None, img_cache, IS)
                    for c in row.cells) + "</tr>")
            parts.append("</table>")
            continue
        # Paragraph
        text = item.text.strip()
        if use_img:
            inner = _docx_paragraph_html(item, part, image_dir, img_cache, IS)
            if not text and "<img" not in inner:
                continue
        else:
            if not text:
                continue
            inner = htmlmod.escape(text)
        m = _DOC_HEADING_RE.match(item.style.name or "") if item.style else None
        if m and text:
            level = min(max(int(m.group(1)), 1), 4) + 1   # Heading1 → h2，避免 h1 过大
            parts.append("<h%d>%s</h%d>" % (level, inner, level))
        else:
            parts.append("<p>%s</p>" % inner)
    return "".join(parts) or "<p>（空文档）</p>"


def _doc_to_docx(src):
    """旧版 .doc → .docx：调用系统 Word COM（PowerShell）转换。

    返回临时 .docx 路径；本机未安装 Word / 转换失败时返回 None。
    """
    if os.name != "nt":
        return None
    import subprocess, tempfile
    out_dir = tempfile.mkdtemp(prefix="docconv_")
    dst = os.path.join(out_dir, os.path.splitext(os.path.basename(src))[0] + ".docx")
    ps = (
        "$ErrorActionPreference='Stop';"
        "$w=New-Object -ComObject Word.Application;$w.Visible=$false;"
        "$d=$w.Documents.Open('{src}',ConfirmConversions:$false,ReadOnly:$true);"
        "$d.SaveAs2('{dst}',16);$d.Close($false);$w.Quit();"
    ).format(src=src.replace("'", "''"), dst=dst.replace("'", "''"))
    try:
        subprocess.run(
            ["powershell", "-NoProfile", "-ExecutionPolicy", "Bypass",
             "-NonInteractive", "-Command", ps],
            timeout=90, capture_output=True, creationflags=0x08000000)  # CREATE_NO_WINDOW
        if os.path.isfile(dst) and os.path.getsize(dst) > 0:
            return dst
    except Exception:
        pass
    return None


def parse_file(path, image_dir=None, progress=None):
    """把文件解析为 dict：{title, content, content_html, orig_b64, readonly}

    image_dir：PDF 扫描页/内嵌图片的外置目录（一般是 数据目录/图片/）。
    传入时图片落盘、正文只存「图片/xxx」相对路径；不传则兼容旧行为（base64）。
    progress：可选 StreamTask —— PDF 逐页 / 长文档分块之间让出 UI 事件循环，
    避免大文件导入时界面假死；不传时与旧版同步行为完全一致。

    流式策略：原始文件超过 stream_support.STREAM_LIMIT 时，绝不 f.read()
    整份文件、绝不 base64 内嵌进 JSON；只读前 1MB 生成界面预览，完整文件
    由调用方用 stream_copy 分块保存到「原文件」目录。
    """
    import stream_support as SS
    ext = os.path.splitext(path)[1].lower()
    name = os.path.basename(path)
    title = os.path.splitext(name)[0]
    size = SS.file_size(path)
    big = size > SS.STREAM_LIMIT
    if big:
        # 分块读取前 1MB 作为界面预览内容；完整原文件不进内存
        raw = b"".join(SS.iter_chunks(path, limit=SS.TEXT_PREVIEW_LIMIT))
        orig_b64 = ""
    else:
        with open(path, "rb") as f:
            raw = f.read()
        orig_b64 = base64.b64encode(raw).decode("ascii")

    def _finish(d):
        # 超大正文 HTML 截断保护：一次性 setHtml 数 MB 富文本会卡死界面
        h, truncated = SS.clamp_html(d.get("content_html") or "")
        if truncated:
            d["content_html"] = h
            d["truncated"] = True
        if big:
            d["orig_b64"] = ""
            d["orig_size"] = size
            d["externalized"] = True
        if progress:
            progress.tick(0, "已解析：%s" % title)
        return d

    if ext in (".html", ".htm"):
        text = _read_text_bytes(raw)
        if image_dir:
            try:
                text = _rewrite_html_embedded_images(
                    text, os.path.dirname(os.path.abspath(path)))
            except Exception:
                pass
        return _finish(dict(title=title, content=_html_to_plain(text), content_html=text,
                            orig_b64=orig_b64, readonly=False))

    if ext in (".md", ".markdown", ".mdown", ".mkd"):
        # Markdown：保留源码，交给主程序的 md_render 在预览时渲染
        text = _read_text_bytes(raw)
        if image_dir:
            try:
                text = _rewrite_markdown_embedded_images(
                    text, os.path.dirname(os.path.abspath(path)))
            except Exception:
                pass
        return _finish(dict(title=title, content=text, content_html="", md=True,
                            orig_b64=orig_b64, readonly=False))

    if ext == ".docx" and DocxDocument is not None:
        h = _docx_to_html(path, progress, image_dir=image_dir)
        return _finish(dict(title=title, content=_html_to_plain(h), content_html=h,
                            orig_b64=orig_b64, readonly=False))

    if ext == ".doc":
        # 旧版 Word 二进制格式：机器装有 Word 时用 COM 自动转成 .docx 再解析
        #（表格/标题/顺序全部保留）；未装 Word 则回退按纯文本尽量抽取。
        conv = _doc_to_docx(path)
        if conv and DocxDocument is not None:
            try:
                h = _docx_to_html(conv, progress, image_dir=image_dir)
                return _finish(dict(title=title, content=_html_to_plain(h), content_html=h,
                                    orig_b64=orig_b64, readonly=False))
            finally:
                try: os.remove(conv)
                except OSError: pass
        text = _read_text_bytes(raw)
        note = ("<p>（旧版 .doc 格式：本机未检测到 Word，表格无法还原。"
                "请在 Word 中另存为 .docx 后重新导入即可完整保留表格。）</p>")
        return _finish(dict(title=title, content=text, content_html=
                            "<pre style='white-space:pre-wrap;'>%s</pre>%s"
                            % (htmlmod.escape(text), note),
                            orig_b64=orig_b64, readonly=False))

    if ext in (".xlsx", ".xlsm") and xlsx_load is not None:
        wb = xlsx_load(path, data_only=True)
        parts = []
        for ws in wb.worksheets:
            parts.append("<h3>%s</h3>" % htmlmod.escape(ws.title))
            parts.append("<table border='1' cellpadding='5' cellspacing='0'>")
            for ri, row in enumerate(ws.iter_rows(values_only=True)):
                parts.append("<tr>" + "".join(
                    "<td>%s</td>" % htmlmod.escape("" if v is None else str(v))
                    for v in row) + "</tr>")
                if progress and ri % 500 == 0:
                    progress.tick(0, "解析 Excel 行 %d" % ri)
            parts.append("</table>")
            # 工作表里的内嵌图片（openpyxl 读取）同样落盘到 图片/ 保留
            IS = _img_support() if image_dir else None
            if IS is not None:
                for im in getattr(ws, "_images", None) or []:
                    try:
                        raw_im = im._data()
                        saved = IS.save_image_bytes(raw_im, ".png")
                        if not saved:
                            continue
                        rel = IS.rel_path(saved)
                        w, h = IS.image_size(saved)
                        nw, nh = IS.fit_size(w, h, IS.MAX_INSERT_WIDTH)
                        attr = ' width="%d" height="%d"' % (nw, nh) if nw else ""
                        parts.append('<p><img src="%s"%s /></p>' % (rel, attr))
                    except Exception:
                        continue
        h = "".join(parts)
        return _finish(dict(title=title, content=_html_to_plain(h), content_html=h,
                            orig_b64=orig_b64, readonly=False))

    if ext == ".pdf":
        # 新版：保留原有排版（标题层级 / 段落 / 表格 / 图片），扫描件自动 OCR
        if pdf_support is not None:
            try:
                info = pdf_support.pdf_to_html(path, image_dir=image_dir,
                                               progress=progress)
                return _finish(dict(title=title, content=info["content"],
                                    content_html=info["content_html"],
                                    orig_b64=orig_b64, readonly=True, pdf=True,
                                    page_count=info.get("page_count", 0),
                                    table_count=info.get("table_count", 0),
                                    ocr_pages=info.get("ocr_pages", 0)))
            except Exception:
                pass  # 落到下面的 PyPDF2 兜底
        if PdfReader is not None:
            reader = PdfReader(path)
            chunks = []
            for i, page in enumerate(reader.pages):
                try:
                    chunks.append("— 第 %d 页 —\n%s" % (i + 1, page.extract_text() or ""))
                except Exception:
                    chunks.append("— 第 %d 页 —\n（无法抽取文本）" % (i + 1))
                if progress and i % 5 == 0:
                    progress.tick(0, "兜底抽取第 %d 页" % (i + 1))
            text = "\n\n".join(chunks)
            h = "<pre style='white-space:pre-wrap;'>%s</pre>" % htmlmod.escape(text)
            return _finish(dict(title=title, content=text, content_html=h,
                                orig_b64=orig_b64, readonly=True))

    # 图片：Qt 支持的所有图片格式。有 image_dir 时优先落盘为 图片/xxx 相对路径
    # （不再把数 MB base64 塞进正文：超过 512KB 会被截断，图片就丢了/显示空白）。
    from PyQt5.QtGui import QImageReader
    IS = _img_support()
    img_exts = set(bytes(e).decode("ascii") for e in QImageReader.supportedImageFormats())
    is_img = (ext.lstrip(".") in img_exts) or (IS is not None and IS.is_image_file(path))
    if is_img:
        if image_dir and IS is not None:
            saved = IS.import_file(path)
            if saved:
                rel = IS.rel_path(saved)
                w, h = IS.image_size(saved)
                nw, nh = IS.fit_size(w, h, IS.MAX_INSERT_WIDTH)
                attr = ' width="%d" height="%d"' % (nw, nh) if nw else ""
                h = '<p align="center"><img src="%s"%s /></p>' % (rel, attr)
                return _finish(dict(title=title, content="", content_html=h,
                                    orig_b64="", readonly=True, img=True))
        if big or not orig_b64:
            # 大图片不内嵌（避免数 MB base64），提示由调用方外置原文件
            h = "<p align='center'>（图片较大，已保存为原始文件，可用「导出原始文件」查看）</p>"
            return _finish(dict(title=title, content="", content_html=h,
                                orig_b64=orig_b64, readonly=True))
        mime = mimetypes.guess_type(name)[0] or ("image/%s" % ext.lstrip("."))
        h = ('<p align="center"><img src="data:%s;base64,%s" '
             'style="max-width:100%%;"></p>') % (mime, orig_b64)
        return _finish(dict(title=title, content="", content_html=h,
                            orig_b64=orig_b64, readonly=True))

    # 其余按纯文本处理
    text = _read_text_bytes(raw)
    return _finish(dict(title=title, content=text,
                        content_html="<pre style='white-space:pre-wrap;'>%s</pre>"
                                    % htmlmod.escape(text),
                        orig_b64=orig_b64, readonly=False))


def _html_to_plain(h):
    doc = QTextDocument()
    doc.setHtml(h)
    return doc.toPlainText()


def has_orig(record):
    """该文档是否保留了可导出的原始文件（内嵌 base64 或磁盘外链）。"""
    if not isinstance(record, dict):
        return False
    if record.get("orig_b64"):
        return True
    p = record.get("orig_path")
    return bool(p) and os.path.exists(p)


def orig_size(record):
    """原始文件的字节数（用于「清理内嵌文件」统计体积）。"""
    if not isinstance(record, dict):
        return 0
    b = record.get("orig_b64") or ""
    if b:
        return len(b) * 3 // 4
    p = record.get("orig_path")
    try:
        return os.path.getsize(p) if p and os.path.exists(p) else 0
    except Exception:
        return 0


# ---------------------------------------------------------------- 导出图片处理

_MD_IMG_LINK_RE = re.compile(r'!\[([^\]]*)\]\(([^)\s]+)\)')
_HTML_IMG_ATTR_RE = re.compile(r'(<img\b[^>]*?\bsrc\s*=\s*)(["\'])(.*?)\2', re.I)
_DOCX_IMG_EXTS = (".png", ".jpg", ".jpeg", ".gif", ".bmp", ".tif", ".tiff")
_DOCX_MAX_WIDTH_IN = 6.0


def _html_has_images(html_text):
    return bool(_HTML_IMG_ATTR_RE.search(html_text or ""))


def _has_image_refs(text):
    t = text or ""
    return bool(_MD_IMG_LINK_RE.search(t) or _HTML_IMG_ATTR_RE.search(t))


def _html_text_with_images(html_text):
    """富文本 HTML → 带 ![](src) 图片占位符的纯文本（按段落保留图片位置）。"""
    doc = QTextDocument()
    doc.setHtml(html_text or "")
    out = []
    blk = doc.begin()
    while blk.isValid():
        parts = []
        it = blk.begin()
        while not it.atEnd():
            fr = it.fragment()
            if fr.isValid():
                try:
                    if fr.charFormat().objectType() == QTextFormat.ImageObject:
                        name = fr.charFormat().toImageFormat().name()
                        if name:
                            parts.append("![](%s)" % name)
                    else:
                        parts.append(fr.text())
                except Exception:
                    parts.append(fr.text())
            it += 1
        out.append("".join(parts))
        blk = blk.next()
    return "\n".join(out)


def _record_text_for_images(record):
    """返回带 ![](图片) 占位符的正文；仅在 HTML 中留有图片时从 HTML 还原。"""
    content = record.get("content") or ""
    if record.get("md") or _has_image_refs(content):
        return content
    html_text = html_store.unpack(record.get("content_html") or "")
    if html_text and _html_has_images(html_text):
        try:
            derived = _html_text_with_images(html_text)
            if derived.strip():
                return derived
        except Exception:
            pass
    return content


def record_has_images(record):
    """该文档正文是否包含图片引用（用于导出时选择能保留图片的格式）。"""
    if not isinstance(record, dict):
        return False
    if _has_image_refs(record.get("content") or ""):
        return True
    html_text = html_store.unpack(record.get("content_html") or "")
    return _html_has_images(html_text)


def _data_uri_bytes(src):
    try:
        head, b64 = str(src).split(",", 1)
        if not head.lower().startswith("data:") or ";base64" not in head.lower():
            return b"", ""
        raw = base64.b64decode(b64)
        mime = head[5:].split(";")[0].strip().lower()
        ext = mimetypes.guess_extension(mime) or ".png"
        if ext == ".jpe":
            ext = ".jpg"
        return raw, ext
    except Exception:
        return b"", ""


def _locate_image(src, image_resolver=None, out_dir=None):
    s = str(src or "").strip()
    if not s or s.startswith(("data:", "http://", "https://")):
        return ""
    t = s
    if t.startswith("file:"):
        try:
            from PyQt5.QtCore import QUrl
            t = QUrl(t).toLocalFile()
        except Exception:
            t = t[8:]
    t = t.replace("\\", os.sep)
    cands = []
    if os.path.isabs(t):
        cands.append(t)
    else:
        # 先看导出目录 / 当前目录下的相对路径（已改写的 _files 链接优先命中自身）
        if out_dir:
            cands.append(os.path.join(out_dir, t))
        cands.append(os.path.join(os.getcwd(), t))
    for c in cands:
        try:
            if c and os.path.isfile(c):
                return os.path.abspath(c)
        except Exception:
            continue
    if image_resolver is not None:
        try:
            p = image_resolver(s)
            if p and os.path.isfile(p):
                return os.path.abspath(p)
        except Exception:
            pass
    return ""


def _bundle_text_images(text, out_path, image_resolver=None, task=None):
    """把正文引用的图片复制到 <文件名>_files/ 并改写链接，返回 (新文本, 张数)。

    TXT / Markdown 无法把图片封进单个文件，但把图片放到同目录 _files 文件夹
    并改写为相对路径后，导出结果依然完整可看，不会出现图片丢失。
    """
    text = text or ""
    if not text or not _has_image_refs(text):
        return text, 0
    out_dir = os.path.dirname(os.path.abspath(out_path))
    stem = os.path.splitext(os.path.basename(out_path))[0] or "文档"
    files_dir = os.path.join(out_dir, "%s_files" % stem)
    copied = {}
    count = 0

    def _rel(dst):
        return os.path.relpath(dst, out_dir).replace(os.sep, "/")

    def _type_file(path):
        nonlocal count
        if path in copied:
            return copied[path]
        try:
            os.makedirs(files_dir, exist_ok=True)
            name = os.path.basename(path) or "img.png"
            dst = os.path.join(files_dir, name)
            i = 1
            while os.path.exists(dst) and os.path.abspath(dst) != os.path.abspath(path):
                s2, e2 = os.path.splitext(name)
                dst = os.path.join(files_dir, "%s_%d%s" % (s2, i, e2))
                i += 1
            if os.path.abspath(dst) != os.path.abspath(path):
                with open(path, "rb") as fi, open(dst, "wb") as fo:
                    shutil.copyfileobj(fi, fo, 1024 * 1024)
            if task:
                task.tick(0, "导出图片：%s" % os.path.basename(dst))
            copied[path] = _rel(dst)
            count += 1
            return copied[path]
        except Exception:
            return ""

    def _type_data(src):
        nonlocal count
        key = "data:" + hashlib.md5(src.encode("utf-8", "ignore")).hexdigest()
        if key in copied:
            return copied[key]
        raw, ext = _data_uri_bytes(src)
        if not raw:
            return ""
        try:
            os.makedirs(files_dir, exist_ok=True)
            name = "img_%s%s" % (hashlib.md5(raw).hexdigest()[:10], ext or ".png")
            dst = os.path.join(files_dir, name)
            if not os.path.exists(dst):
                with open(dst, "wb") as fo:
                    fo.write(raw)
            if task:
                task.tick(0, "导出图片：%s" % name)
            copied[key] = _rel(dst)
            count += 1
            return copied[key]
        except Exception:
            return ""

    def _materialize(src):
        if src.startswith("data:"):
            return _type_data(src)
        p = _locate_image(src, image_resolver, out_dir)
        return _type_file(p) if p else ""

    def rep_md(m):
        alt, src = m.group(1), m.group(2)
        if src.startswith(("http://", "https://")):
            return m.group(0)
        rel = _materialize(src)
        return "![%s](%s)" % (alt, rel) if rel else m.group(0)

    def rep_html(m):
        src = m.group(3)
        if src.startswith(("http://", "https://")):
            return m.group(0)
        rel = _materialize(src)
        return m.group(1) + m.group(2) + rel + m.group(2) if rel else m.group(0)

    text = _HTML_IMG_ATTR_RE.sub(rep_html, text)
    text = _MD_IMG_LINK_RE.sub(rep_md, text)
    return text, count


def _image_raw_bytes(src, image_resolver=None):
    s = str(src or "").strip()
    if not s or s.startswith(("http://", "https://")):
        return b"", ""
    if s.startswith("data:"):
        return _data_uri_bytes(s)
    p = _locate_image(s, image_resolver)
    if not p:
        return b"", ""
    try:
        with open(p, "rb") as f:
            return f.read(), os.path.splitext(p)[1].lower()
    except Exception:
        return b"", ""


def _convert_image_to_png(raw):
    if not raw:
        return b""
    try:
        from PyQt5.QtCore import QBuffer, QIODevice
        from PyQt5.QtGui import QImage
        img = QImage()
        if not img.loadFromData(raw):
            return b""
        buf = QBuffer()
        buf.open(QIODevice.WriteOnly)
        if img.save(buf, "PNG"):
            return bytes(buf.data())
    except Exception:
        pass
    return b""


def _iter_text_blocks(text):
    """按行拆分文本，并把 ![](src) / <img src> 识别为图片项。"""
    text = _HTML_IMG_ATTR_RE.sub(lambda m: "![](%s)" % m.group(3), text or "")
    for line in text.splitlines():
        items = []
        pos = 0
        for m in _MD_IMG_LINK_RE.finditer(line):
            if m.start() > pos:
                items.append(("text", line[pos:m.start()]))
            items.append(("image", m.group(2), m.group(1)))
            pos = m.end()
        if pos < len(line):
            items.append(("text", line[pos:]))
        yield items


def _docx_add_image(paragraph, src, image_resolver=None):
    raw, ext = _image_raw_bytes(src, image_resolver)
    if not raw:
        return False
    px_w = 0
    try:
        from PyQt5.QtGui import QImage
        im = QImage()
        if im.loadFromData(raw):
            px_w = im.width()
    except Exception:
        px_w = 0
    candidates = []
    if ext not in _DOCX_IMG_EXTS:
        conv = _convert_image_to_png(raw)
        if conv:
            candidates.append((conv, ".png"))
        candidates.append((raw, ext))
    else:
        candidates.append((raw, ext))
        if ext not in (".png", ".jpg", ".jpeg", ".gif", ".bmp"):
            conv = _convert_image_to_png(raw)
            if conv:
                candidates.append((conv, ".png"))
    for data, _ext in candidates:
        try:
            from docx.shared import Inches
            run = paragraph.add_run()
            stream = io.BytesIO(data)
            if px_w > 0:
                w_in = min(_DOCX_MAX_WIDTH_IN, max(0.2, px_w / 96.0))
                run.add_picture(stream, width=Inches(w_in))
            else:
                run.add_picture(stream)
            return True
        except Exception:
            continue
    return False


def _export_docx(record, path, image_resolver=None, task=None):
    """导出 Word：正文段落保留顺序，正文里的图片真正嵌入 docx。"""
    if DocxDocument is None:
        raise RuntimeError("未安装 python-docx，无法导出 Word 文档")
    d = DocxDocument()
    text = _record_text_for_images(record)
    blocks = list(_iter_text_blocks(text))
    if not blocks:
        blocks = [[]]
    for bi, items in enumerate(blocks):
        par = d.add_paragraph()
        for it in items:
            if it[0] == "text":
                if it[1]:
                    par.add_run(it[1])
            else:
                src = it[1]
                alt = it[2] if len(it) > 2 else ""
                if not _docx_add_image(par, src, image_resolver):
                    # 读不到的图片保留原占位文本，不静默丢弃
                    shown = src if len(src) <= 200 else src[:60] + "…"
                    par.add_run("![%s](%s)" % (alt, shown))
        if task and bi % 20 == 0:
            task.tick(0, "生成 Word 文档…")
    d.save(path)


def export_doc(record, path, fmt, image_resolver=None):
    """按指定格式导出文档内容。fmt: txt / md / html / docx / orig"""
    export_doc_stream(record, path, fmt, image_resolver=image_resolver)


def export_doc_stream(record, path, fmt, image_resolver=None, task=None):
    """流式导出：文本/HTML 分块写盘、图片分块 base64 内嵌，内存峰值约 1MB。

    输出与 export_doc 完全一致，但不再让整份 HTML（含图片 base64）一次性
    驻留内存。image_resolver 把 HTML 里的「图片/xxx」解析成本地绝对路径。
    task 为可选 StreamTask，分块间让出 UI 事件循环。

    图片保留策略：HTML 把图片内嵌为 data URI；DOCX 把图片真正写进 Word；
    TXT / Markdown 把图片复制到 <文件名>_files/ 并改写正文里的图片链接。
    """
    import stream_support as SS
    fmt = (fmt or "txt").lower()
    if fmt == "orig":
        src = record.get("orig_path")
        b64 = record.get("orig_b64") or ""
        if src and os.path.exists(src):
            SS.stream_copy(src, path, task=task, label="导出原文件")
            return
        if b64:
            tmp = path + ".tmp"
            try:
                unit = 4 * (SS.CHUNK // 4)   # 4 的倍数，保证分块解码合法
                with open(tmp, "wb") as f:
                    for i in range(0, len(b64), unit):
                        f.write(base64.b64decode(b64[i:i + unit]))
                        if task:
                            task.tick(0, "导出原文件…")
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
            return
        raise ValueError("该文档的原始文件已清理或不在磁盘上，可改为导出 TXT / HTML")
    if fmt == "html":
        html_text = html_store.unpack(record.get("content_html") or "")
        if not html_text.strip() and (record.get("content") or "").strip():
            # 只有正文文本（如 Markdown 文档 / 旧数据）时先生成 HTML
            try:
                import md_render as _md_render
                html_text = _md_render.render_markdown(record.get("content") or "", None)
            except Exception:
                html_text = ('<pre style="white-space:pre-wrap;">%s</pre>'
                             % htmlmod.escape(record.get("content") or ""))
        tmp = path + ".tmp"
        try:
            with open(tmp, "w", encoding="utf-8") as f:
                SS.stream_embed_images(html_text, image_resolver, f, task=task)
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
        return
    if fmt == "docx":
        _export_docx(record, path, image_resolver=image_resolver, task=task)
        return
    # md / txt（及未知文本格式）：带图片占位符的正文，图片外置到 _files 并改写链接
    text = _record_text_for_images(record)
    text, _n = _bundle_text_images(text, path, image_resolver=image_resolver, task=task)
    SS.write_text_stream(path, text, task=task, label="已导出")


class DocItemWidget(QWidget):
    def __init__(self, name, meta):
        super().__init__()
        lay = QVBoxLayout(self)
        lay.setContentsMargins(2, 2, 2, 2)
        lay.setSpacing(2)
        a = QLabel(name); a.setObjectName("dItemName")
        b = QLabel(meta); b.setObjectName("dItemMeta")
        lay.addWidget(a); lay.addWidget(b)


class DocumentManager(QDialog):
    """文档管理窗口：左侧列表，右侧编辑区。"""
    PAGE_LOGIN = None

    def __init__(self, doc_file, icon=None, parent=None):
        super().__init__(parent)
        self.doc_file = doc_file
        self.setWindowTitle("文档管理")
        if icon:
            self.setWindowIcon(icon)
        self.setStyleSheet(DOC_STYLE)
        screen = QApplication.primaryScreen().availableGeometry()
        self.resize(int(screen.width() * 0.72), int(screen.height() * 0.78))
        self.setMinimumSize(760, 520)

        self.docs = self._load_docs()
        self.current_id = None
        self.loading = False
        self._composing = False

        self._build_ui()
        self.content.installEventFilter(self)
        self._render_list()
        if self.docs:
            first = sorted(self.docs.keys())[0]
            self._open_doc(first)

    # ---------- 数据 ----------
    def _load_docs(self):
        try:
            if os.path.exists(self.doc_file):
                with open(self.doc_file, "r", encoding="utf-8") as f:
                    return json.load(f) or {}
        except Exception as e:
            QMessageBox.warning(None, "提示", "读取文档数据失败：%s" % e)
        return {}

    def _save_docs(self):
        try:
            atomic_write_json(self.doc_file, self.docs)
            return True
        except Exception as e:
            QMessageBox.warning(self, "错误", "保存文档失败：%s" % e)
            return False

    # ---------- UI ----------
    def _build_ui(self):
        root = QWidget(); root.setObjectName("dRoot")
        outer = QVBoxLayout(self); outer.setContentsMargins(0, 0, 0, 0)
        outer.addWidget(root)
        lay = QHBoxLayout(root)
        lay.setContentsMargins(10, 10, 10, 10)
        lay.setSpacing(0)

        side = QWidget(); side.setObjectName("dSide"); side.setFixedWidth(280)
        sl = QVBoxLayout(side); sl.setContentsMargins(0, 0, 0, 0)

        brand = QLabel("文 档"); brand.setObjectName("dBrand")
        sub = QLabel("导入 · 阅读 · 编辑 · 导出"); sub.setObjectName("dSub")
        bl = QVBoxLayout(); bl.setContentsMargins(18, 16, 18, 8)
        bl.addWidget(brand); bl.addWidget(sub)
        sl.addLayout(bl)

        self.search = QLineEdit(); self.search.setObjectName("dSearch")
        self.search.setPlaceholderText("搜索文件名 / 标题…")
        sm = QHBoxLayout(); sm.setContentsMargins(14, 0, 14, 8); sm.addWidget(self.search)
        sl.addLayout(sm)
        self.search.textChanged.connect(self._render_list)

        self.doc_list = QListWidget(); self.doc_list.setObjectName("dList")
        self.doc_list.setSelectionMode(QAbstractItemView.SingleSelection)
        self.doc_list.itemClicked.connect(self._on_item_clicked)
        sl.addWidget(self.doc_list, 1)

        btns = QHBoxLayout(); btns.setContentsMargins(14, 8, 14, 14)
        b_import = QPushButton("导入文件"); b_import.setObjectName("dPrimary")
        b_import.clicked.connect(self.import_files)
        b_new = QPushButton("新建"); b_new.setObjectName("dTool")
        b_new.clicked.connect(self.new_doc)
        btns.addWidget(b_import); btns.addWidget(b_new)
        sl.addLayout(btns)
        lay.addWidget(side)

        right = QWidget()
        rl = QVBoxLayout(right); rl.setContentsMargins(0, 0, 0, 0)

        bar = QWidget(); bar.setFixedHeight(58)
        tl = QHBoxLayout(bar); tl.setContentsMargins(20, 0, 20, 0)
        self.title_edit = QLineEdit(); self.title_edit.setObjectName("dTitle")
        self.title_edit.setPlaceholderText("文档标题")
        self.title_edit.textChanged.connect(self._schedule_save)
        tl.addWidget(self.title_edit, 1)
        self.meta_label = QLabel(""); self.meta_label.setObjectName("dHead")
        tl.addWidget(self.meta_label)
        lay_right = QHBoxLayout()
        for text, name, fn in [
            ("导出", "dTool", self.export_doc_ui),
            ("删除", "dDanger", self.delete_doc),
            ("关闭", "dTool", self.close),
        ]:
            b = QPushButton(text); b.setObjectName(name)
            b.clicked.connect(fn); lay_right.addWidget(b)
        tl.addLayout(lay_right)
        rl.addWidget(bar)

        self.content = QTextEdit(); self.content.setObjectName("dContent")
        self.content.setAcceptRichText(True)
        self.content.textChanged.connect(self._schedule_save)
        # 跟随主界面记住的正文显示字体，两处阅读体验一致
        try:
            from diary_app import load_ui_config
            cfg = load_ui_config()
            f = QFont(cfg["font_family"] or "微软雅黑",
                      cfg["font_size"] or 14)
            self.content.setFont(f)
        except Exception:
            pass
        rl.addWidget(self.content, 1)

        foot = QLabel(""); foot.setObjectName("dFoot")
        foot.setText("文档数据保存在 文档数据.json · 停止输入 0.6 秒后自动保存")
        fl = QHBoxLayout(); fl.setContentsMargins(20, 0, 20, 6); fl.addWidget(foot)
        rl.addLayout(fl)
        lay.addWidget(right, 1)

        self.save_timer = QTimer(self)
        self.save_timer.setSingleShot(True)
        self.save_timer.timeout.connect(self._flush_save)

    def eventFilter(self, obj, ev):
        if obj is self.content and ev.type() == QEvent.InputMethod:
            self._composing = bool(ev.preeditString())
            if not self._composing and not self.loading:
                self.save_timer.start(600)
        return super().eventFilter(obj, ev)

    # ---------- 渲染 ----------
    def _render_list(self):
        self.doc_list.clear()
        q = (self.search.text() or "").strip().lower()
        items = []
        for k, d in self.docs.items():
            title = d.get("title") or d.get("name") or ""
            if not q or q in title.lower() or q in (d.get("name", "")).lower():
                items.append((k, d))
        items.sort(key=lambda kv: kv[1].get("updatedAt", 0), reverse=True)
        for k, d in items:
            it = QListWidgetItem()
            it.setSizeHint(QSize(250, 46))
            it.setData(Qt.UserRole, k)
            self.doc_list.addItem(it)
            meta = "%s · %s" % (d.get("ext", ""), d.get("name", ""))
            self.doc_list.setItemWidget(it, DocItemWidget(d.get("title") or "无标题", meta))

    def _on_item_clicked(self, item):
        self._flush_save()
        self._open_doc(item.data(Qt.UserRole))

    def _open_doc(self, doc_id):
        if doc_id not in self.docs:
            return
        self._flush_save()
        self.current_id = doc_id
        d = self.docs[doc_id]
        self.loading = True
        self.title_edit.setText(d.get("title", ""))
        if d.get("content_html"):
            self.content.setHtml(html_store.unpack(d["content_html"]))
        else:
            self.content.setPlainText(d.get("content", ""))
        self.loading = False
        self.meta_label.setText("%s · %s" % (d.get("ext", ""), d.get("name", "")))
        self.content.setReadOnly(bool(d.get("readonly")))

    # ---------- 编辑/保存 ----------
    def _schedule_save(self):
        if self.loading or self._composing or not self.current_id:
            return
        self.save_timer.start(600)

    def _flush_save(self):
        if self.loading or self._composing or not self.current_id:
            return
        if self.save_timer.isActive():
            self.save_timer.stop()
        d = self.docs.get(self.current_id)
        if not d:
            return
        d["title"] = self.title_edit.text().strip()
        d["content"] = self.content.toPlainText()
        d["content_html"] = self.content.toHtml()
        d["updatedAt"] = int(time.time() * 1000)
        self._save_docs()
        self._render_list()

    # ---------- 动作 ----------
    def import_files(self):
        paths, _ = QFileDialog.getOpenFileNames(
            self, "导入文件（可多选）", "",
            "所有支持的文件 (*.txt *.md *.log *.csv *.json *.xml *.ini *.html *.htm "
            "*.doc *.docx *.xlsx *.xlsm *.pdf *.png *.jpg *.jpeg *.gif *.bmp *.webp *.svg);;所有文件 (*)")
        if not paths:
            return
        ok = 0; fail = 0
        for path in paths:
            try:
                info = parse_file(path)
                doc_id = secrets.token_hex(8)
                self.docs[doc_id] = {
                    "id": doc_id,
                    "name": os.path.basename(path),
                    "ext": os.path.splitext(path)[1].lower(),
                    "title": info["title"],
                    "content": info["content"],
                    "content_html": info["content_html"],
                    "orig_b64": info["orig_b64"],
                    "readonly": info["readonly"],
                    "addedAt": int(time.time() * 1000),
                    "updatedAt": int(time.time() * 1000),
                }
                ok += 1
            except Exception as e:
                fail += 1
                print("导入失败 %s: %s" % (path, e))
        self._save_docs()
        self._render_list()
        QMessageBox.information(self, "导入完成", "成功 %d 个%s。" % (
            ok, ("，失败 %d 个" % fail) if fail else ""))

    def new_doc(self):
        doc_id = secrets.token_hex(8)
        self.docs[doc_id] = {
            "id": doc_id, "name": "新建文档.txt", "ext": ".txt",
            "title": "新建文档", "content": "", "content_html": "",
            "orig_b64": "", "readonly": False,
            "addedAt": int(time.time() * 1000),
            "updatedAt": int(time.time() * 1000),
        }
        self._save_docs()
        self._render_list()
        self._open_doc(doc_id)
        self.title_edit.setFocus()

    def delete_doc(self):
        if not self.current_id:
            return
        d = self.docs.get(self.current_id, {})
        if QMessageBox.question(self, "确认",
                "确定删除文档「%s」？此操作不可恢复。" % (d.get("title") or d.get("name")),
                QMessageBox.Yes | QMessageBox.No) != QMessageBox.Yes:
            return
        self.docs.pop(self.current_id, None)
        self.current_id = None
        self._save_docs()
        self._render_list()
        self.title_edit.clear()
        self.content.clear()
        self.meta_label.setText("")

    def export_doc_ui(self):
        if not self.current_id:
            QMessageBox.information(self, "提示", "请先选择一个文档。")
            return
        self._flush_save()
        d = self.docs[self.current_id]
        base = d.get("title") or "文档"
        opts = ["TXT 文本 (*.txt)", "HTML 网页 (*.html)"]
        if DocxDocument is not None:
            opts.append("Word 文档 (*.docx)")
        if d.get("orig_b64"):
            opts.append("原始文件 (%s)" % (d.get("ext") or ".*"))
        box = QDialog(self); box.setWindowTitle("导出文档"); box.setStyleSheet(DOC_STYLE)
        v = QVBoxLayout(box); v.setContentsMargins(24, 20, 24, 20)
        v.addWidget(QLabel("选择导出格式："))
        combo = QComboBox()
        for o in opts:
            combo.addItem(o)
        v.addWidget(combo)
        h = QHBoxLayout()
        b_ok = QPushButton("导出"); b_ok.setObjectName("dPrimary")
        b_cancel = QPushButton("取消"); b_cancel.setObjectName("dTool")
        b_ok.clicked.connect(box.accept); b_cancel.clicked.connect(box.reject)
        h.addWidget(b_ok); h.addWidget(b_cancel); v.addLayout(h)
        if box.exec_() != QDialog.Accepted:
            return
        idx = combo.currentIndex()
        fmt = ["txt", "html", "docx", "orig"][idx] if idx < len(["txt", "html", "docx", "orig"]) else "txt"
        if fmt == "docx" and DocxDocument is None:
            fmt = "txt"
        suffix = {"txt": ".txt", "html": ".html", "docx": ".docx"}.get(fmt, d.get("ext", ".bin"))
        path, _ = QFileDialog.getSaveFileName(
            self, "导出文档", os.path.join(os.path.dirname(self.doc_file), base + suffix),
            "文件 (*%s)" % suffix)
        if not path:
            return
        try:
            resolver = None
            try:
                import image_support as _img
                resolver = _img.resolve_path
            except Exception:
                pass
            export_doc(d, path, fmt, image_resolver=resolver)
            QMessageBox.information(self, "完成", "已导出：%s" % path)
        except Exception as e:
            QMessageBox.warning(self, "错误", "导出失败：%s" % e)

    def closeEvent(self, ev):
        self._flush_save()
        ev.accept()
