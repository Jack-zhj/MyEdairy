#include <QApplication>
#include <QBuffer>
#include <QColor>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFont>
#include <QImage>
#include <QPainter>
#include <QTextDocument>
#include <cstdio>
#include "../src/docimport.h"
#include "../src/docexport.h"
#include "../src/images.h"

int main(int argc, char **argv)
{
    QApplication app(argc, argv);
    const QString outDir = argc > 1 ? QString::fromLocal8Bit(argv[1]) : QStringLiteral("richout");
    QDir().mkpath(outDir + "/work");
    Images::setBaseDir(outDir + "/work");
    QImage img(320, 160, QImage::Format_ARGB32);
    img.fill(QColor(235, 244, 255));
    {
        QPainter p(&img);
        p.setPen(QColor(220, 60, 40));
        p.setBrush(QColor(40, 120, 210));
        p.drawRect(16, 16, 120, 128);
        p.setPen(QColor(30, 60, 120));
        p.setFont(QFont("Microsoft YaHei", 20));
        p.drawText(QRect(140, 40, 170, 80), Qt::AlignCenter, QString::fromUtf8("图片示例"));
    }
    QByteArray pngRaw;
    {
        QBuffer b(&pngRaw);
        b.open(QIODevice::WriteOnly);
        img.save(&b, "PNG");
    }
    const QString imgRel = Images::relPath(Images::saveImageBytes(pngRaw, "png"));

    QString body;
    body += QString::fromUtf8("<h1>项目周报</h1>");
    body += QString::fromUtf8("<h2 style=\"color:#1f6feb;\">一、本周进展</h2>");
    body += QString::fromUtf8("<p>这是<b>加粗</b>、<i>斜体</i>、<u>下划线</u>以及<span style=\"color:#c0392b;\">红色文字</span>和<span style=\"font-size:16px;\">较大字号</span>的测试段落。</p>");
    body += QString::fromUtf8("<p style=\"text-align:center;background-color:#fff3cd;\">居中带底纹的段落</p>");
    body += QString::fromUtf8("<table border=\"1\" cellspacing=\"0\" cellpadding=\"4\"><tr><th style=\"background-color:#dbe9f7;\">项目</th><th>数值</th><th>备注</th></tr><tr><td>收入</td><td>12345</td><td>同比增长</td></tr><tr><td>支出</td><td>6789</td><td>控制良好</td></tr><tr><td>利润</td><td>5556</td><td>达成目标</td></tr></table>");
    body += QString::fromUtf8("<p align=\"center\"><img src=\"%1\" width=\"320\" height=\"160\" /></p>").arg(imgRel);
    body += QString::fromUtf8("<p>结尾段落，含 English Text 与数字 2025。</p>");
    body += QString::fromUtf8("<p style=\"font-size:18px;font-weight:700;color:#2e7d32;\">绿色大字强调</p>");
    for (int i = 1; i <= 40; ++i)
        body += QString::fromUtf8("<p>第 %1 段：这是一段用于测试多页 PDF 导入的正文内容，包含中文和 English words 以及数字 %1。</p>").arg(i);
    body += QString::fromUtf8("<p align=\"center\"><img src=\"%1\" width=\"240\" height=\"120\" /></p>").arg(imgRel);
    for (int i = 41; i <= 80; ++i)
        body += QString::fromUtf8("<p>第 %1 段：继续追加的正文段落，确保文档跨越多页并检查分页后的文本顺序。</p>").arg(i);

    const QString title = QString::fromUtf8("项目周报");
    const QString meta = QString::fromUtf8("2025年1月2日 星期四");
    for (const QString &ext : {QStringLiteral("pdf"), QStringLiteral("docx"), QStringLiteral("rtf"), QStringLiteral("odt"), QStringLiteral("html"), QStringLiteral("md")}) {
        QString path = outDir + "/rich." + ext;
        QFile::remove(path);
        QString err;
        bool ok = false;
        if (ext == "pdf") ok = DocExport::writePdf(path, title, meta, body, &err);
        else if (ext == "docx") ok = DocExport::writeDocx(path, title, meta, body, &err);
        else if (ext == "rtf") ok = DocExport::writeRtf(path, title, meta, body, &err);
        else if (ext == "odt") ok = DocExport::writeOdt(path, title, meta, body, &err);
        else if (ext == "html") {
            QFile f(path);
            if (f.open(QIODevice::WriteOnly)) {
                f.write(("<html><head><meta charset=\"utf-8\"></head><body>" + DocExport::composeHtml(title, meta, body) + "</body></html>").toUtf8());
                ok = true;
            }
        } else if (ext == "md") {
            QFile f(path);
            if (f.open(QIODevice::WriteOnly)) {
                f.write(QString::fromUtf8("# 项目周报\n\n## 一、本周进展\n\n这是**加粗**、*斜体*的测试段落。\n\n| 项目 | 数值 |\n| --- | --- |\n| 收入 | 12345 |\n\n结尾段落。\n").toUtf8());
                ok = true;
            }
        }
        fprintf(stderr, "\n===== %s ok=%d err=%s size=%lld =====\n", ext.toUtf8().constData(), int(ok),
                err.toUtf8().constData(), (long long)QFileInfo(path).size());
        if (!ok)
            continue;
        DocImport::Result r = DocImport::importFile(path);
        fprintf(stderr, "kind=%s title=%s\n-- plain --\n%s\n-- html --\n%s\n-- note --\n%s\n",
                r.kind.toUtf8().constData(), r.title.toUtf8().constData(),
                r.plain.toUtf8().constData(), r.html.toUtf8().constData(), r.note.toUtf8().constData());
        // 经编辑器（QTextDocument）再取 HTML，验证 Qt 可识别的样式
        QTextDocument td;
        td.setHtml(r.html);
        fprintf(stderr, "-- after QTextDocument.toHtml --\n%s\n", td.toHtml().toUtf8().constData());
    }
    return 0;
}
