# -*- coding: utf-8 -*-
"""记事本 - PDF 导入支持：版面还原（标题/段落/表格/图片）+ 扫描件 OCR。

开源组件（均来自 GitHub）：
  * PyMuPDF  —— github.com/pymupdf/PyMuPDF（MuPDF 引擎）：文本块 / 字号 / 图片提取，
                并内置 Tesseract OCR 接口（get_textpage_ocr），无需独立 tesseract.exe。
  * Tesseract OCR —— github.com/tesseract-ocr/tesseract（Apache-2.0，76k+ stars）：
                扫描页文字识别；语言包来自 github.com/tesseract-ocr/tessdata_fast。
  * pdfplumber —— github.com/jsvine/pdfplumber（MIT）：纯几何算法还原表格。

设计要点：
  1. 全部为纯 C / 纯 Python 实现，**不依赖 onnxruntime / PaddlePaddle**。
     （PaddleOCR 的完整框架在 Python 3.14 无 wheel；RapidOCR 依赖的 onnxruntime
      在部分 Windows 环境会 DLL 初始化失败。故采用 Tesseract 引擎。）
  2. 不调用 PyMuPDF 的 page.find_tables()——它内部的 AI 版面模型依赖 onnxruntime，
     在部分环境会崩溃；表格统一走 pdfplumber 的几何检测。
  3. 所有依赖延迟导入，不影响应用启动速度；任何一步异常都退化为纯文本，绝不崩。

对外接口：
  pdf_to_html(path, max_pages=100, max_ocr_pages=20) -> dict
      {title, content, content_html, readonly, ocr_pages, table_count, page_count, engine}
"""
import os, sys, html, base64, re

_FITZ = None          # None=未加载 / False=不可用 / module=已加载
_PLUMBER = None
_TESSDATA_DIR = None  # None=未探测 / ''=不可用 / 路径=可用


def _app_base():
    """打包后优先 sys._MEIPASS，其次 exe 所在目录；源码运行时用本文件目录。"""
    if getattr(sys, "frozen", False):
        m = getattr(sys, "_MEIPASS", None)
        if m and os.path.isdir(m):
            return m
        return os.path.dirname(os.path.abspath(sys.executable))
    return os.path.dirname(os.path.abspath(__file__))


def _tessdata_dir():
    """定位 tessdata 语言包目录（含 chi_sim.traineddata / eng.traineddata）。"""
    global _TESSDATA_DIR
    if _TESSDATA_DIR is not None:
        return _TESSDATA_DIR
    cands = [os.path.join(_app_base(), "tessdata")]
    if getattr(sys, "frozen", False):
        cands.append(os.path.join(os.path.dirname(os.path.abspath(sys.executable)),
                                  "tessdata"))
    cands.append(os.path.join(os.path.dirname(os.path.abspath(__file__)), "tessdata"))
    for c in cands:
        try:
            if (os.path.isdir(c)
                    and os.path.exists(os.path.join(c, "chi_sim.traineddata"))
                    and os.path.getsize(os.path.join(c, "chi_sim.traineddata")) > 100000):
                _TESSDATA_DIR = c
                return c
        except Exception:
            pass
    _TESSDATA_DIR = ""
    return ""


def _ensure_env():
    """MuPDF 在调用 OCR 时读取 TESSDATA_PREFIX，必须在 import pymupdf 之前设好。"""
    d = _tessdata_dir()
    if d:
        os.environ["TESSDATA_PREFIX"] = d
        # 部分 MuPDF 版本按「父目录/tessdata」查找，做双保险
        parent = os.path.dirname(d)
        if os.path.basename(d).lower() == "tessdata" and parent:
            os.environ.setdefault("TESSDATA_PREFIX_PARENT", parent)
    return d


