# -*- coding: utf-8 -*-
"""日记本 - 图片支持。

统一管理「正文里的图片」：

  · 落盘：粘贴 / 插入 / 导入的图片都保存到 数据目录/图片/，
    正文里只存相对路径（图片/xxx.png），数据目录整体搬家也不丢图。
  · 显示：DiaryDocument.loadResource 按 相对路径 → 数据目录 → 图片目录
    → base64(data URI) 的顺序解析，编辑态、预览态、打印、导出都能画出来。
  · 导出：HTML 导出把图片内嵌成 data URI（单文件可分享）；
    Markdown 导出把图片复制到同名 _files 目录并改写链接。
"""
import os
import re
import io
import html as _html
import base64
import hashlib
from datetime import datetime
from urllib.parse import unquote

from PyQt5.QtCore import Qt, QUrl, QBuffer, QIODevice
from PyQt5.QtGui import (
    QImage, QImageReader, QTextCursor, QTextFormat,
)

IMG_DIR_NAME = "图片"          # 数据目录下的图片子目录
MAX_INSERT_WIDTH = 640        # 插入 / 显示时的默认最大宽度（px）
MAX_KEEP_EDGE = 2000          # 超过该边长的图片落盘时等比缩小（避免体积失控）
# Qt 插件列表之外也按图片处理的后缀（解码失败时用 PIL 自动转 PNG / 提示）
EXTRA_IMAGE_EXTS = {".jfif", ".jpe", ".heic", ".heif"}
MIME_EXT = {
    "image/png": ".png", "image/jpeg": ".jpg", "image/jpg": ".jpg",
    "image/gif": ".gif", "image/bmp": ".bmp", "image/webp": ".webp",
    "image/tiff": ".tif", "image/tif": ".tif", "image/x-icon": ".ico",
    "image/vnd.microsoft.icon": ".ico", "image/svg+xml": ".svg",
}
# PIL 兜底解码的像素上限（避免超大图直接撑爆内存，需先等比缩小）
_PIL_SHRINK_PIXELS = 36 * 1000 * 1000
PIL_IMAGE_EXTS = {".png", ".jpg", ".jpeg", ".jpe", ".jfif", ".gif", ".bmp",
                  ".webp", ".tif", ".tiff", ".ico", ".tga", ".ppm", ".pgm",
                  ".pbm", ".pcx", ".heic", ".heif", ".avif", ".im", ".xpm"}

BASE_DIR = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "数据"))
_loader = None                # 可选：主程序注入的「当前数据目录」取得函数
_cache = {}                   # abs_path -> (mtime, size, QImage)


# ---------------------------------------------------------------- 目录
def set_base_dir(path):
    """设置数据目录（主程序启动时调用一次）。"""
    global BASE_DIR
    if path:
        BASE_DIR = os.path.abspath(path)


def base_dir():
    return BASE_DIR


def image_dir(create=True):
    d = os.path.join(base_dir(), IMG_DIR_NAME)
    if create:
        try:
            os.makedirs(d, exist_ok=True)
        except OSError:
            pass
    return d


def rel_path(abs_path):
    """把图片绝对路径转成正文里保存的相对路径（图片/xxx.png）。"""
    try:
        rel = os.path.relpath(abs_path, base_dir())
        return rel.replace(os.sep, "/")
    except Exception:
        return abs_path.replace(os.sep, "/")


def supported_exts():
    exts = set()
    try:
        for f in QImageReader.supportedImageFormats():
            exts.add("." + bytes(f).decode("ascii").lower())
    except Exception:
        pass
    return exts or {".png", ".jpg", ".jpeg", ".gif", ".bmp", ".webp"}


def is_image_file(path):
    ext = os.path.splitext(str(path or ""))[1].lower()
    return ext in supported_exts() or ext in EXTRA_IMAGE_EXTS or ext in PIL_IMAGE_EXTS


