# -*- coding: utf-8 -*-
"""生成导入/导出测试用的各类样例文件（仅用标准库）。用法: python fmt_samples.py <输出目录>"""
import base64
import io
import os
import struct
import sys
import zipfile
import zlib

out_dir = sys.argv[1] if len(sys.argv) > 1 else "fmtdata"
os.makedirs(out_dir, exist_ok=True)


def make_png(w, h, fn):
    raw = bytearray()
    for y in range(h):
        raw.append(0)
        for x in range(w):
            r, g, b = fn(x, y)
            raw += bytes((r, g, b))

    def chunk(tag, data):
        c = struct.pack(">I", len(data)) + tag + data
        return c + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)

    sig = b"\x89PNG\r\n\x1a\n"
    ihdr = struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)
    return sig + chunk(b"IHDR", ihdr) + chunk(b"IDAT", zlib.compress(bytes(raw), 9)) + chunk(b"IEND", b"")


PNG = make_png(48, 24, lambda x, y: (40 + x * 4, 120 + y * 4, 220 - x * 2))


def write(name, data):
    p = os.path.join(out_dir, name)
    mode = "wb" if isinstance(data, (bytes, bytearray)) else "w"
    if mode == "w":
        io.open(p, "w", encoding="utf-8", newline="\n").write(data)
        return p
    with open(p, "wb") as f:
        f.write(data)
    return p


# ---------------------------------------------------------------- PDF
def build_pdf(objs, root=1, info=None):
    """objs: list of bytes/str bodies (object 1..N)."""
    buf = bytearray(b"%PDF-1.4\n%\xe2\xe3\xcf\xd3\n")
    offsets = [0]
    for i, body in enumerate(objs, 1):
        offsets.append(len(buf))
        if isinstance(body, str):
            body = body.encode("latin-1")
        buf += ("%d 0 obj\n" % i).encode() + body + b"\nendobj\n"
    xref = len(buf)
    buf += ("xref\n0 %d\n" % (len(objs) + 1)).encode()
    buf += b"0000000000 65535 f \n"
    for off in offsets[1:]:
        buf += ("%010d 00000 n \n" % off).encode()
    trailer = "<< /Size %d /Root %d 0 R" % (len(objs) + 1, root)
    if info:
        trailer += " /Info %d 0 R" % info
    trailer += " >>"
    buf += ("trailer\n" + trailer + "\nstartxref\n%d\n%%%%EOF\n" % xref).encode()
    return bytes(buf)


def stream_obj(extra, data):
    return ("<< %s /Length %d >>\nstream\n" % (extra, len(data))).encode() + data + b"\nendstream"


# 英文标准字体 PDF
content = b"BT /F1 18 Tf 50 780 Td (Hello PDF Import 2025) Tj 0 -32 Td /F1 12 Tf (Second line for testing.) Tj ET"
pdf_en = build_pdf([
    "<< /Type /Catalog /Pages 2 0 R >>",
    "<< /Type /Pages /Kids [3 0 R] /Count 1 >>",
    "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 595 842] "
    "/Resources << /Font << /F1 5 0 R >> >> /Contents 4 0 R >>",
    stream_obj("", content),
    "<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica /Encoding /WinAnsiEncoding >>",
    "<< /Title (Sample English PDF) /Author (Test) >>",
], info=6)
write("sample_en.pdf", pdf_en)

# 中文 UniGB-UCS2-H 非嵌入字体 PDF
cn_hex = "4F60597D".encode()  # 你好
cn_hex2 = "4E2D65876D4B8BD5793A4F8B".encode()  # 中文测试示例
content_cn = b"BT /F1 22 Tf 50 780 Td <" + cn_hex + b"> Tj 0 -36 Td /F1 14 Tf <" + cn_hex2 + b"> Tj ET"
pdf_cn = build_pdf([
    "<< /Type /Catalog /Pages 2 0 R >>",
    "<< /Type /Pages /Kids [3 0 R] /Count 1 >>",
    "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 595 842] "
    "/Resources << /Font << /F1 5 0 R >> >> /Contents 4 0 R >>",
    stream_obj("", content_cn),
    "<< /Type /Font /Subtype /Type0 /BaseFont /STSong-Light /Encoding /UniGB-UCS2-H "
    "/DescendantFonts [6 0 R] >>",
    "<< /Type /Font /Subtype /CIDFontType0 /BaseFont /STSong-Light "
    "/CIDSystemInfo << /Registry (Adobe) /Ordering (GB1) /Supplement 2 >> /DW 1000 >>",
    "<< /Title <FEFF4E2D6587793A4F8B005000440046> >>",
], info=7)
write("sample_cn.pdf", pdf_cn)

# 带 Flate RGB 图片的 PDF
iw, ih = 16, 16
pixels = bytearray()
for y in range(ih):
    for x in range(iw):
        pixels += bytes((255 if x < 8 else 0, 0, 255 if y < 8 else 0))