def _load():
    global _FITZ, _PLUMBER
    if _FITZ is None:
        try:
            import pymupdf as fitz
            _FITZ = fitz
        except Exception:
            _FITZ = False
    if _PLUMBER is None:
        try:
            import pdfplumber
            _PLUMBER = pdfplumber
        except Exception:
            _PLUMBER = False


def _esc(s):
    return html.escape(s or "")


def _has_latin(s):
    return bool(s) and any(("a" <= c <= "z") or ("A" <= c <= "Z") or c.isdigit()
                           for c in s)


def _page_blocks(page):
    """取一页的文本块列表；失败返回空列表。"""
    try:
        return page.get_text("dict").get("blocks", []) or []
    except Exception:
        return []


def _blocks_text_len(blocks):
    """统计文本块里的可见字符数，用于判断是否为扫描页。"""
    n = 0
    for b in blocks:
        if b.get("type") != 0:
            continue
        for ln in b.get("lines", []):
            for sp in ln.get("spans", []):
                n += len((sp.get("text") or "").strip())
    return n


def _body_size(doc, limit=12, cache=None):
    """统计正文众数字号，用于推断标题层级；顺带缓存前几页文本块供正文复用。"""
    from collections import Counter
    sizes = []
    total = min(len(doc), limit) if limit else 0
    for i in range(total):
        try:
            page = doc[i]
        except Exception:
            break
        blocks = _page_blocks(page)
        if cache is not None:
            cache[i] = blocks
        for b in blocks:
            if b.get("type") != 0:
                continue
            for ln in b.get("lines", []):
                for sp in ln.get("spans", []):
                    t = (sp.get("text") or "").strip()
                    if t and sp.get("size"):
                        sizes.append(round(float(sp["size"]), 1))
    return Counter(sizes).most_common(1)[0][0] if sizes else 11.0


def _span_inline(sp):
    t = _esc(sp.get("text") or "")
    if not t.strip():
        return t
    flags = int(sp.get("flags") or 0)
    if flags & 16:                       # bold
        t = "<b>%s</b>" % t
    if flags & 2:                        # italic
        t = "<i>%s</i>" % t
    return t


def _block_html(block, body):
    """把一个文本块转成带层级的 HTML 片段。

    关键：按 y 坐标把同一视觉行的 line 合并成一行。部分 PDF 生成器把
    「2026年11月24日」这类横排文字拆成多条 y 相同（或基线微抖）的独立
    line，若逐条用 <br> 输出就会变成竖排，这里统一还原成横排。
    """
    lines = block.get("lines") or []
    if not lines:
        return ""
    groups, sizes = [], []          # [(y, [片段...])]
    tol = max(2.0, float(body or 11) * 0.35)
    for ln in lines:
        seg = "".join(_span_inline(sp) for sp in (ln.get("spans") or []))
        if not seg.strip():
            continue
        bb = ln.get("bbox") or (0, 0, 0, 0)
        try:
            y = float(bb[1])
        except (TypeError, ValueError):
            y = 0.0
        for sp in ln.get("spans") or []:
            if (sp.get("text") or "").strip() and sp.get("size"):
                sizes.append(float(sp["size"]))
        if groups and abs(y - groups[-1][0]) <= tol:
            groups[-1][1].append(seg.strip())
        else:
            groups.append((y, [seg.strip()]))
    if not groups:
        return ""
    parts = []
    for _y, segs in groups:
        joined = ""
        for s in segs:
            # seg 里可能含 <b>/<i>，判断英文粘连时先剥掉标签
            last = re.sub(r"<[^>]+>", "", joined)[-1:]
            first = re.sub(r"<[^>]+>", "", s)[:1]
            # 仅当两侧都是 ASCII 字母/数字且不是连字符等标点时才补空格；
            # 中文、日期连字符一律直接拼接，避免「2026 年 11 月」「2026- 11-」。
            if (joined and _has_latin(last) and _has_latin(first)
                    and last not in "-/\\._" and first not in "-/\\._"):
                joined += " " + s
            else:
                joined += s
        parts.append(joined)
    text = "<br>".join(parts)
    big = max(sizes) if sizes else body
    r = big / body if body else 1.0
    if r >= 1.75:
        return "<h2>%s</h2>" % text
    if r >= 1.38:
        return "<h3>%s</h3>" % text
    if r >= 1.16:
        return "<h4>%s</h4>" % text
    return "<p>%s</p>" % text