# ---------------------------------------------------------------- 落盘
def _unique(dirpath, name):
    path = os.path.join(dirpath, name)
    if not os.path.exists(path):
        return path
    stem, ext = os.path.splitext(name)
    i = 1
    while True:
        cand = os.path.join(dirpath, "%s_%d%s" % (stem, i, ext))
        if not os.path.exists(cand):
            return cand
        i += 1


def _write(path, raw):
    tmp = path + ".tmp"
    with open(tmp, "wb") as f:
        f.write(raw)
        f.flush()
        os.fsync(f.fileno())
    os.replace(tmp, path)


def _md5(raw):
    return hashlib.md5(raw).hexdigest()


def save_bytes(raw, ext=".png"):
    """把图片字节写入 图片/ 目录，返回绝对路径（内容相同则复用已有文件）。"""
    if not raw:
        return ""
    d = image_dir()
    try:
        digest = _md5(raw)
        # 内容去重：同一张图重复粘贴只占一份空间
        for fn in os.listdir(d):
            if digest[:10] in fn:
                cand = os.path.join(d, fn)
                try:
                    with open(cand, "rb") as f:
                        if _md5(f.read()) == digest:
                            return cand
                except OSError:
                    pass
        name = "img_%s_%s%s" % (datetime.now().strftime("%Y%m%d_%H%M%S"),
                                digest[:10], ext.lower())
        path = _unique(d, name)
        _write(path, raw)
        return path
    except Exception:
        return ""


def save_qimage(img):
    """把位图（剪贴板 / 截图）保存为 PNG，返回绝对路径。"""
    if img is None or img.isNull():
        return ""
    im = QImage(img)
    # 超大图先等比缩小，避免一张 4K 截图撑出几 MB
    if max(im.width(), im.height()) > MAX_KEEP_EDGE:
        im = im.scaled(MAX_KEEP_EDGE, MAX_KEEP_EDGE,
                       Qt.KeepAspectRatio, Qt.SmoothTransformation)
    buf = QBuffer()
    buf.open(QIODevice.WriteOnly)
    if not im.save(buf, "PNG"):
        return ""
    return save_bytes(bytes(buf.data()), ".png")


def decode_data_uri(src):
    """解析 data:image/...[...;base64],内容 → (mime, raw_bytes)；失败返回 (None, None)。

    容错：base64 里的换行/空格、HTML 实体、URL 百分号编码、缺少 ;base64 标记。
    """
    s = str(src or "").strip()
    if s[:5].lower() != "data:" or "," not in s:
        return None, None
    try:
        head, body = s.split(",", 1)
    except ValueError:
        return None, None
    hl = head.lower()
    mime = hl[5:].split(";")[0].strip() or "image/png"
    body = _html.unescape(body).strip()
    is_b64 = (";base64" in hl) or bool(re.match(r'^[A-Za-z0-9+/=%\s]+$', body[:200] or ""))
    raw = b""
    try:
        if is_b64:
            data = unquote(body)
            data = re.sub(r'\s+', '', data)
            pad = (-len(data)) % 4
            if pad:
                data += "=" * pad
            try:
                raw = base64.b64decode(data, validate=False)
            except Exception:
                raw = base64.urlsafe_b64decode(data)
        else:
            raw = unquote(body).encode("utf-8", "replace")
    except Exception:
        return None, None
    if not raw:
        return None, None
    return mime, raw


