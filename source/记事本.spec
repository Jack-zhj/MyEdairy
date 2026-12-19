# -*- mode: python ; coding: utf-8 -*-
import os as _os, sys as _sys, glob as _glob, site as _site

# PyInstaller 没有 pymupdf 的 hook，纯 DLL（非 import 依赖）必须显式收集，
# 否则打包后 get_textpage_ocr / 表格提取会因找不到 mupdfcpp64.dll 而失败。
# 注意：pypdfium2 只是 pdfplumber 的声明依赖，本应用路径不会加载，不再收集。
def _native_bins():
    roots = _site.getsitepackages() + [_site.getusersitepackages()]
    pairs = []
    for base in roots:
        for pat, dst in (
            ('pymupdf/*.dll', 'pymupdf'),
            ('pymupdf/*.pyd', 'pymupdf'),
        ):
            for src in _glob.glob(_os.path.join(base, pat)):
                pairs.append((src, dst))
    # 去重（同一文件可能被多个 site 目录命中）
    seen, out = set(), []
    for src, dst in pairs:
        k = _os.path.basename(src)
        if k not in seen:
            seen.add(k)
            out.append((src, dst))
    return out


a = Analysis(
    ['diary_app.py'],
    pathex=[],
    binaries=_native_bins(),
    datas=[
        ('../app.ico', '.'),
        ('tessdata/eng.traineddata', 'tessdata'),
        ('tessdata/chi_sim.traineddata', 'tessdata'),
    ],
    hiddenimports=[
        'docs_module', 'tree_model', 'tree_browser', 'md_render',
        'image_support', 'rich_text', 'shortcuts', 'html_store',
        'pdf_support', 'stream_support', 'vault', 'file_assoc',
        'cryptography', 'cryptography.fernet',
        'cryptography.hazmat.primitives', 'cryptography.hazmat.primitives.kdf.pbkdf2',
        'cryptography.hazmat.primitives.hashes',
        'docx', 'docx.document', 'docx.text.paragraph', 'docx.table',
        'docx.shared', 'docx.image.image',
        'openpyxl', 'openpyxl.cell._writer', 'openpyxl.worksheet._reader',
        'PyPDF2', 'PyPDF2._reader',
        'PIL', 'PIL.Image',
        # PDF 版面还原 / 表格 / OCR
        'pymupdf', 'pymupdf._mupdf',
        'pdfplumber', 'pdfplumber.page', 'pdfplumber.table',
        'pdfminer', 'pdfminer.high_level', 'pdfminer.layout',
        'pdfminer.pdfpage', 'pdfminer.pdfinterp', 'pdfminer.converter',
        'charset_normalizer',
    ],
    hookspath=[],
    hooksconfig={},
    runtime_hooks=[],
    # 明确排除 onnxruntime 系：Python 3.14 + 本机 CPU 下其 DLL 初始化会失败，
    # 且本应用只走 MuPDF 内置 Tesseract，不需要任何 ONNX 推理组件。
    # numpy / pypdfium2 / networkx / psutil / tabulate / yaml 是 PyMuPDF 2.1
    # 与 pdfplumber 的 METADATA 声明依赖，实测本应用的代码路径一个都不会
    # import（pdf_to_html 后 sys.modules 全为 False），排除可省约 15MB。
    excludes=[
        'onnxruntime', 'onnxruntime.capi',
        'rapidocr_onnxruntime', 'rapidocr',
        'pymupdf_layout', 'pymupdf4llm', 'pymupdf.pro',
        'cv2', 'torch', 'paddle', 'paddleocr', 'paddlex',
        'matplotlib', 'scipy', 'pandas', 'sklearn',
        'numpy', 'networkx', 'psutil', 'tabulate', 'yaml',
        'pypdfium2', 'pypdfium2_raw',
        'PIL.AvifImagePlugin',
    ],
    noarchive=False,
    optimize=0,
)
# ---- 剔除「被 METADATA / hook 误收」的无用二进制与数据 ------------------
# 1) PyMuPDF 自带 AI 版面模型（layout/resources/onnx/*.onnx）约 40MB，
#    本应用表格走 pdfplumber 几何检测、OCR 走内置 Tesseract，用不到。
# 2) numpy / pypdfium2 / pymupdf 开发头文件 / PIL 的 AVIF 插件：
#    实测 pdf_to_html 运行时 sys.modules 中均不存在（见 excludes 注释）。
# 3) Qt 的 QML / 软件 OpenGL / minimal 平台插件：本应用只用 QWidget。
# 剔除后可明显缩小单文件 exe，并加快每次启动解包。
_DROP_PREFIX = (
    'numpy\\', 'numpy.libs\\',
    'pypdfium2\\', 'pypdfium2_raw\\',
    'pymupdf\\mupdf-devel\\',
    'pil\\_avif',
)
_QT_DROP = (
    'qt5quick.dll', 'qt5qml.dll', 'qt5qmlmodels.dll', 'qt5dbus.dll',
    'qt5svg.dll', 'opengl32sw.dll', 'd3dcompiler_47.dll', 'libglesv2.dll',
    'qminimal.dll',
)

def _keep(name):
    n = str(name).replace('/', '\\').lower()
    if any(n.startswith(p) for p in _DROP_PREFIX):
        return False
    if 'pymupdf' in n and '\\layout\\' in n:
        return False
    if n.split('\\')[-1] in _QT_DROP:
        return False
    return True

_b0, _d0 = len(a.binaries), len(a.datas)
a.binaries = [x for x in a.binaries if _keep(x[0])]
a.datas = [x for x in a.datas if _keep(x[0])]
print('[spec] dropped %d binaries / %d datas (unused deps / onnx / Qt extras)'
      % (_b0 - len(a.binaries), _d0 - len(a.datas)))

pyz = PYZ(a.pure)

exe = EXE(
    pyz,
    a.scripts,
    a.binaries,
    a.datas,
    [],
    name='记事本',
    debug=False,
    bootloader_ignore_signals=False,
    strip=False,
    upx=False,
    upx_exclude=[],
    # 系统临时目录在用户机上可能位于已满的 C 盘；固定解包到 exe 同目录的隐藏 .tmp，
    # 保证绿色版/安装版在 C 盘无空间时仍能启动。
    runtime_tmpdir='.tmp',
    console=False,
    disable_windowed_traceback=False,
    argv_emulation=False,
    target_arch=None,
    codesign_identity=None,
    entitlements_file=None,
    icon=['../app.ico'],
)