def _col_pct(t, rows):
    """按 pdfplumber 检测到的实际列边界算出各列宽度百分比。

    原 PDF 各列宽窄不一（日期窄、客户名称宽）。若交给 Qt 自适应，表格会
    被挤成一小团、看起来比原 PDF 小，窄列里的日期还会被逐字折行成竖排。
    """
    try:
        ncol = max(len(r or []) for r in rows)
        if not ncol:
            return None
        cells = list(getattr(t, "cells", None) or [])
        if not cells and getattr(t, "rows", None):
            for row in t.rows:
                cells.extend(row.cells or [])
        bbox = getattr(t, "bbox", None)
        if not bbox or not cells:
            return None
        left, right = float(bbox[0]), float(bbox[2])
        pts = set()
        for c in cells:
            if c and len(c) >= 3:
                try:
                    pts.add(round(float(c[0]), 1))
                    pts.add(round(float(c[2]), 1))
                except (TypeError, ValueError):
                    pass
        bounds = sorted(set([round(left, 1)] +
                            [p for p in pts if left - 2 <= p <= right + 2] +
                            [round(right, 1)]))
        # 合并单元格会插入多余中间边界，去掉过近的重复值
        dedup = [bounds[0]]
        for p in bounds[1:]:
            if p - dedup[-1] >= 3:
                dedup.append(p)
        if len(dedup) < ncol + 1:
            return None
        if len(dedup) > ncol + 1:
            dedup = dedup[:ncol] + [dedup[-1]]
        widths = [max(1.0, dedup[i + 1] - dedup[i]) for i in range(ncol)]
        total = sum(widths) or 1.0
        # 归一到 99%：留出 1% 给表格边框/padding，避免 QTextEdit 出现水平滚动条
        pct = [max(5, int(round(w * 99.0 / total))) for w in widths]
        pct[-1] = max(5, pct[-1] + (99 - sum(pct)))
        return pct
    except Exception:
        return None


def _table_html(rows, col_pct=None):
    """二维数组 -> QTextEdit 可渲染的 HTML 表格。

    * 显式列宽百分比：保留原 PDF 各列宽窄比例，表格撑满编辑区，不再显小。
    * 显式字号：与正文一致，避免表格文字比原 PDF 缩水。
    * 单元格内折行合并为空格：pdfplumber 对窄列折行文字会插入 \\n，
      原样 <br> 输出会让「2026-11-24」这类日期变成竖排。
    """
    if not rows:
        return ""
    ncol = max(len(r or []) for r in rows)
    out = ['<table border="1" cellspacing="0" cellpadding="6" '
           'style="border-collapse:collapse;width:100%;font-size:15px;">']
    if col_pct and len(col_pct) >= ncol:
        out.append('<colgroup>')
        for w in col_pct[:ncol]:
            out.append('<col width="%d%%">' % w)
        out.append('</colgroup>')
    for ri, row in enumerate(rows):
        out.append("<tr>")
        for ci, cell in enumerate(row or []):
            v = "" if cell is None else str(cell)
            v = re.sub(r"\s+", " ", v)
            # 折行日期「2026-\n11-\n24」合并时去掉连字符两侧空白
            v = re.sub(r"\s*([-/.])\s*", r"\1", v).strip()
            v = _esc(v)
            if ri == 0:
                v = "<b>%s</b>" % v
            w = (' width="%d%%"' % col_pct[ci]) if col_pct and ci < len(col_pct) else ""
            out.append('<td%s valign="top">%s</td>' % (w, v))
        out.append("</tr>")
    out.append("</table><p></p>")
    return "".join(out)