def _pil_image_to_qimage(im):
    """PIL Image → QImage（RGB/RGBA；超大图先等比缩小）。"""
    try:
        from PIL import Image, ImageOps
        try:
            im = ImageOps.exif_transpose(im)
        except Exception:
            pass
        w, h = im.size
        if w <= 0 or h <= 0:
            return None
        pixels = float(w) * float(h)
        if pixels > _PIL_SHRINK_PIXELS:
            scale = (_PIL_SHRINK_PIXELS / pixels) ** 0.5
            nw, nh = max(1, int(w * scale)), max(1, int(h * scale))
            im = im.resize((nw, nh), Image.LANCZOS)
            w, h = im.size
        has_alpha = False
        try:
            has_alpha = im.mode in ("RGBA", "LA", "PA") or (
                im.mode == "P" and "transparency" in im.info) or (
                im.mode == "RGBa" or im.mode == "RGBX")
        except Exception:
            has_alpha = False
        if has_alpha:
            conv = im.convert("RGBA")
            raw = conv.tobytes("raw", "RGBA")
            q = QImage(raw, w, h, w * 4, QImage.Format_RGBA8888)
        else:
            conv = im.convert("RGB")
            raw = conv.tobytes("raw", "RGB")
            q = QImage(raw, w, h, w * 3, QImage.Format_RGB888)
        if q.isNull():
            return None
        return q.copy()      # 脱离 Python bytes 缓冲区
    except Exception:
        return None


def _pil_bytes_to_image(raw):
    if not raw:
        return None
    try:
        from PIL import Image
        try:
            Image.MAX_IMAGE_PIXELS = 400 * 1000 * 1000
        except Exception:
            pass
        with Image.open(io.BytesIO(raw)) as im:
            im.load()
            return _pil_image_to_qimage(im)
    except Exception:
        return None


def image_from_bytes(raw):
    """字节 → QImage：先 Qt 原生解码，失败走 PIL 兜底。"""
    if not raw:
        return None
    img = QImage()
    try:
        if img.loadFromData(raw) and not img.isNull():
            return img
    except Exception:
        pass
    return _pil_bytes_to_image(raw)


def _pil_file_to_image(path):
    try:
        from PIL import Image
        try:
            Image.MAX_IMAGE_PIXELS = 400 * 1000 * 1000
        except Exception:
            pass
        with Image.open(path) as im:
            im.load()
            return _pil_image_to_qimage(im)
    except Exception:
        return None


def save_image_bytes(raw, ext=None, mime=None):
    """把图片字节校验后保存进 图片/ 目录，返回绝对路径（失败返回 ""）。

    优先保留原格式原始字节（无损）；Qt 不能解码或后缀不认识时用 PIL 解码
    并统一转存 PNG，保证之后一定能显示。
    """
    if not raw:
        return ""
    try:
        raw = bytes(raw)
    except Exception:
        return ""
    e = (ext or "").strip().lower()
    if not e and mime:
        e = MIME_EXT.get(str(mime).lower(), "")
    if e and not e.startswith("."):
        e = "." + e
    if e == ".jpe":
        e = ".jpg"
    if e == ".jpeg":
        e = ".jpg"
    img = QImage()
    qt_ok = False
    try:
        qt_ok = img.loadFromData(raw) and not img.isNull()
    except Exception:
        qt_ok = False
    if qt_ok:
        if e in supported_exts():
            p = save_bytes(raw, e)
            if p:
                return p
        else:
            # Qt 能解码但后缀不在支持列表（如 .jfif / 无后缀）：转存 PNG
            buf = QBuffer()
            buf.open(QIODevice.WriteOnly)
            if img.save(buf, "PNG"):
                p = save_bytes(bytes(buf.data()), ".png")
                if p:
                    return p
            return ""
    # Qt 解不出来：用 PIL 解码 → PNG（自动支持 HEIC/AVIF/异常编码等）
    pil_img = _pil_bytes_to_image(raw)
    if pil_img is None or pil_img.isNull():
        return ""
    return save_qimage(pil_img)