img_obj = stream_obj("/Type /XObject /Subtype /Image /Width %d /Height %d /ColorSpace /DeviceRGB "
                     "/BitsPerComponent 8 /Filter /FlateDecode" % (iw, ih), zlib.compress(bytes(pixels)))
content_img = b"BT /F1 16 Tf 50 780 Td (Image in PDF) Tj ET\nq 96 0 0 96 50 640 cm /Im1 Do Q"
pdf_img = build_pdf([
    "<< /Type /Catalog /Pages 2 0 R >>",
    "<< /Type /Pages /Kids [3 0 R] /Count 1 >>",
    "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 595 842] "
    "/Resources << /Font << /F1 5 0 R >> /XObject << /Im1 6 0 R >> >> /Contents 4 0 R >>",
    stream_obj("", content_img),
    "<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica /Encoding /WinAnsiEncoding >>",
    img_obj,
    "<< /Title (PDF With Image) >>",
], info=7)
write("sample_img.pdf", pdf_img)

# ---------------------------------------------------------------- RTF
rtf = ("{\\rtf1\\ansi\\ansicpg936\\deff0{\\fonttbl{\\f0\\fnil\\fcharset134 SimSun;}}\\viewkind4\\uc1"
       "\\pard\\lang2052\\f0\\fs24 \\'c4\\'e3\\'ba\\'c3\\'ca\\'c0\\'bd\\'e7\\par\n"
       "Hello \\b Bold\\b0  and \\i Italic\\i0 .\\par\n"
       "Line3 with \\u20013?\\u25991? unicode.\\par}")
write("sample.rtf", rtf)

# ---------------------------------------------------------------- ODT
odt_content = (
    '<?xml version="1.0" encoding="UTF-8"?>\n'
    '<office:document-content xmlns:office="urn:oasis:names:tc:opendocument:xmlns:office:1.0" '
    'xmlns:text="urn:oasis:names:tc:opendocument:xmlns:text:1.0" '
    'xmlns:draw="urn:oasis:names:tc:opendocument:xmlns:drawing:1.0" '
    'xmlns:xlink="http://www.w3.org/1999/xlink" '
    'xmlns:svg="urn:oasis:names:tc:opendocument:xmlns:svg-compatible:1.0" '
    'xmlns:table="urn:oasis:names:tc:opendocument:xmlns:table:1.0" office:version="1.2">'
    '<office:body><office:text>'
    '<text:h text:outline-level="1">ODT 示例标题</text:h>'
    '<text:p>这是 ODT 正文段落，包含中文。</text:p>'
    '<text:p><draw:frame draw:name="Image1" svg:width="2cm" svg:height="1cm">'
    '<draw:image xlink:href="Pictures/pic.png"/></draw:frame></text:p>'
    '<text:p>表格前说明</text:p>'
    '<table:table table:name="Table1">'
    '<table:table-row><table:table-cell><text:p>项目</text:p></table:table-cell>'
    '<table:table-cell><text:p>数值</text:p></table:table-cell></table:table-row>'
    '<table:table-row><table:table-cell><text:p>合计</text:p></table:table-cell>'
    '<table:table-cell><text:p>88</text:p></table:table-cell></table:table-row>'
    '</table:table>'
    '<text:p>结尾段落。</text:p>'
    '</office:text></office:body></office:document-content>'
)
buf = io.BytesIO()
with zipfile.ZipFile(buf, "w", zipfile.ZIP_DEFLATED) as z:
    z.writestr(zipfile.ZipInfo("mimetype"), "application/vnd.oasis.opendocument.text")
    z.writestr("content.xml", odt_content)
    z.writestr("styles.xml", '<?xml version="1.0" encoding="UTF-8"?><office:document-styles '
               'xmlns:office="urn:oasis:names:tc:opendocument:xmlns:office:1.0" office:version="1.2"/>')
    z.writestr("Pictures/pic.png", PNG)
with open(os.path.join(out_dir, "sample.odt"), "wb") as f:
    f.write(buf.getvalue())

# ---------------------------------------------------------------- EPUB
container = ('<?xml version="1.0"?><container version="1.0" '
             'xmlns="urn:oasis:names:tc:opendocument:xmlns:container"><rootfiles>'
             '<rootfile full-path="OEBPS/content.opf" '
             'media-type="application/oebps-package+xml"/></rootfiles></container>')
opf = ('<?xml version="1.0" encoding="UTF-8"?>'
       '<package xmlns="http://www.idpf.org/2007/opf" version="2.0" unique-identifier="id">'
       '<metadata xmlns:dc="http://purl.org/dc/elements/1.1/"><dc:title>电子书示例</dc:title>'
       '<dc:language>zh-CN</dc:language></metadata>'
       '<manifest><item id="c1" href="chapter1.xhtml" media-type="application/xhtml+xml"/>'
       '<item id="img1" href="images/pic.png" media-type="image/png"/></manifest>'
       '<spine><itemref idref="c1"/></spine></package>')