def _tables_for_page(ppage):
    """返回 [(top, bottom, html, rows)]，纯几何检测，失败返回空列表。"""
    res = []
    if _PLUMBER is False or ppage is None:
        return res
    try:
        for t in ppage.find_tables():
            try:
                rows = t.extract()
            except Exception:
                continue
            if not rows:
                continue
            bbox = getattr(t, "bbox", None) or (0, 0, 0, 0)
            h = _table_html(rows, _col_pct(t, rows))
            if h:
                res.append((float(bbox[1]), float(bbox[3]), h, rows))
    except Exception:
        pass
    return res


def _images_for_page(doc, page, image_dir=None, max_images=8, max_bytes=900000):
    """提取页内嵌图片 -> [(top, html)]。控制体积，超大图跳过。

    image_dir 可用时图片落盘走相对路径，避免 base64 撑大正文。
    """
    res = []
    try:
        for info in page.get_images(full=True):
            if len(res) >= max_images:
                break
            xref = info[0]
            try:
                rects = page.get_image_rects(xref)
                if not rects:
                    continue
                raw = doc.extract_image(xref)
                data = raw.get("image") or b""
                if not data or len(data) > max_bytes:
                    continue
                ext = (raw.get("ext") or "png").lower()
                rel = _save_img(data, ext, image_dir)
                if rel:
                    h = ('<p align="center"><img src="%s" width="460"></p>'
                         % _esc(rel))
                else:
                    mime = {"png": "image/png", "jpeg": "image/jpeg",
                            "jpg": "image/jpeg", "gif": "image/gif",
                            "bmp": "image/bmp"}.get(ext, "image/png")
                    b64 = base64.b64encode(data).decode("ascii")
                    h = ('<p align="center"><img src="data:%s;base64,%s" width="460"></p>'
                         % (mime, b64))
                res.append((float(min(r.y0 for r in rects)), h))
            except Exception:
                continue
    except Exception:
        pass
    return res


def _ocr_page(page, lang="chi_sim+eng", dpi=190):
    """扫描页 OCR：PyMuPDF 内置 Tesseract。失败返回空串。"""
    if not _tessdata_dir():
        return ""
    try:
        tp = page.get_textpage_ocr(dpi=dpi, full=True, language=lang)
        return (page.get_text(textpage=tp) or "").strip()
    except Exception:
        return ""


def _render_page_png(page, dpi=110):
    """把整页渲染成 PNG（扫描件保真显示 / 兜底）。"""
    try:
        pix = page.get_pixmap(dpi=dpi, alpha=False)
        return pix.tobytes("png")
    except Exception:
        try:
            return page.get_pixmap(dpi=dpi).tobytes("png")
        except Exception:
            return b""