def import_file(src):
    """把本地图片文件复制进 图片/ 目录，返回新路径（无法识别返回 ""）。

    原格式能被 Qt 解码时保持原字节不重新编码；不支持/异常的格式自动用
    PIL 转存 PNG，避免“导入后显示为空白/不可查看”。
    """
    if not src or not os.path.exists(src):
        return ""
    ext = os.path.splitext(src)[1].lower()
    # 超大图片：分块复制，避免整份读进内存；若 Qt 不能解码再改用 PIL 转换
    try:
        import stream_support as SS
        if SS.file_size(src) > SS.STREAM_LIMIT:
            path = _unique(image_dir(), os.path.basename(src))
            SS.stream_copy(src, path)
            probe = QImage(path)
            if not probe.isNull():
                return path
            conv = _pil_file_to_image(src)
            try:
                os.remove(path)
            except OSError:
                pass
            if conv is None or conv.isNull():
                return ""
            return save_qimage(conv)
    except Exception:
        pass
    try:
        with open(src, "rb") as f:
            raw = f.read()
    except OSError:
        return ""
    return save_image_bytes(raw, ext)


# ---------------------------------------------------------------- 解析 / 加载
def _src_variants(src):
    s = _html.unescape(str(src or "").strip()).strip('"\'').strip()
    out = []
    if not s:
        return out
    for v in (s, unquote(s) if "%" in s else ""):
        if v and v not in out:
            out.append(v)
    return out


def resolve_path(src):
    """把正文里的 src 解析成磁盘上真实存在的文件路径；找不到返回空串。"""
    out = []
    for raw_v in _src_variants(src):
        v = raw_v
        low = v.lower()
        if low.startswith(("data:", "http://", "https://", "//", "about:", "javascript:", "cid:")):
            continue
        if low.startswith("file:"):
            try:
                v = QUrl(v).toLocalFile() or unquote(v[5:]).lstrip("/")
            except Exception:
                v = unquote(v[5:]).lstrip("/")
        # 去掉查询串 / 锚点（文件名本身含 # ? 的情况极少，先试原样）
        q = re.split(r'[?#]', v, 1)[0]
        for cand_src in ([v, q] if q != v else [v]):
            cand_src = cand_src.replace("\\", os.sep)
            if not cand_src:
                continue
            cands = []
            if os.path.isabs(cand_src):
                cands.append(cand_src)
            else:
                cands.append(os.path.join(base_dir(), cand_src))
                cands.append(os.path.join(image_dir(create=False), cand_src))
                cands.append(os.path.join(image_dir(create=False), os.path.basename(cand_src)))
                cands.append(os.path.join(os.getcwd(), cand_src))
            cands.append(cand_src)
            for c in cands:
                try:
                    if c and os.path.isfile(c):
                        p = os.path.abspath(c)
                        if p not in out:
                            out.append(p)
                except Exception:
                    continue
    return out[0] if out else ""


def load_image(src):
    """按 src 加载 QImage：支持 data:base64、file://、相对 / 绝对路径。

    先走 Qt 原生解码；失败时用 PIL 兜底（HEIC/AVIF/编码异常/插件缺失），
    避免图片显示为空白。
    """
    s = str(src or "").strip()
    if not s:
        return None
    if s[:5].lower() == "data:":
        try:
            mime, raw = decode_data_uri(s)
            if not raw:
                return None
            key = "data:" + _md5(raw)
            hit = _cache.get(key)
            if hit:
                return hit[2]
            img = image_from_bytes(raw)
            if img is not None and not img.isNull():
                _cache[key] = (0, len(raw), img)
                return img
        except Exception:
            return None
        return None
    path = resolve_path(s)
    if not path:
        return None
    try:
        st = os.stat(path)
        hit = _cache.get(path)
        if hit and hit[0] == st.st_mtime and hit[1] == st.st_size:
            return hit[2]
        img = QImage(path)
        if img.isNull():
            img = _pil_file_to_image(path)
        if img is None or img.isNull():
            return None
        if len(_cache) > 220:
            _cache.clear()
        _cache[path] = (st.st_mtime, st.st_size, img)
        return img
    except Exception:
        return None


def image_size(src):
    img = load_image(src)
    if img is None or img.isNull():
        return (0, 0)
    return (img.width(), img.height())


