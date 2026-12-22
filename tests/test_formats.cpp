#include <QApplication>
#include <QBuffer>
#include <QColor>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFont>
#include <QImage>
#include <QPainter>
#include <QRegularExpression>
#include <cstdio>
#include "../src/docimport.h"
#include "../src/docexport.h"
#include "../src/images.h"
#include "../src/pdfimport.h"

static int failures = 0;
#define CHECK(c, m) do { \
    if (!(c)) { ++failures; fprintf(stderr, "FAIL: %s\n", m); } \
    else fprintf(stderr, "ok: %s\n", m); \
} while (0)
#define CHECK_S(c, m) do { \
    const QString _msg = (m); \
    if (!(c)) { ++failures; fprintf(stderr, "FAIL: %s\n", _msg.toUtf8().constData()); } \
    else fprintf(stderr, "ok: %s\n", _msg.toUtf8().constData()); \
} while (0)

static int imageCount()
{
    return QDir(Images::imageDir(false)).entryList(QDir::Files).size();
}

// 文本中至少引用了一张图片，且引用路径能在图片仓库中解析到真实文件（内容相同时会去重复用）
static bool hasExistingImage(const QString &text)
{
    QRegularExpression re(QStringLiteral("(图片/img_[A-Za-z0-9_\\-]+\\.(?:png|jpe?g|gif|bmp))"));
    bool any = false;
    QRegularExpressionMatchIterator it = re.globalMatch(text);
    while (it.hasNext()) {
        any = true;
        const QString rel = it.next().captured(1);
        if (Images::resolvePath(rel).isEmpty()) {
            fprintf(stderr, "  missing image: %s\n", rel.toUtf8().constData());
            return false;
        }
    }
    return any;
}

static void dump(const char *tag, const QString &s)
{
    QString one = s;
    one.replace('\n', ' ');
    one.replace('\r', ' ');
    fprintf(stderr, "  [%s] %s\n", tag, one.left(260).toUtf8().constData());
}