def _page_html(doc, page, pno, ppage, body, do_ocr, table_list, image_dir=None,
               blocks=None):
    """生成单页 HTML。返回 (html, plain, used_ocr, table_count)。

    blocks：调用方已取的文本块（可为 None，此时现取），避免同页重复解析。
    """
    items = []       # (top, seq, html)
    plain_parts = []
    used_ocr = False
    ntab = 0

    # --- 表格 ---
    for top, bottom, thtml, rows in table_list:
        items.append((top, 1, thtml))
        ntab += 1
        try:
            plain_parts.append("\n".join(
                " | ".join("" if c is None else str(c).replace("\n", " ")
                           for c in row)
                for row in rows))
        except Exception:
            pass

    # --- 文本块（跳过落在表格框内的，避免重复） ---
    if blocks is None:
        blocks = _page_blocks(page)
    for b in blocks:
        if b.get("type") != 0:
            continue
        bb = b.get("bbox") or (0, 0, 0, 0)
        y0, y1 = float(bb[1]), float(bb[3])
        if any(y0 >= t0 - 2 and y1 <= t1 + 2 for t0, t1, _h, _r in table_list):
            continue
        h = _block_html(b, body)
        if not h:
            continue
        items.append((y0, 2, h))
        try:
            for ln in b.get("lines", []):
                s = "".join((sp.get("text") or "") for sp in ln.get("spans", []))
                if s.strip():
                    plain_parts.append(s.strip())
        except Exception:
            pass

    # --- 图片 ---
    for top, ih in _images_for_page(doc, page, image_dir):
        items.append((top, 0, ih))

    scan_page = do_ocr and _blocks_text_len(blocks) < 20
    page_html_parts = []
    if scan_page:
        # 扫描页：先原样显示整页（保真），再附 OCR 文本（可搜索/复制）
        png = _render_page_png(page)
        if png:
            rel = _save_img(png, "png", image_dir)
            if rel:
                page_html_parts.append(
                    '<p align="center"><img src="%s" width="560"></p>' % _esc(rel))
            else:
                b64 = base64.b64encode(png).decode("ascii")
                page_html_parts.append(
                    '<p align="center"><img src="data:image/png;base64,%s" width="560"></p>'
                    % b64)
        txt = _ocr_page(page)
        if txt:
            used_ocr = True
            page_html_parts.append(
                '<p style="color:#928780;font-size:11px;">— 第 %d 页 · OCR 文字识别 —</p>' % pno)
            # 相邻短行合并成段落，避免每个字/每行都拆成独立 <p> 导致版面细碎
            lines = [x.strip() for x in txt.splitlines() if x.strip()]
            merged, buf = [], ""
            for ln in lines:
                if buf and (len(buf) + len(ln) < 60):
                    buf += (" " if _has_latin(buf[-1:]) or _has_latin(ln[:1]) else "") + ln
                else:
                    if buf:
                        merged.append(buf)
                    buf = ln
            if buf:
                merged.append(buf)
            for para in merged:
                page_html_parts.append("<p>%s</p>" % _esc(para))
            plain_parts.append("\n".join(merged))
    else:
        items.sort(key=lambda x: (x[0], x[1]))
        page_html_parts.extend(x[2] for x in items)

    if not page_html_parts:
        page_html_parts.append('<p>（此页无可提取内容）</p>')

    head = ('<p style="color:#a89f92;font-size:11px;">— 第 %d 页 —</p>' % pno)
    return head + "".join(page_html_parts), "\n".join(plain_parts), used_ocr, ntab


def _save_img(raw, ext, image_dir):
    """图片字节落盘到 图片/ 目录，返回「图片/xxx」相对路径；失败返回 ''。

    内容哈希命名天然去重：同一张图重复导入只占一份空间。
    """
    if not raw or not image_dir:
        return ""
    try:
        import hashlib
        os.makedirs(image_dir, exist_ok=True)
        e = (ext or "png").lower().lstrip(".")
        if e == "jpeg":
            e = "jpg"
        # 只允许安全图片后缀，避免异常 PDF 用 ext 注入路径分隔符写出图片目录
        if e not in ("png", "jpg", "gif", "bmp", "webp", "tif", "tiff"):
            e = "png"
        name = "pdf_%s.%s" % (hashlib.md5(raw).hexdigest()[:16], e)
        p = os.path.join(image_dir, name)
        if not os.path.exists(p):
            with open(p, "wb") as f:
                f.write(raw)
        return "图片/" + name
    except Exception:
        return ""


