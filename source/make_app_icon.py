# -*- coding: utf-8 -*-
"""生成应用图标 app.ico：红色圆角底 + 白色「记」字（多尺寸）。

用法： C:/Python314/python.exe make_app_icon.py
"""
import os
import shutil
import sys
import tempfile

os.environ.setdefault("QT_QPA_PLATFORM", "offscreen")
os.environ.setdefault("QT_QPA_FONTDIR", "C:/Windows/Fonts")

from PyQt5.QtCore import Qt, QRectF
from PyQt5.QtGui import QColor, QFont, QImage, QPainter, QPainterPath
from PyQt5.QtWidgets import QApplication

from PIL import Image

BASE = os.path.dirname(os.path.abspath(__file__))
OUT_ICO = os.path.join(BASE, "app.ico")
SIZES = [256, 128, 64, 48, 32, 24, 16]

RED = "#E03A3A"        # 主红
RED_DEEP = "#C22B2B"   # 底部阴影红
WHITE = "#FFFFFF"


def draw_master(px=1024):
    img = QImage(px, px, QImage.Format_ARGB32)
    img.fill(Qt.transparent)
    p = QPainter(img)
    p.setRenderHint(QPainter.Antialiasing, True)
    p.setRenderHint(QPainter.TextAntialiasing, True)

    # 圆角红底（顶部略亮的竖向渐变，看起来更立体）
    grad_rect = QRectF(px * 0.02, px * 0.02, px * 0.96, px * 0.96)
    radius = px * 0.22
    path = QPainterPath()
    path.addRoundedRect(grad_rect, radius, radius)

    from PyQt5.QtGui import QLinearGradient
    g = QLinearGradient(0, grad_rect.top(), 0, grad_rect.bottom())
    g.setColorAt(0.0, QColor("#EC4A4A"))
    g.setColorAt(0.55, QColor(RED))
    g.setColorAt(1.0, QColor(RED_DEEP))
    p.fillPath(path, g)

    # 内描边：细白线，小尺寸下也不至于糊
    p.setPen(QColor(255, 255, 255, 70))
    p.setBrush(Qt.NoBrush)
    inset = px * 0.075
    p.drawRoundedRect(grad_rect.adjusted(inset, inset, -inset, -inset),
                      radius * 0.72, radius * 0.72)

    # 白色「记」字
    f = QFont("Microsoft YaHei")
    f.setBold(True)
    f.setPixelSize(int(px * 0.58))
    p.setFont(f)
    p.setPen(QColor(WHITE))
    p.drawText(img.rect(), Qt.AlignCenter, "记")
    p.end()
    return img


def main():
    app = QApplication(sys.argv)
    master = draw_master(1024)
    tmpdir = tempfile.mkdtemp(prefix="ico_")
    try:
        files = []
        for s in SIZES:
            im = master.scaled(s, s, Qt.KeepAspectRatio, Qt.SmoothTransformation)
            fp = os.path.join(tmpdir, "i%d.png" % s)
            im.save(fp, "PNG")
            files.append(fp)

        with Image.open(files[0]) as im0:
            base = im0.convert("RGBA")
        layers = []
        for f in files[1:]:
            with Image.open(f) as im:
                layers.append(im.convert("RGBA"))
        base.save(OUT_ICO, format="ICO",
                  sizes=[(s, s) for s in SIZES],
                  append_images=layers)
        print("生成:", OUT_ICO, os.path.getsize(OUT_ICO), "字节")

        # 同时导出一张 PNG 预览，便于目视检查
        master.scaled(256, 256, Qt.KeepAspectRatio, Qt.SmoothTransformation).save(
            os.path.join(BASE, "app_icon_preview.png"), "PNG")
        print("预览: app_icon_preview.png")
    finally:
        shutil.rmtree(tmpdir, ignore_errors=True)


if __name__ == "__main__":
    main()