int main(int argc, char **argv)
{
    QApplication app(argc, argv);
    if (argc < 2) {
        fprintf(stderr, "usage: test_formats <fmtdata dir> [out dir]\n");
        return 2;
    }
    const QString dataDir = QString::fromLocal8Bit(argv[1]);
    QString outDir = argc > 2 ? QString::fromLocal8Bit(argv[2]) : (dataDir + "/out");
    QDir().mkpath(outDir + "/work");
    Images::setBaseDir(outDir + "/work");

    // ---------- 准备一张正文图片（经 Images::saveImageBytes 落盘，扩展名不带点号）
    QImage img(320, 160, QImage::Format_ARGB32);
    img.fill(QColor(235, 244, 255));
    {
        QPainter p(&img);
        p.setPen(QColor(220, 60, 40));
        p.setBrush(QColor(40, 120, 210));
        p.drawRect(16, 16, 120, 128);
        p.setPen(QColor(30, 60, 120));
        QFont f("Microsoft YaHei", 20);
        p.setFont(f);
        p.drawText(QRect(140, 40, 170, 80), Qt::AlignCenter, QString::fromUtf8("图片示例"));
    }
    QByteArray pngRaw;
    {
        QBuffer b(&pngRaw);
        b.open(QIODevice::WriteOnly);
        img.save(&b, "PNG");
    }
    fprintf(stderr, "== 图片入库（扩展名无点号） ==\n");
    QString saved = Images::saveImageBytes(pngRaw, "png");
    CHECK(!saved.isEmpty() && saved.endsWith(".png", Qt::CaseInsensitive), "saveImageBytes 扩展名补点号");
    CHECK(QFileInfo(saved).isFile(), "图片文件落盘");
    const QString imgRel = Images::relPath(saved);
    dump("imgRel", imgRel);
    CHECK(imgRel.startsWith(QString::fromUtf8("图片/img_")), "图片相对路径规范");

    // ---------- 构造带标题/加粗/斜体/下划线/表格/图片/中文的正文
    const QString body = QString::fromUtf8(
        "<h2>季度总结</h2>"
        "<p>这是<b>加粗文本</b>、<i>斜体</i>和<u>下划线</u>的测试段落。</p>"
        "<table border=\"1\" cellspacing=\"0\" cellpadding=\"4\">"
        "<tr><th>项目</th><th>数值</th></tr>"
        "<tr><td>收入</td><td>12345</td></tr>"
        "<tr><td>支出</td><td>6789</td></tr></table>"
        "<p align=\"center\"><img src=\"%1\" width=\"320\" height=\"160\" /></p>"
        "<p>结尾段落，含 English Text 与数字 2025。</p>")
        .arg(imgRel.toHtmlEscaped());

    struct Fmt { const char *ext; const char *kind; };
    const Fmt fmts[] = { {"pdf", "pdf"}, {"docx", "docx"}, {"rtf", "rtf"}, {"odt", "odt"} };
    for (const Fmt &fm : fmts) {
        fprintf(stderr, "== 导出 → 导入回读: %s ==\n", fm.ext);
        const QString path = outDir + QString::fromUtf8("/导出测试.") + fm.ext;
        QFile::remove(path);
        QString err;
        bool ok = false;
        if (QByteArray(fm.ext) == "pdf")
            ok = DocExport::writePdf(path, QString::fromUtf8("测试文档标题"), QString::fromUtf8("2025年1月2日 星期四"), body, &err);
        else if (QByteArray(fm.ext) == "docx")
            ok = DocExport::writeDocx(path, QString::fromUtf8("测试文档标题"), QString::fromUtf8("2025年1月2日 星期四"), body, &err);
        else if (QByteArray(fm.ext) == "rtf")
            ok = DocExport::writeRtf(path, QString::fromUtf8("测试文档标题"), QString::fromUtf8("2025年1月2日 星期四"), body, &err);
        else
            ok = DocExport::writeOdt(path, QString::fromUtf8("测试文档标题"), QString::fromUtf8("2025年1月2日 星期四"), body, &err);
        CHECK(ok, (QString("导出成功 ") + fm.ext).toUtf8().constData());
        if (!ok)
            fprintf(stderr, "  err=%s\n", err.toUtf8().constData());
        QFile ef(path);
        if (ef.open(QIODevice::ReadOnly)) {
            QByteArray head = ef.readAll();
            fprintf(stderr, "  size=%lld\n", (long long)head.size());
            if (QByteArray(fm.ext) == "pdf")
                CHECK(head.startsWith("%PDF"), "PDF 文件头 %PDF");
            else if (QByteArray(fm.ext) == "rtf")
                CHECK(head.startsWith("{\\rtf"), "RTF 文件头 {\\rtf");
            else
                CHECK(head.startsWith("PK"), "OOXML/ODF ZIP 文件头");
            if (QByteArray(fm.ext) == "docx")
                CHECK(head.contains("word/media/image"), "DOCX 含 word/media 图片");
            if (QByteArray(fm.ext) == "rtf")
                CHECK(head.contains("\\pict") && head.contains("pngblip"), "RTF 含 \\pict PNG 图片");
            if (QByteArray(fm.ext) == "odt")
                CHECK(head.contains("Pictures/"), "ODT 含 Pictures 图片");
        } else {
            CHECK(false, "导出文件存在");
        }
        const int before = imageCount();
        DocImport::Result r = DocImport::importFile(path);
        fprintf(stderr, "  kind=%s title=%s images+%d\n", r.kind.toUtf8().constData(),
                r.title.toUtf8().constData(), imageCount() - before);
        dump("plain", r.plain);
        dump("html", r.html);
        if (!r.note.isEmpty()) dump("note", r.note);
        CHECK(r.kind == fm.kind, "导入回读类型正确");
        const QString all = r.plain + "\n" + r.html;
        CHECK(r.plain.contains(QString::fromUtf8("季度总结")), "回读含标题「季度总结」");
        CHECK(r.plain.contains(QString::fromUtf8("加粗文本")), "回读含加粗文本");
        CHECK(r.plain.contains(QString::fromUtf8("斜体")), "回读含斜体");
        CHECK(r.plain.contains(QString::fromUtf8("收入")) && r.plain.contains("12345"), "回读含表格内容");
        CHECK(r.plain.contains(QString::fromUtf8("结尾段落")) && r.plain.contains("English Text"), "回读含结尾段落");
        if (QByteArray(fm.ext) == "odt")
            CHECK(all.contains(QString::fromUtf8("测试文档标题")) && all.contains(QString::fromUtf8("2025年1月2日")), "ODT 含标题与元信息");
        if (QByteArray(fm.ext) == "pdf")
            CHECK(r.title.contains(QString::fromUtf8("测试文档标题")), "PDF 回读标题");
        CHECK(r.html.contains("<img"), "回读 HTML 含 <img>");
        CHECK(hasExistingImage(r.html), "回读图片引用可解析到已落盘文件");
        // 加粗/斜体标记（HTML 或 RTF/ODT 的样式）
        if (QByteArray(fm.ext) == "docx" || QByteArray(fm.ext) == "rtf")
            CHECK(r.html.contains("<b>") || r.html.contains("<strong>") || r.html.contains("font-weight"),
                  "回读保留加粗格式");
    }

    // ---------- 外部 PDF
    fprintf(stderr, "== 外部 PDF ==\n");
    {
        // GBK 中文被按 Latin-1 解读后二次写入元数据的典型乱码
        const QString garbled = QString::fromUtf8("8íÂ.docx");
        CHECK(PdfImport::repairMojibake(garbled).contains(QString::fromUtf8("砺")),
              "修复双重编码 PDF 标题乱码（GBK→Latin-1→UTF-8）");
        {
            const QString moji = QString(QChar(0x00c3)) + QChar(0x00a9); // "Ã©"
            const QString got = PdfImport::repairMojibake(moji);
            CHECK(got == QString(QChar(0x00e9)), "修复 UTF-8 被当 Latin-1 的乱码");
        }
        CHECK(PdfImport::repairMojibake(QStringLiteral("Café Notes")) == QStringLiteral("Café Notes"),
              "正常拉丁文标题不被误改");
        // 构造真实 PDF：元数据 /Title 为双重编码乱码，磁盘文件名为正常中文
        QFile src(dataDir + "/sample_en.pdf");
        if (src.open(QIODevice::ReadOnly)) {
            QByteArray pdf = src.readAll();
            pdf.replace("(Sample English PDF)", QString::fromUtf8("8íÂ.docx").toUtf8());
            const QString tmp = QDir::tempPath() + "/八年级数学.docx.pdf";
            QFile out(tmp);
            if (out.open(QIODevice::WriteOnly)) {
                out.write(pdf);
                out.close();
                DocImport::Result r = DocImport::importFile(tmp);
                CHECK_S(r.title == QString::fromUtf8("八年级数学.docx"),
                        QString::fromUtf8("PDF 元数据乱码时回退真实中文文件名（实际：%1）").arg(r.title));
                QFile::remove(tmp);
            }
        }
    }
    {
        DocImport::Result r = DocImport::importFile(dataDir + "/sample_en.pdf");
        dump("plain", r.plain);
        CHECK(r.kind == "pdf", "英文 PDF 类型");
        CHECK(r.plain.contains("Hello PDF Import 2025") && r.plain.contains("Second line"), "英文 PDF 文本");
        CHECK(r.title.contains("Sample English PDF"), "英文 PDF 标题");
    }
    {
        DocImport::Result r = DocImport::importFile(dataDir + "/sample_cn.pdf");
        dump("plain", r.plain);
        CHECK(r.kind == "pdf", "中文 PDF 类型");
        CHECK(r.plain.contains(QString::fromUtf8("你好")) && r.plain.contains(QString::fromUtf8("中文测试示例")), "中文 PDF 文本（UniGB-UCS2-H）");
        CHECK(r.title.contains(QString::fromUtf8("中文示例")), "中文 PDF 标题（UTF-16BE）");
    }
    {
        const int before = imageCount();
        DocImport::Result r = DocImport::importFile(dataDir + "/sample_img.pdf");
        dump("plain", r.plain);
        dump("html", r.html);
        CHECK(r.kind == "pdf" && r.plain.contains("Image in PDF"), "带图 PDF 文本");
        CHECK(r.html.contains("<img") && hasExistingImage(r.html), "带图 PDF 图片提取落盘");
        QRegularExpression imgRe(QStringLiteral("<img[^>]*width=\"(\\d+)\""));
        QRegularExpressionMatchIterator iit = imgRe.globalMatch(r.html);
        bool imgSizeOk = iit.hasNext();
        while (iit.hasNext()) {
            if (iit.next().captured(1).toInt() > 620)
                imgSizeOk = false;
        }
        CHECK(imgSizeOk, "PDF 图片按页面比例限幅（<=620px）");
    }
    {
        DocImport::Result r = DocImport::importFile(dataDir + "/sample_cn.pdf");
        QRegularExpression fsRe(QStringLiteral("font-size:([0-9]+(?:\.[0-9]+)?)px"));
        QRegularExpressionMatchIterator it = fsRe.globalMatch(r.html);
        bool sizeOk = true;
        double maxFs = 0;
        while (it.hasNext()) {
            const double v = it.next().captured(1).toDouble();
            maxFs = qMax(maxFs, v);
            if (v > 40.0 || v < 6.0)
                sizeOk = false;
        }
        CHECK_S(sizeOk, QStringLiteral("PDF 字号归一化且不无限放大（最大 %1px）").arg(maxFs));
        CHECK(!r.title.contains(QChar(0xFFFD)) && r.title.contains(QString::fromUtf8("中文示例")),
              "PDF 中文标题解码无乱码");
    }

    // ---------- 外部 RTF
    fprintf(stderr, "== 外部 RTF ==\n");
    {
        DocImport::Result r = DocImport::importFile(dataDir + "/sample.rtf");
        dump("plain", r.plain);
        dump("html", r.html);
        CHECK(r.kind == "rtf", "RTF 类型");
        CHECK(r.plain.contains(QString::fromUtf8("你好世界")), "RTF GBK 转义解码");
        CHECK(r.plain.contains("Bold") && r.plain.contains("Italic"), "RTF 文本");
        CHECK(r.html.contains("<b>") || r.html.contains("font-weight"), "RTF 加粗保留");
        CHECK(r.plain.contains(QString::fromUtf8("中文")), "RTF \\u Unicode 解码");
    }

    // ---------- 外部 ODT
    fprintf(stderr, "== 外部 ODT ==\n");
    {
        const int before = imageCount();
        DocImport::Result r = DocImport::importFile(dataDir + "/sample.odt");
        dump("plain", r.plain);
        dump("html", r.html);
        CHECK(r.kind == "odt", "ODT 类型");
        CHECK(r.plain.contains(QString::fromUtf8("ODT 示例标题")) && r.plain.contains(QString::fromUtf8("正文段落")), "ODT 文本");
        CHECK(r.plain.contains(QString::fromUtf8("合计")) && r.plain.contains("88"), "ODT 表格");
        CHECK(r.html.contains("<img") && hasExistingImage(r.html), "ODT 图片提取落盘");
        CHECK(r.html.contains("<table"), "ODT 表格转 HTML");
    }

    // ---------- 外部 EPUB
    fprintf(stderr, "== 外部 EPUB ==\n");
    {
        const int before = imageCount();
        DocImport::Result r = DocImport::importFile(dataDir + "/sample.epub");
        dump("plain", r.plain);
        dump("html", r.html);
        CHECK(r.kind == "epub", "EPUB 类型");
        CHECK(r.title == QString::fromUtf8("电子书示例"), "EPUB 标题取 dc:title");
        CHECK(r.plain.contains(QString::fromUtf8("第一章")) && r.plain.contains(QString::fromUtf8("EPUB 正文内容"))
                  && r.plain.contains(QString::fromUtf8("章节最后一行")), "EPUB 章节文本");
        CHECK(r.html.contains("<img") && hasExistingImage(r.html), "EPUB 图片提取落盘");
    }

    // ---------- 外部 PPTX
    fprintf(stderr, "== 外部 PPTX ==\n");
    {
        const int before = imageCount();
        DocImport::Result r = DocImport::importFile(dataDir + "/sample.pptx");
        dump("plain", r.plain);
        dump("html", r.html);
        CHECK(r.kind == "pptx", "PPTX 类型");
        CHECK(r.plain.contains(QString::fromUtf8("PPTX 演示标题")) && r.plain.contains(QString::fromUtf8("数据增长 20%")), "PPTX 文本");
        CHECK(r.html.contains("<img") && hasExistingImage(r.html), "PPTX 图片提取落盘");
    }

    // ---------- CSV / TSV
    fprintf(stderr, "== CSV / TSV ==\n");
    {
        DocImport::Result r = DocImport::importFile(dataDir + "/sample.csv");
        dump("plain", r.plain);
        dump("html", r.html);
        CHECK(r.kind == "csv", "CSV 类型");
        CHECK(r.html.contains("<table") && r.html.contains(QString::fromUtf8("张三")) && r.html.contains(QString::fromUtf8("研发部")), "CSV 转表格");
        CHECK(r.plain.contains(QString::fromUtf8("李四")) && r.plain.contains("2400"), "CSV 数据");
    }
    {
        DocImport::Result r = DocImport::importFile(dataDir + "/sample.tsv");
        dump("html", r.html);
        CHECK(r.kind == "csv" && r.html.contains(QString::fromUtf8("苹果")) && r.html.contains("<table"), "TSV 转表格");
    }

    // ---------- 旧版二进制格式提示
    fprintf(stderr, "== 旧版格式 ==\n");
    {
        DocImport::Result r = DocImport::importFile(dataDir + "/legacy.doc");
        dump("note", r.note);
        CHECK(r.kind == "empty" && r.note.contains(QString::fromUtf8("另存为")), "legacy .doc 给出另存提示");
    }

    // ---------- Markdown / HTML 带图导入
    fprintf(stderr, "== Markdown 带图导入 ==\n");
    {
        const int before = imageCount();
        DocImport::Result r = DocImport::importFile(dataDir + QString::fromUtf8("/notes/带图笔记.md"));
        dump("plain", r.plain);
        CHECK(r.kind == "md" && r.isMarkdown, "MD 类型");
        CHECK(r.plain.startsWith(QString::fromUtf8("# 带图笔记")), "MD 标题文本");
        CHECK(r.plain.contains(QString::fromUtf8("图片/img_")) && !r.plain.contains("](sample.png)"), "MD 图片改写为仓库相对路径");
        CHECK(hasExistingImage(r.plain), "MD 关联图片入库");
        CHECK(r.plain.contains(QString::fromUtf8("加粗")), "MD 正文保留");
    }
    fprintf(stderr, "== HTML 带图导入（data URI） ==\n");
    {
        const int before = imageCount();
        DocImport::Result r = DocImport::importFile(dataDir + "/notes/page.html");
        dump("html", r.html);
        CHECK(r.kind == "html", "HTML 类型");
        CHECK(r.html.contains(QString::fromUtf8("图片/img_")) && !r.html.contains("data:image"), "HTML data URI 图片入库改写");
        CHECK(r.html.contains(QString::fromUtf8("HTML 带图标题")) && r.html.contains("<b>"), "HTML 标题与加粗");
        CHECK(hasExistingImage(r.html), "HTML 内嵌图片落盘");
    }
    fprintf(stderr, "== HTML 相对路径图片导入 ==\n");
    {
        const int before = imageCount();
        DocImport::Result r = DocImport::importFile(dataDir + "/notes/rel.html");
        dump("html", r.html);
        CHECK(r.kind == "html" && r.html.contains(QString::fromUtf8("图片/img_")), "HTML 相对路径图片入库改写");
        CHECK(hasExistingImage(r.html), "HTML 相对图片落盘");
    }

    // ---------- 导出→导入样式保真（字号/颜色/粗斜体/下划线/底纹/对齐/表格/图片）
    fprintf(stderr, "== 导出再导入样式保真 ==\n");
    {
        const QString styleDir = outDir + "/style";
        QDir().mkpath(styleDir);
        Images::setBaseDir(styleDir + "/work");
        QImage img(160, 80, QImage::Format_ARGB32);
        img.fill(QColor(235, 244, 255));
        QByteArray png;
        QBuffer buf(&png);
        buf.open(QIODevice::WriteOnly);
        img.save(&buf, "PNG");
        const QString imgRel = Images::relPath(Images::saveImageBytes(png, "png"));

        QString body;
        body += QString::fromUtf8("<h1 style=\"font-size:20pt;color:#1f6feb;\">样式保真标题</h1>");
        body += QString::fromUtf8("<p style=\"text-align:center;background-color:#fff3cd;\">居中带底纹段落</p>");
        body += QString::fromUtf8("<p><b>加粗</b><i>斜体</i><u>下划线</u>"
                                  "<span style=\"color:#c0392b;font-size:16pt;\">红色大字</span></p>");
        body += QString::fromUtf8("<table border=\"1\" cellspacing=\"0\" cellpadding=\"4\">"
                                  "<tr><th style=\"background-color:#dbe9f7;\">项目</th><th>数值</th><th>备注</th></tr>"
                                  "<tr><td>收入</td><td>12345</td><td>同比增长</td></tr>"
                                  "<tr><td>支出</td><td>6789</td><td>控制良好</td></tr></table>");
        body += QString::fromUtf8("<p align=\"center\"><img src=\"%1\" width=\"160\" height=\"80\"/></p>").arg(imgRel);
        const QString title = QString::fromUtf8("样式保真");
        const QString meta = QString::fromUtf8("2025年1月2日 星期四");

        struct Fmt { const char *ext; bool (*fn)(const QString&, const QString&, const QString&, const QString&, QString*); };
        const Fmt fmts[] = {
            {"docx", DocExport::writeDocx},
            {"rtf", DocExport::writeRtf},
            {"odt", DocExport::writeOdt},
            {"pdf", DocExport::writePdf},
        };
        for (const Fmt &f : fmts) {
            const QString path = styleDir + "/style." + f.ext;
            QString err;
            CHECK_S(f.fn(path, title, meta, body, &err), QString::fromUtf8("%1 样式文档导出").arg(f.ext));
            DocImport::Result r = DocImport::importFile(path);
            const QString h = r.html;
            const QString tag = QString::fromUtf8("%1 回读").arg(f.ext);
            CHECK_S(r.kind != "empty" && r.plain.contains(QString::fromUtf8("样式保真")), tag + QString::fromUtf8(" 正文"));
            CHECK_S(h.contains(QString::fromUtf8("红")) && h.contains("#c0392b", Qt::CaseInsensitive), tag + QString::fromUtf8(" 含彩色文字"));
            const bool hasPtSize = h.contains(QRegularExpression(QStringLiteral("font-size:(?:15|16|19|20|24|38)(?:\.[0-9]+)?pt")));
            const bool hasPxSize = h.contains(QRegularExpression(QStringLiteral("font-size:(?:1[7-9]|[2-9][0-9])(?:\.[0-9]+)?px")));
            CHECK_S(hasPtSize || hasPxSize, tag + QString::fromUtf8(" 保留字号"));
            CHECK_S(h.contains(QRegularExpression(QStringLiteral("#[0-9a-fA-F]{6}")))
                      && (h.contains("#c0392b", Qt::CaseInsensitive) || h.contains("#1f6feb", Qt::CaseInsensitive)),
                  tag + QString::fromUtf8(" 保留颜色"));
            CHECK_S(h.contains("font-weight:700") || h.contains("<b>"), tag + QString::fromUtf8(" 保留加粗"));
            CHECK_S(h.contains("font-style:italic") || h.contains("<i>"), tag + QString::fromUtf8(" 保留斜体"));
            CHECK_S(h.contains("text-decoration:underline") || h.contains("<u>"), tag + QString::fromUtf8(" 保留下划线"));
            CHECK_S(h.contains("background-color:"), tag + QString::fromUtf8(" 保留底纹"));
            CHECK_S(h.contains("text-align:center") || h.contains("align=\"center\""), tag + QString::fromUtf8(" 保留居中"));
            CHECK_S(h.contains("<table"), tag + QString::fromUtf8(" 保留表格"));
            CHECK_S(h.contains(QString::fromUtf8("收入")) && h.contains("12345")
                      && h.contains(QString::fromUtf8("同比增长")), tag + QString::fromUtf8(" 表格内容完整"));
            CHECK_S(h.contains("<img") && hasExistingImage(h), tag + QString::fromUtf8(" 图片可解析"));
        }
        Images::setBaseDir(outDir + "/work");
    }

    fprintf(stderr, "=== %s (failures=%d) ===\n", failures == 0 ? "ALL PASSED" : "FAILED", failures);
    return failures == 0 ? 0 : 1;
}