def pdf_to_html(path, max_pages=100, max_ocr_pages=20, image_dir=None,
                progress=None):
    """把 PDF 转成可显示的富文本 HTML。

    image_dir：若提供，扫描页整页图 / PDF 内嵌图片落盘，正文只存
    「图片/xxx」相对路径（避免数 MB base64 撑爆数据文件、拖慢打开）；
    不提供则回退 base64 内嵌，保证独立调用与打包自检可用。
    progress：可选 StreamTask —— 每处理完一页就让出 UI 事件循环，
    大 PDF / 多页 OCR 期间界面保持响应、可取消。
    返回 dict；任何异常都退化为 PyPDF2 纯文本，保证导入流程不崩。
    """
    title = os.path.splitext(os.path.basename(path))[0]
    _ensure_env()
    _load()

    if _FITZ is False:
        return _py_pdf_fallback(path, title)

    doc = None
    pdf = None
    try:
        doc = _FITZ.open(path)
        n = min(len(doc), max_pages)
        blocks_cache = {}
        body = _body_size(doc, cache=blocks_cache)
        try:
            pdf = _PLUMBER.open(path) if _PLUMBER is not False else None
        except Exception:
            pdf = None

        html_parts = []
        plain_parts = []
        ocr_pages = 0
        table_count = 0
        any_ocr = False
        for i in range(n):
            page = doc[i]
            ppage = None
            try:
                if pdf is not None and i < len(pdf.pages):
                    ppage = pdf.pages[i]
            except Exception:
                ppage = None
            tabs = _tables_for_page(ppage) if ppage is not None else []
            h, plain, used, nt = _page_html(
                doc, page, i + 1, ppage, body,
                do_ocr=(ocr_pages < max_ocr_pages), table_list=tabs,
                image_dir=image_dir, blocks=blocks_cache.pop(i, None))
            html_parts.append(h)
            if plain.strip():
                plain_parts.append(plain.strip())
            if used:
                ocr_pages += 1
                any_ocr = True
            table_count += nt
            # 逐页让出 UI：扫描件 OCR / 大 PDF 不再长时间阻塞主线程
            if progress:
                progress.tick(0, "PDF 第 %d / %d 页%s" %
                              (i + 1, n, "（OCR 识别中）" if used else ""))
            # 及时释放当页大对象（整页位图 / 文本页），控制内存峰值
            del page, ppage, tabs, h, plain

        if n < len(doc):
            html_parts.append('<p style="color:#a89f92;">（仅显示前 %d 页，共 %d 页）</p>'
                              % (n, len(doc)))

        meta = "PDF · %d 页" % len(doc)
        if table_count:
            meta += " · %d 个表格" % table_count
        if any_ocr:
            meta += " · %d 页 OCR" % ocr_pages
        html_parts.insert(
            0, '<p style="color:#a89f92;font-size:11px;">%s</p>' % _esc(meta))

        content = "\n\n".join(plain_parts)
        if not content.strip():
            content = title
        result = dict(
            title=title,
            content=content,
            content_html="".join(html_parts),
            readonly=True,
            ocr_pages=ocr_pages,
            table_count=table_count,
            page_count=len(doc),
            engine="PyMuPDF + Tesseract OCR + pdfplumber",
        )
        return result
    except Exception:
        return _py_pdf_fallback(path, title)
    finally:
        try:
            if doc is not None:
                doc.close()
        except Exception:
            pass
        try:
            if pdf is not None:
                pdf.close()
        except Exception:
            pass


def _py_pdf_fallback(path, title):
    """终极兜底：PyPDF2 纯文本（与旧版行为一致），保证永不失败。"""
    text = ""
    try:
        from PyPDF2 import PdfReader
        reader = PdfReader(path)
        chunks = []
        for i, page in enumerate(reader.pages):
            try:
                chunks.append("— 第 %d 页 —\n%s" % (i + 1, page.extract_text() or ""))
            except Exception:
                chunks.append("— 第 %d 页 —\n（无法抽取文本）" % (i + 1))
        text = "\n\n".join(chunks)
    except Exception:
        text = ""
    h = "<pre style='white-space:pre-wrap;'>%s</pre>" % _esc(text or "（无法解析此 PDF）")
    return dict(title=title, content=text or title, content_html=h,
                readonly=True, ocr_pages=0, table_count=0, page_count=0,
                engine="PyPDF2 (fallback)")