def fit_size(w, h, max_w=MAX_INSERT_WIDTH):
    """等比缩放到最大宽度内；小于上限则原样返回。"""
    try:
        w, h = int(w), int(h)
    except Exception:
        return (0, 0)
    if w <= 0 or h <= 0:
        return (0, 0)
    if w <= max_w:
        return (w, h)
    return (max_w, max(1, int(round(h * max_w / float(w)))))


# ---------------------------------------------------------------- 文档内图片
def cap_document_images(doc, max_width=MAX_INSERT_WIDTH):
    """把文档里超过 max_width 的图片等比缩小（Qt 富文本不支持 max-width）。"""
    if doc is None:
        return 0
    changed = 0
    block = doc.begin()
    while block.isValid():
        frags = []
        it = block.begin()
        while not it.atEnd():
            fr = it.fragment()
            try:
                if fr.isValid() and fr.charFormat().objectType() == QTextFormat.ImageObject:
                    frags.append(fr)
            except Exception:
                pass
            it += 1
        for fr in frags:
            fmt = fr.charFormat().toImageFormat()
            if fmt is None or not fmt.isValid():
                continue
            w, h = fmt.width(), fmt.height()
            if w <= 0 or h <= 0:
                img = load_image(fmt.name())
                if img is not None and not img.isNull():
                    w, h = img.width(), img.height()
                else:
                    continue
            if w > max_width:
                nw, nh = fit_size(w, h, max_width)
                fmt.setWidth(nw)
                fmt.setHeight(nh)
                cur = QTextCursor(doc)
                cur.setPosition(fr.position())
                cur.setPosition(fr.position() + fr.length(), QTextCursor.KeepAnchor)
                cur.setCharFormat(fmt)
                changed += 1
        block = block.next()
    return changed


_IMG_SRC_RE = re.compile(r'<img\b[^>]*?\bsrc\s*=\s*(["\'])(.*?)\1', re.I)


def iter_img_srcs(html_text):
    for m in _IMG_SRC_RE.finditer(html_text or ""):
        yield m.group(2)


_MD_IMG_RE = re.compile(r'!\[([^\]]*)\]\(([^)\s]+)\)')


def bundle_markdown(md_text, out_path):
    """导出 Markdown 时把引用的本地图片复制到 <文件名>_files/ 并改写链接。"""
    text = md_text or ""
    out_dir = os.path.dirname(os.path.abspath(out_path))
    stem = os.path.splitext(os.path.basename(out_path))[0] or "文档"
    files_dir = os.path.join(out_dir, "%s_files" % stem)
    copied = {}

    def rep(m):
        alt, src = m.group(1), m.group(2)
        if src.startswith(("data:", "http://", "https://")):
            return m.group(0)
        path = resolve_path(src)
        if not path:
            return m.group(0)
        if path in copied:
            return "![%s](%s)" % (alt, copied[path])
        try:
            os.makedirs(files_dir, exist_ok=True)
            name = os.path.basename(path)
            dst = os.path.join(files_dir, name)
            i = 1
            while os.path.exists(dst) and os.path.abspath(dst) != path:
                s2, e2 = os.path.splitext(name)
                dst = os.path.join(files_dir, "%s_%d%s" % (s2, i, e2))
                i += 1
            if os.path.abspath(dst) != path:
                with open(path, "rb") as f:
                    raw = f.read()
                with open(dst, "wb") as f:
                    f.write(raw)
            rel = os.path.relpath(dst, out_dir).replace(os.sep, "/")
            copied[path] = rel
            return "![%s](%s)" % (alt, rel)
        except Exception:
            return m.group(0)

    return _MD_IMG_RE.sub(rep, text), len(copied)


# ---------------------------------------------------------------- 清理
def list_files():
    d = image_dir(create=False)
    try:
        return [os.path.join(d, f) for f in os.listdir(d)
                if os.path.isfile(os.path.join(d, f))
                and not f.endswith(".tmp")]
    except OSError:
        return []