chap = ('<?xml version="1.0" encoding="UTF-8"?><html xmlns="http://www.w3.org/1999/xhtml"><head>'
        '<title>第一章</title></head><body><h1>第一章 开始</h1>'
        '<p>EPUB 正文内容，用于测试解析。</p>'
        '<p><img src="images/pic.png" alt="图"/></p>'
        '<p>章节最后一行。</p></body></html>')
buf = io.BytesIO()
with zipfile.ZipFile(buf, "w", zipfile.ZIP_DEFLATED) as z:
    z.writestr(zipfile.ZipInfo("mimetype"), "application/epub+zip")
    z.writestr("META-INF/container.xml", container)
    z.writestr("OEBPS/content.opf", opf)
    z.writestr("OEBPS/chapter1.xhtml", chap)
    z.writestr("OEBPS/images/pic.png", PNG)
with open(os.path.join(out_dir, "sample.epub"), "wb") as f:
    f.write(buf.getvalue())

# ---------------------------------------------------------------- PPTX
slide1 = ('<?xml version="1.0" encoding="UTF-8"?>'
          '<p:sld xmlns:a="http://schemas.openxmlformats.org/drawingml/2006/main" '
          'xmlns:p="http://schemas.openxmlformats.org/presentationml/2006/main" '
          'xmlns:r="http://schemas.openxmlformats.org/officeDocument/2006/relationships">'
          '<p:cSld><p:spTree><p:sp><p:txBody><a:bodyPr/>'
          '<a:p><a:r><a:t>PPTX 演示标题</a:t></a:r></a:p>'
          '<a:p><a:r><a:t>幻灯片正文要点一</a:t></a:r></a:p>'
          '<a:p><a:r><a:t>要点二：数据增长 20%</a:t></a:r></a:p>'
          '</p:txBody></p:sp></p:spTree></p:cSld></p:sld>')
slide1_rels = ('<?xml version="1.0" encoding="UTF-8"?>'
               '<Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships">'
               '<Relationship Id="rId1" Type="http://schemas.openxmlformats.org/officeDocument/2006/relationships/image" '
               'Target="../media/image1.png"/></Relationships>')
buf = io.BytesIO()
with zipfile.ZipFile(buf, "w", zipfile.ZIP_DEFLATED) as z:
    z.writestr("[Content_Types].xml", '<?xml version="1.0"?><Types xmlns="http://schemas.openxmlformats.org/package/2006/content-types"/>')
    z.writestr("_rels/.rels", '<?xml version="1.0"?><Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships"/>')
    z.writestr("ppt/presentation.xml", '<?xml version="1.0"?><p:presentation xmlns:p="http://schemas.openxmlformats.org/presentationml/2006/main"/>')
    z.writestr("ppt/slides/slide1.xml", slide1)
    z.writestr("ppt/slides/_rels/slide1.xml.rels", slide1_rels)
    z.writestr("ppt/media/image1.png", PNG)
with open(os.path.join(out_dir, "sample.pptx"), "wb") as f:
    f.write(buf.getvalue())

# ---------------------------------------------------------------- CSV / TSV
write("sample.csv", "\ufeff姓名,部门,金额\n张三,研发部,1200\n李四,市场部,2400\n")
write("sample.tsv", "名称\t数量\n苹果\t3\n香蕉\t5\n")
write("legacy.doc", b"\xd0\xcf\x11\xe0\xa1\xb1\x1a\xe1" + b"\x00" * 64)

# ---------------------------------------------------------------- Markdown / HTML 带图
md_dir = os.path.join(out_dir, "notes")
os.makedirs(md_dir, exist_ok=True)
with open(os.path.join(md_dir, "sample.png"), "wb") as f:
    f.write(PNG)
write(os.path.join("notes", "带图笔记.md"),
      "# 带图笔记\n\n这是 Markdown 正文，含 **加粗**。\n\n![示意图](sample.png)\n\n- 列表项\n")
b64 = base64.b64encode(PNG).decode("ascii")
write(os.path.join("notes", "page.html"),
      '<!DOCTYPE html><html><head><meta charset="utf-8"><title>网页</title></head><body>'
      '<h2>HTML 带图标题</h2><p>正文 <b>加粗</b> 与 <i>斜体</i></p>'
      '<img src="data:image/png;base64,%s" alt="内嵌图"/>'
      '<p>结尾。</p></body></html>' % b64)
write(os.path.join("notes", "rel.html"),
      '<html><body><p>相对路径图片：</p><img src="sample.png"/></body></html>')

print("samples generated in", os.path.abspath(out_dir))
