#include "docexport.h"
#include "images.h"

#include <QBuffer>
#include <QByteArray>
#include <QColor>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFont>
#include <QImage>
#include <QMap>
#include <QPageLayout>
#include <QPageSize>
#include <QPdfWriter>
#include <QRegularExpression>
#include <QSaveFile>
#include <QTextBlock>
#include <QTextBlockFormat>
#include <QTextCharFormat>
#include <QTextCodec>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextDocumentWriter>
#include <QTextFragment>
#include <QTextFrame>
#include <QTextFrameFormat>
#include <QTextImageFormat>
#include <QTextLength>
#include <QTextTable>
#include <QTextTableFormat>
#include <QUrl>
#include <QVector>
#include <zlib.h>

#include <cmath>

namespace DocExport {
namespace {

// 自绘资源加载：正文里的 "图片/xxx.png"、file:// 与 data URI 都能在导出时取到图片
class ExportDocument : public QTextDocument {
public:
    explicit ExportDocument(QObject *parent = nullptr) : QTextDocument(parent) {}
protected:
    QVariant loadResource(int type, const QUrl &name) override
    {
        if (type == QTextDocument::ImageResource) {
            QString src = name.toDisplayString();
            if (src.contains('%'))
                src = QUrl::fromPercentEncoding(name.toEncoded());
            QImage img = Images::loadImage(src);
            if (!img.isNull())
                return QVariant(img);
            if (name.isLocalFile()) {
                QImage local(name.toLocalFile());
                if (!local.isNull())
                    return QVariant(local);
            }
            return QVariant(QImage());
        }
        return QTextDocument::loadResource(type, name);
    }
};

// 把 style 段里的 px 换算成 pt，保证导出/打印尺寸与编辑器一致
QString pxToPtStyle(const QString &html)
{
    if (html.isEmpty())
        return html;
    static const QRegularExpression segRe(
        QStringLiteral("(<style\\b[^>]*>.*?</style>|style\\s*=\\s*\"[^\"]*\"|style\\s*=\\s*'[^']*')"),
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::DotMatchesEverythingOption);
    static const QRegularExpression pxRe(QStringLiteral("(?<![\\w.])(-?\\d+(?:\\.\\d+)?)px\\b"));
    QString out;
    int last = 0;
    QRegularExpressionMatchIterator it = segRe.globalMatch(html);
    while (it.hasNext()) {
        QRegularExpressionMatch m = it.next();
        out += html.mid(last, m.capturedStart() - last);
        const QString seg = m.captured(0);
        QString rep;
        int p = 0;
        QRegularExpressionMatchIterator it2 = pxRe.globalMatch(seg);
        while (it2.hasNext()) {
            QRegularExpressionMatch m2 = it2.next();
            rep += seg.mid(p, m2.capturedStart() - p);
            double v = m2.captured(1).toDouble();
            rep += (v == 0 ? QStringLiteral("0pt") : QString::number(v * 0.75) + QStringLiteral("pt"));
            p = m2.capturedEnd();
        }
        rep += seg.mid(p);
        out += rep;
        last = m.capturedEnd();
    }
    out += html.mid(last);
    return out;
}

QString composeInternal(const QString &title, const QString &meta, const QString &bodyHtml)
{
    QString full;
    const QString t = title.trimmed();
    const QString m = meta.trimmed();
    if (!t.isEmpty()) {
        full += QStringLiteral("<h1 style=\"font-size:19pt;font-weight:700;margin:0 0 4pt 0;\">%1</h1>")
                    .arg(t.toHtmlEscaped());
    }
    if (!m.isEmpty()) {
        full += QStringLiteral("<p style=\"font-size:9pt;color:#6b6b6b;margin:0 0 8pt 0;\">%1</p>")
                    .arg(m.toHtmlEscaped());
    }
    if (!full.isEmpty())
        full += QStringLiteral("<hr style=\"margin:0 0 10pt 0;\" />");
    full += bodyHtml.trimmed().isEmpty() ? QStringLiteral("<p></p>") : bodyHtml;
    return full;
}

void setupExportDocument(ExportDocument &doc, const QString &title, const QString &meta,
                         const QString &bodyHtml)
{
    doc.setDefaultFont(QFont(QStringLiteral("Microsoft YaHei"), 10));
    doc.setDocumentMargin(0);
    doc.setMetaInformation(QTextDocument::DocumentTitle, title);
    doc.setHtml(pxToPtStyle(composeInternal(title, meta, bodyHtml)));
}

void capImageWidths(QTextDocument &doc, int maxWidth)
{
    for (QTextBlock b = doc.begin(); b.isValid(); b = b.next()) {
        for (QTextBlock::iterator it = b.begin(); !it.atEnd(); ++it) {
            QTextFragment fr = it.fragment();
            if (!fr.isValid() || !fr.charFormat().isImageFormat())
                continue;
            QTextImageFormat f = fr.charFormat().toImageFormat();
            int w = int(f.width());
            int h = int(f.height());
            if (w > maxWidth && w > 0) {
                f.setWidth(maxWidth);
                f.setHeight(qMax(1, h * maxWidth / w));
                QTextCursor c(&doc);
                c.setPosition(fr.position());
                c.setPosition(fr.position() + fr.length(), QTextCursor::KeepAnchor);
                c.setCharFormat(f);
            }
        }
    }
}

bool loadImageBytes(const QString &srcIn, QByteArray *raw, QString *ext)
{
    if (!raw || !ext)
        return false;
    QString src = srcIn.trimmed();
    while (src.size() >= 2 && ((src.startsWith('"') && src.endsWith('"'))
                               || (src.startsWith('\'') && src.endsWith('\''))))
        src = src.mid(1, src.size() - 2).trimmed();
    if (src.isEmpty())
        return false;
    if (src.startsWith("data:", Qt::CaseInsensitive)) {
        QString mime;
        if (!Images::decodeDataUri(src, raw, &mime))
            return false;
        QString ml = mime.toLower();
        if (ml.contains("png")) *ext = QStringLiteral("png");
        else if (ml.contains("jpeg") || ml.contains("jpg")) *ext = QStringLiteral("jpg");
        else if (ml.contains("gif")) *ext = QStringLiteral("gif");
        else if (ml.contains("bmp")) *ext = QStringLiteral("bmp");
        else if (ml.contains("webp")) *ext = QStringLiteral("webp");
        else *ext = QStringLiteral("png");
        return !raw->isEmpty();
    }
    QString path = Images::resolvePath(src);
    if (path.isEmpty()) {
        if (src.startsWith("file:", Qt::CaseInsensitive)) {
            QString lf = QUrl(src).toLocalFile();
            if (!lf.isEmpty() && QFileInfo(lf).isFile())
                path = lf;
        } else if (QFileInfo::exists(src)) {
            path = src;
        }
    }
    if (path.isEmpty())
        return false;
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return false;
    *raw = f.readAll();
    *ext = QFileInfo(path).suffix().toLower();
    if (*ext == "jpeg")
        *ext = QStringLiteral("jpg");
    return !raw->isEmpty();
}

// 转成 Word 常用格式；未知格式（webp/svg/tiff 等）转 PNG
bool normalizeWordImage(const QByteArray &in, QString ext, QByteArray *out, QString *outExt)
{
    if (ext == "png" || ext == "jpg" || ext == "gif" || ext == "bmp") {
        *out = in;
        *outExt = ext;
        return !out->isEmpty();
    }
    QImage img;
    if (!img.loadFromData(in) || img.isNull())
        return false;
    QByteArray png;
    QBuffer buf(&png);
    buf.open(QIODevice::WriteOnly);
    if (!img.save(&buf, "PNG"))
        return false;
    buf.close();
    *out = png;
    *outExt = QStringLiteral("png");
    return true;
}

// ---------------------------------------------------------------- ZIP

void put16(QByteArray &b, quint16 v)
{
    b.append(char(v & 0xff));
    b.append(char((v >> 8) & 0xff));
}

void put32(QByteArray &b, quint32 v)
{
    b.append(char(v & 0xff));
    b.append(char((v >> 8) & 0xff));
    b.append(char((v >> 16) & 0xff));
    b.append(char((v >> 24) & 0xff));
}

struct ZipWriter {
    QByteArray out, central;
    quint16 count = 0;

    void add(const QString &name, const QByteArray &data)
    {
        const QByteArray nb = name.toUtf8();
        quint32 crc = crc32(0L, Z_NULL, 0);
        crc = crc32(crc, reinterpret_cast<const Bytef *>(data.constData()), (uInt)data.size());
        const quint32 offset = (quint32)out.size();
        put32(out, 0x04034b50);
        put16(out, 20);
        put16(out, 0x0800);
        put16(out, 0);
        put16(out, 0);
        put16(out, 0);
        put32(out, crc);
        put32(out, (quint32)data.size());
        put32(out, (quint32)data.size());
        put16(out, (quint16)nb.size());
        put16(out, 0);
        out += nb;
        out += data;

        put32(central, 0x02014b50);
        put16(central, 20);
        put16(central, 20);
        put16(central, 0x0800);
        put16(central, 0);
        put16(central, 0);
        put16(central, 0);
        put32(central, crc);
        put32(central, (quint32)data.size());
        put32(central, (quint32)data.size());
        put16(central, (quint16)nb.size());
        put16(central, 0);
        put16(central, 0);
        put16(central, 0);
        put16(central, 0);
        put32(central, 0);
        put32(central, offset);
        central += nb;
        ++count;
    }

    QByteArray finish()
    {
        QByteArray z = out + central;
        put32(z, 0x06054b50);
        put16(z, 0);
        put16(z, 0);
        put16(z, count);
        put16(z, count);
        put32(z, (quint32)central.size());
        put32(z, (quint32)out.size());
        put16(z, 0);
        return z;
    }
};

bool writeZipFile(const QString &path, ZipWriter &w)
{
    QSaveFile f(path);
    f.setDirectWriteFallback(true);
    if (!f.open(QIODevice::WriteOnly))
        return false;
    f.write(w.finish());
    return f.commit();
}

// ---------------------------------------------------------------- PDF

// ---------------------------------------------------------------- DOCX

struct DocxBuilder {
    const QTextDocument &doc;
    QString body;
    QVector<QByteArray> media;
    QStringList mediaExts;
    QMap<QString, int> imageIndex; // md5+ext -> media index
    QStringList relXml;
    int nextRid = 1;
    int nextDocPr = 1;

    explicit DocxBuilder(const QTextDocument &d) : doc(d) {}

    static QString esc(const QString &s)
    {
        return s.toHtmlEscaped();
    }

    QString addImage(const QString &src, double w, double h)
    {
        QByteArray raw;
        QString ext;
        if (!loadImageBytes(src, &raw, &ext))
            return QString();
        QByteArray norm;
        QString useExt;
        if (!normalizeWordImage(raw, ext, &norm, &useExt))
            return QString();
        QImage probe;
        probe.loadFromData(norm);
        if (w <= 0)
            w = probe.width() > 0 ? probe.width() : 420;
        if (h <= 0)
            h = probe.height() > 0 ? probe.height() : 280;
        const double maxW = 600.0, maxH = 760.0;
        if (w > maxW) {
            h = h * maxW / w;
            w = maxW;
        }
        if (h > maxH) {
            w = w * maxH / h;
            h = maxH;
        }
        const QString key = QString::fromLatin1(QCryptographicHash::hash(norm, QCryptographicHash::Md5).toHex())
                            + "." + useExt;
        int idx = imageIndex.value(key, -1);
        if (idx < 0) {
            idx = media.size();
            media.append(norm);
            mediaExts.append(useExt);
            const QString rid = QStringLiteral("rId%1").arg(nextRid++);
            const QString target = QStringLiteral("media/image%1.%2").arg(idx + 1).arg(useExt);
            relXml.append(QStringLiteral("<Relationship Id=\"%1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/image\" Target=\"%2\"/>")
                              .arg(rid, target));
            imageIndex.insert(key, idx);
            // 记录 rId：以 idx 映射到 relXml 中的顺序即可，重新计算
        }
        // 由于同一 key 复用，rId 通过重新推导：relXml 的第 idx 项（如果图片按添加顺序追加）
        QString rid = ridForIndex(idx);
        const qint64 cx = qint64(w * 9525.0 + 0.5);
        const qint64 cy = qint64(h * 9525.0 + 0.5);
        const int pid = nextDocPr++;
        const QString name = QStringLiteral("image%1.%2").arg(idx + 1).arg(useExt);
        return QStringLiteral(
                   "<w:r><w:drawing><wp:inline distT=\"0\" distB=\"0\" distL=\"0\" distR=\"0\">"
                   "<wp:extent cx=\"%1\" cy=\"%2\"/><wp:effectExtent l=\"0\" t=\"0\" r=\"0\" b=\"0\"/>"
                   "<wp:docPr id=\"%3\" name=\"图片 %3\"/>"
                   "<wp:cNvGraphicFramePr><a:graphicFrameLocks noChangeAspect=\"1\"/></wp:cNvGraphicFramePr>"
                   "<a:graphic><a:graphicData uri=\"http://schemas.openxmlformats.org/drawingml/2006/picture\">"
                   "<pic:pic><pic:nvPicPr><pic:cNvPr id=\"%3\" name=\"%4\"/><pic:cNvPicPr/></pic:nvPicPr>"
                   "<pic:blipFill><a:blip r:embed=\"%5\"/><a:stretch><a:fillRect/></a:stretch></pic:blipFill>"
                   "<pic:spPr><a:xfrm><a:off x=\"0\" y=\"0\"/><a:ext cx=\"%1\" cy=\"%2\"/></a:xfrm>"
                   "<a:prstGeom prst=\"rect\"><a:avLst/></a:prstGeom></pic:spPr></pic:pic>"
                   "</a:graphicData></a:graphic></wp:inline></w:drawing></w:r>")
            .arg(cx).arg(cy).arg(pid).arg(esc(name), rid);
    }

    QString ridForIndex(int idx) const
    {
        // 添加顺序与 relXml 顺序一致，但 imageIndex 的 index 即 media 顺序
        // 解析第 idx 条关系里的 Id
        const QString &rel = relXml.at(idx);
        const int a = rel.indexOf("Id=\"") + 4;
        const int b = rel.indexOf('"', a);
        return rel.mid(a, b - a);
    }

    QString runProps(const QTextCharFormat &cf) const
    {
        QString rPr;
        const QString fam = cf.fontFamily();
        if (!fam.isEmpty())
            rPr += QStringLiteral("<w:rFonts w:ascii=\"%1\" w:hAnsi=\"%1\" w:eastAsia=\"%1\"/>").arg(esc(fam));
        if (cf.fontWeight() >= QFont::Bold)
            rPr += QStringLiteral("<w:b/>");
        if (cf.fontItalic())
            rPr += QStringLiteral("<w:i/>");
        if (cf.fontUnderline())
            rPr += QStringLiteral("<w:u w:val=\"single\"/>");
        if (cf.fontStrikeOut())
            rPr += QStringLiteral("<w:strike/>");
        const qreal pt = cf.fontPointSize();
        int half = pt > 0 ? int(pt * 2.0 + 0.5) : 0;
        if (half < 8 || half > 200)
            half = 0;
        if (half > 0) {
            rPr += QStringLiteral("<w:sz w:val=\"%1\"/><w:szCs w:val=\"%1\"/>").arg(half);
        }
        if (cf.foreground().style() != Qt::NoBrush && cf.foreground().color().isValid()) {
            QColor c = cf.foreground().color();
            if (c.red() != 0 || c.green() != 0 || c.blue() != 0)
                rPr += QStringLiteral("<w:color w:val=\"%1\"/>").arg(c.name(QColor::HexRgb).mid(1).toUpper());
        }
        if (cf.background().style() != Qt::NoBrush && cf.background().color().isValid()) {
            QColor c = cf.background().color();
            if (c.alpha() != 0)
                rPr += QStringLiteral("<w:shd w:val=\"clear\" w:color=\"auto\" w:fill=\"%1\"/>")
                           .arg(c.name(QColor::HexRgb).mid(1).toUpper());
        }
        return rPr.isEmpty() ? QString() : QStringLiteral("<w:rPr>%1</w:rPr>").arg(rPr);
    }

    QString textRuns(const QTextFragment &fr) const
    {
        const QTextCharFormat cf = fr.charFormat();
        const QString rPr = runProps(cf);
        const QString text = fr.text();
        if (text.isEmpty())
            return QString();
        QString bodyRuns;
        QString cur;
        auto flushText = [&]() {
            if (!cur.isEmpty()) {
                bodyRuns += QStringLiteral("<w:t xml:space=\"preserve\">%1</w:t>").arg(esc(cur));
                cur.clear();
            }
        };
        for (int i = 0; i < text.size(); ++i) {
            QChar ch = text.at(i);
            if (ch == '\n' || ch == QChar(0x2028)) {
                flushText();
                bodyRuns += QStringLiteral("<w:br/>");
            } else if (ch == '\t') {
                flushText();
                bodyRuns += QStringLiteral("<w:tab/>");
            } else {
                cur += ch;
            }
        }
        flushText();
        if (bodyRuns.isEmpty())
            return QString();
        return QStringLiteral("<w:r>%1%2</w:r>").arg(rPr, bodyRuns);
    }

    QString blockXml(const QTextBlock &b)
    {
        const QTextBlockFormat bf = b.blockFormat();
        QString pPr;
        const int heading = bf.headingLevel();
        if (heading >= 1 && heading <= 4) {
            pPr += QStringLiteral("<w:pStyle w:val=\"Heading%1\"/><w:outlineLvl w:val=\"%2\"/>")
                       .arg(heading).arg(heading - 1);
        }
        switch (bf.alignment() & Qt::AlignHorizontal_Mask) {
        case Qt::AlignHCenter: pPr += QStringLiteral("<w:jc w:val=\"center\"/>"); break;
        case Qt::AlignRight: pPr += QStringLiteral("<w:jc w:val=\"right\"/>"); break;
        case Qt::AlignJustify: pPr += QStringLiteral("<w:jc w:val=\"both\"/>"); break;
        default: break;
        }
        if (bf.indent() > 0)
            pPr += QStringLiteral("<w:ind w:left=\"%1\"/>").arg(bf.indent() * 360);
        if (heading == 0)
            pPr += QStringLiteral("<w:spacing w:after=\"120\" w:line=\"340\" w:lineRule=\"auto\"/>");
        QString runs;
        for (QTextBlock::iterator it = b.begin(); !it.atEnd(); ++it) {
            const QTextFragment fr = it.fragment();
            if (!fr.isValid())
                continue;
            if (fr.charFormat().isImageFormat()) {
                QTextImageFormat img = fr.charFormat().toImageFormat();
                runs += addImage(img.name(), img.width(), img.height());
            } else {
                runs += textRuns(fr);
            }
        }
        if (runs.isEmpty())
            return pPr.isEmpty() ? QStringLiteral("<w:p/>")
                                 : QStringLiteral("<w:p><w:pPr>%1</w:pPr></w:p>").arg(pPr);
        return QStringLiteral("<w:p>%1%2</w:p>")
            .arg(pPr.isEmpty() ? QString() : QStringLiteral("<w:pPr>%1</w:pPr>").arg(pPr), runs);
    }

    QString cellXml(const QTextTableCell &cell, int width)
    {
        QString inner;
        const int lastPos = cell.lastCursorPosition().position();
        QTextBlock b = cell.firstCursorPosition().block();
        int guard = 0;
        bool any = false;
        while (b.isValid() && guard++ < 10000) {
            if (b.position() > lastPos && any)
                break;
            inner += blockXml(b);
            any = true;
            QTextBlock nx = b.next();
            if (!nx.isValid() || nx.position() > lastPos)
                break;
            b = nx;
        }
        if (inner.isEmpty())
            inner = QStringLiteral("<w:p/>");
        return QStringLiteral("<w:tc><w:tcPr><w:tcW w:w=\"%1\" w:type=\"dxa\"/></w:tcPr>%2</w:tc>")
            .arg(width).arg(inner);
    }

    QString tableXml(QTextTable *tbl)
    {
        const int rows = tbl->rows();
        const int cols = qMax(1, tbl->columns());
        const QTextTableFormat fmt = tbl->format();
        // 宽度：百分比 → pct(5000=100%)，固定像素 → dxa(1px=15twip)
        int totalW = 9000;
        QString widthXml = QStringLiteral("<w:tblW w:w=\"9000\" w:type=\"dxa\"/>");
        if (fmt.width().type() == QTextLength::PercentageLength) {
            const int pct = qBound(10, qRound(fmt.width().rawValue() * 50), 10000);
            widthXml = QStringLiteral("<w:tblW w:w=\"%1\" w:type=\"pct\"/>").arg(pct);
            totalW = qRound(9000.0 * pct / 5000.0);
        } else if (fmt.width().type() == QTextLength::FixedLength && fmt.width().rawValue() > 0) {
            totalW = qBound(600, qRound(fmt.width().rawValue() * 15), 60000);
            widthXml = QStringLiteral("<w:tblW w:w=\"%1\" w:type=\"dxa\"/>").arg(totalW);
        }
        const int colW = totalW / cols;
        // 边框磅值：OOXML w:sz 单位为 1/8 pt
        const double borderPt = fmt.border();
        const int borderSz = borderPt > 0 ? qBound(2, qRound(borderPt * 8), 96) : 0;
        const QColor bc = fmt.borderBrush().color().isValid() ? fmt.borderBrush().color() : QColor(0xBF, 0xBF, 0xBF);
        const QString borderHex = bc.name(QColor::HexRgb).mid(1).toUpper();
        const int bs = fmt.borderStyle();
        QString wordStyle = QStringLiteral("single");
        if (bs == QTextFrameFormat::BorderStyle_Dashed) wordStyle = QStringLiteral("dashed");
        else if (bs == QTextFrameFormat::BorderStyle_Dotted) wordStyle = QStringLiteral("dotted");
        else if (bs == QTextFrameFormat::BorderStyle_Double) wordStyle = QStringLiteral("double");
        const QString borderVal = borderSz > 0 && bs != QTextFrameFormat::BorderStyle_None ? wordStyle
                                                                                           : QStringLiteral("none");
        auto oneBorder = [&](const char *side) {
            return QStringLiteral("<w:%1 w:val=\"%2\" w:sz=\"%3\" w:space=\"0\" w:color=\"%4\"/>")
                .arg(QLatin1String(side), borderVal)
                .arg(borderSz)
                .arg(borderHex);
        };
        const int padTwips = qBound(0, qRound(fmt.cellPadding() * 15), 600);
        QString x = QStringLiteral("<w:tbl><w:tblPr>%1<w:tblBorders>").arg(widthXml);
        for (const char *side : {"top", "left", "bottom", "right", "insideH", "insideV"})
            x += oneBorder(side);
        x += QStringLiteral("</w:tblBorders><w:tblCellMar>")
             + QStringLiteral("<w:top w:w=\"%1\" w:type=\"dxa\"/><w:left w:w=\"%1\" w:type=\"dxa\"/>"
                              "<w:bottom w:w=\"%1\" w:type=\"dxa\"/><w:right w:w=\"%1\" w:type=\"dxa\"/>")
                   .arg(padTwips)
             + QStringLiteral("</w:tblCellMar></w:tblPr><w:tblGrid>");
        for (int c = 0; c < cols; ++c)
            x += QStringLiteral("<w:gridCol w:w=\"%1\"/>").arg(colW);
        x += QStringLiteral("</w:tblGrid>");
        for (int r = 0; r < rows; ++r) {
            QString rowPr;
            if (rows > 0 && cols > 0) {
                QTextTableCell c0 = tbl->cellAt(r, 0);
                if (c0.isValid()) {
                    const QTextBlockFormat bf = c0.firstCursorPosition().blockFormat();
                    const int ht = bf.lineHeightType();
                    if (ht == QTextBlockFormat::FixedHeight || ht == QTextBlockFormat::MinimumHeight) {
                        const int hTwips = qBound(0, qRound(bf.lineHeight(14.0, 1.0) * 15), 9000);
                        if (hTwips > 0)
                            rowPr = QStringLiteral("<w:trPr><w:trHeight w:val=\"%1\" w:hRule=\"%2\"/></w:trPr>")
                                        .arg(hTwips)
                                        .arg(ht == QTextBlockFormat::FixedHeight ? QStringLiteral("exact")
                                                                                 : QStringLiteral("atLeast"));
                    }
                }
            }
            x += QStringLiteral("<w:tr>") + rowPr;
            for (int c = 0; c < cols; ++c) {
                if (c < tbl->columns()) {
                    QTextTableCell cell = tbl->cellAt(r, c);
                    if (cell.isValid())
                        x += cellXml(cell, colW);
                    else
                        x += QStringLiteral("<w:tc><w:p/></w:tc>");
                } else {
                    x += QStringLiteral("<w:tc><w:p/></w:tc>");
                }
            }
            x += QStringLiteral("</w:tr>");
        }
        x += QStringLiteral("</w:tbl>");
        return x;
    }

    void walkFrame(QTextFrame *frame)
    {
        if (!frame)
            return;
        for (QTextFrame::iterator it = frame->begin(); !it.atEnd(); ++it) {
            QTextFrame *child = it.currentFrame();
            if (child) {
                if (QTextTable *tbl = qobject_cast<QTextTable *>(child))
                    body += tableXml(tbl);
                else
                    walkFrame(child);
            } else {
                QTextBlock b = it.currentBlock();
                if (b.isValid())
                    body += blockXml(b);
            }
        }
    }

    bool finish(const QString &path, const QString &title)
    {
        walkFrame(doc.rootFrame());
        if (body.isEmpty())
            body = QStringLiteral("<w:p/>");

        QString docXml = QStringLiteral(
                             "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
                             "<w:document xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\" "
                             "xmlns:r=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships\" "
                             "xmlns:wp=\"http://schemas.openxmlformats.org/drawingml/2006/wordprocessingDrawing\" "
                             "xmlns:a=\"http://schemas.openxmlformats.org/drawingml/2006/main\" "
                             "xmlns:pic=\"http://schemas.openxmlformats.org/drawingml/2006/picture\">"
                             "<w:body>%1<w:sectPr><w:pgSz w:w=\"11906\" w:h=\"16838\"/>"
                             "<w:pgMar w:top=\"1134\" w:right=\"1134\" w:bottom=\"1134\" w:left=\"1134\" "
                             "w:header=\"851\" w:footer=\"992\" w:gutter=\"0\"/></w:sectPr></w:body></w:document>")
                             .arg(body);

        QString styles = QStringLiteral(
            "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
            "<w:styles xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\">"
            "<w:docDefaults><w:rPrDefault><w:rPr>"
            "<w:rFonts w:ascii=\"Microsoft YaHei\" w:hAnsi=\"Microsoft YaHei\" w:eastAsia=\"Microsoft YaHei\" w:cs=\"Microsoft YaHei\"/>"
            "<w:sz w:val=\"22\"/><w:szCs w:val=\"22\"/></w:rPr></w:rPrDefault>"
            "<w:pPrDefault><w:pPr><w:spacing w:after=\"120\" w:line=\"340\" w:lineRule=\"auto\"/></w:pPr></w:pPrDefault>"
            "</w:docDefaults>"
            "<w:style w:type=\"paragraph\" w:default=\"1\" w:styleId=\"Normal\"><w:name w:val=\"Normal\"/></w:style>"
            "<w:style w:type=\"paragraph\" w:styleId=\"Heading1\"><w:name w:val=\"heading 1\"/><w:basedOn w:val=\"Normal\"/>"
            "<w:next w:val=\"Normal\"/><w:pPr><w:keepNext/><w:spacing w:before=\"240\" w:after=\"120\"/><w:outlineLvl w:val=\"0\"/></w:pPr>"
            "<w:rPr><w:b/><w:sz w:val=\"36\"/><w:szCs w:val=\"36\"/></w:rPr></w:style>"
            "<w:style w:type=\"paragraph\" w:styleId=\"Heading2\"><w:name w:val=\"heading 2\"/><w:basedOn w:val=\"Normal\"/>"
            "<w:next w:val=\"Normal\"/><w:pPr><w:keepNext/><w:spacing w:before=\"200\" w:after=\"100\"/><w:outlineLvl w:val=\"1\"/></w:pPr>"
            "<w:rPr><w:b/><w:sz w:val=\"30\"/><w:szCs w:val=\"30\"/></w:rPr></w:style>"
            "<w:style w:type=\"paragraph\" w:styleId=\"Heading3\"><w:name w:val=\"heading 3\"/><w:basedOn w:val=\"Normal\"/>"
            "<w:next w:val=\"Normal\"/><w:pPr><w:keepNext/><w:spacing w:before=\"160\" w:after=\"80\"/><w:outlineLvl w:val=\"2\"/></w:pPr>"
            "<w:rPr><w:b/><w:sz w:val=\"26\"/><w:szCs w:val=\"26\"/></w:rPr></w:style>"
            "<w:style w:type=\"paragraph\" w:styleId=\"Heading4\"><w:name w:val=\"heading 4\"/><w:basedOn w:val=\"Normal\"/>"
            "<w:next w:val=\"Normal\"/><w:pPr><w:keepNext/><w:spacing w:before=\"140\" w:after=\"70\"/><w:outlineLvl w:val=\"3\"/></w:pPr>"
            "<w:rPr><w:b/><w:sz w:val=\"24\"/><w:szCs w:val=\"24\"/></w:rPr></w:style>"
            "</w:styles>");

        QString types = QStringLiteral(
            "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
            "<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\">"
            "<Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/>"
            "<Default Extension=\"xml\" ContentType=\"application/xml\"/>");
        QString seenExt;
        for (const QString &e : mediaExts) {
            if (seenExt.contains("," + e + ","))
                continue;
            seenExt += "," + e + ",";
            QString mime = "image/png";
            if (e == "jpg") mime = "image/jpeg";
            else if (e == "gif") mime = "image/gif";
            else if (e == "bmp") mime = "image/bmp";
            types += QStringLiteral("<Default Extension=\"%1\" ContentType=\"%2\"/>").arg(e, mime);
        }
        types += QStringLiteral(
            "<Override PartName=\"/word/document.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.document.main+xml\"/>"
            "<Override PartName=\"/word/styles.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.styles+xml\"/>"
            "</Types>");

        QString rootRels = QStringLiteral(
            "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
            "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
            "<Relationship Id=\"rId1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument\" Target=\"word/document.xml\"/>"
            "</Relationships>");
        QString docRels = QStringLiteral(
            "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
            "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
            "<Relationship Id=\"rIdStyles\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/styles\" Target=\"styles.xml\"/>");
        for (const QString &r : relXml)
            docRels += r;
        docRels += QStringLiteral("</Relationships>");

        ZipWriter zw;
        zw.add("[Content_Types].xml", types.toUtf8());
        zw.add("_rels/.rels", rootRels.toUtf8());
        zw.add("word/document.xml", docXml.toUtf8());
        zw.add("word/styles.xml", styles.toUtf8());
        zw.add("word/_rels/document.xml.rels", docRels.toUtf8());
        for (int i = 0; i < media.size(); ++i)
            zw.add(QStringLiteral("word/media/image%1.%2").arg(i + 1).arg(mediaExts.at(i)), media.at(i));
        Q_UNUSED(title);
        return writeZipFile(path, zw);
    }
};

// ---------------------------------------------------------------- RTF

struct RtfBuilder {
    const QTextDocument &doc;
    QString body;
    QMap<QRgb, int> colorIndex;
    QVector<QRgb> colors;

    explicit RtfBuilder(const QTextDocument &d) : doc(d) {}

    int colorRef(const QColor &c)
    {
        if (!c.isValid())
            return 0;
        QRgb key = c.rgb() & 0xFFFFFF;
        QMap<QRgb, int>::const_iterator it = colorIndex.constFind(key);
        if (it != colorIndex.constEnd())
            return it.value();
        colors.append(key);
        int idx = colors.size(); // 1-based（0 为自动色）
        colorIndex.insert(key, idx);
        return idx;
    }

    static QString esc(const QString &s)
    {
        QString o;
        o.reserve(s.size() * 4);
        for (int i = 0; i < s.size(); ++i) {
            QChar ch = s.at(i);
            const ushort u = ch.unicode();
            if (u == '\\') o += QStringLiteral("\\\\");
            else if (u == '{') o += QStringLiteral("\\{");
            else if (u == '}') o += QStringLiteral("\\}");
            else if (u == '\t') o += QStringLiteral("\\tab ");
            else if (u >= 0x20 && u < 0x7F) o += ch;
            else if (u < 0x20) o += ' ';
            else o += QStringLiteral("\\u%1?").arg((short)u);
        }
        return o;
    }

    QString pictXml(const QTextImageFormat &fmt)
    {
        QByteArray raw;
        QString ext;
        if (!loadImageBytes(fmt.name(), &raw, &ext))
            return QString();
        QImage img;
        if (!img.loadFromData(raw) || img.isNull())
            return QString();
        double w = fmt.width() > 0 ? fmt.width() : img.width();
        double h = fmt.height() > 0 ? fmt.height() : img.height();
        if (w <= 0) w = 320;
        if (h <= 0) h = 200;
        if (w > 600) {
            h = h * 600 / w;
            w = 600;
        }
        QByteArray png;
        if (ext != "png") {
            QBuffer buf(&png);
            buf.open(QIODevice::WriteOnly);
            if (!img.save(&buf, "PNG"))
                return QString();
            buf.close();
        } else {
            png = raw;
        }
        const QString hex = QString::fromLatin1(png.toHex());
        return QStringLiteral("{\\pict\\pngblip\\picw%1\\pich%2\\picwgoal%3\\pichgoal%4 %5}")
            .arg(img.width()).arg(img.height())
            .arg(int(w * 15)).arg(int(h * 15)).arg(hex);
    }

    QString fragmentRtf(const QTextFragment &fr)
    {
        if (!fr.isValid())
            return QString();
        const QTextCharFormat cf = fr.charFormat();
        if (cf.isImageFormat())
            return pictXml(cf.toImageFormat());
        const QString text = fr.text();
        if (text.isEmpty())
            return QString();
        QString ctrl;
        if (cf.fontWeight() >= QFont::Bold)
            ctrl += QStringLiteral("\\b");
        if (cf.fontItalic())
            ctrl += QStringLiteral("\\i");
        if (cf.fontUnderline())
            ctrl += QStringLiteral("\\ul");
        if (cf.fontStrikeOut())
            ctrl += QStringLiteral("\\strike");
        const qreal pt = cf.fontPointSize();
        if (pt > 0)
            ctrl += QStringLiteral("\\fs%1").arg(int(pt * 2 + 0.5));
        if (cf.foreground().style() != Qt::NoBrush && cf.foreground().color().isValid())
            ctrl += QStringLiteral("\\cf%1").arg(colorRef(cf.foreground().color()));
        if (cf.background().style() != Qt::NoBrush && cf.background().color().isValid()) {
            QColor bc = cf.background().color();
            if (bc.alpha() != 0)
                ctrl += QStringLiteral("\\highlight%1").arg(colorRef(bc));
        }
        QString out;
        QStringList lines = text.split('\n');
        for (int i = 0; i < lines.size(); ++i) {
            if (i > 0)
                out += QStringLiteral("\\line ");
            const QString line = lines.at(i);
            if (line.isEmpty())
                continue;
            if (ctrl.isEmpty())
                out += esc(line);
            else
                out += QStringLiteral("{%1 %2}").arg(ctrl, esc(line));
        }
        return out;
    }

    void blockRtf(const QTextBlock &b)
    {
        const QTextBlockFormat bf = b.blockFormat();
        QString para = QStringLiteral("\\pard");
        if ((bf.alignment() & Qt::AlignHorizontal_Mask) == Qt::AlignHCenter)
            para += QStringLiteral("\\qc");
        else if ((bf.alignment() & Qt::AlignHorizontal_Mask) == Qt::AlignRight)
            para += QStringLiteral("\\qr");
        else if ((bf.alignment() & Qt::AlignHorizontal_Mask) == Qt::AlignJustify)
            para += QStringLiteral("\\qj");
        if (bf.indent() > 0)
            para += QStringLiteral("\\li%1").arg(bf.indent() * 360);
        if (bf.background().style() != Qt::NoBrush && bf.background().color().isValid()) {
            QColor bc = bf.background().color();
            if (bc.alpha() != 0)
                para += QStringLiteral("\\cb%1").arg(colorRef(bc));
        }
        const int heading = bf.headingLevel();
        para += QStringLiteral("\\sa120\\sl340\\slmult1 ");
        QString content;
        if (heading >= 1 && heading <= 4) {
            const int half = heading == 1 ? 40 : heading == 2 ? 32 : heading == 3 ? 28 : 24;
            content += QStringLiteral("{\\b\\fs%1 ").arg(half);
            QString inner;
            for (QTextBlock::iterator it = b.begin(); !it.atEnd(); ++it)
                inner += fragmentRtf(it.fragment());
            content += inner + QStringLiteral("}");
        } else {
            for (QTextBlock::iterator it = b.begin(); !it.atEnd(); ++it)
                content += fragmentRtf(it.fragment());
        }
        body += para + content + QStringLiteral("\\par\n");
    }

    void walkFrame(QTextFrame *frame)
    {
        if (!frame)
            return;
        for (QTextFrame::iterator it = frame->begin(); !it.atEnd(); ++it) {
            QTextFrame *child = it.currentFrame();
            if (child) {
                if (QTextTable *tbl = qobject_cast<QTextTable *>(child)) {
                    const int cols = qMax(1, tbl->columns());
                    const QTextTableFormat fmt = tbl->format();
                    int totalTwips = 9360; // 6.5 英寸，单位 twip
                    if (fmt.width().type() == QTextLength::PercentageLength)
                        totalTwips = qBound(936, qRound(9360.0 * fmt.width().rawValue() / 100.0), 28080);
                    else if (fmt.width().type() == QTextLength::FixedLength && fmt.width().rawValue() > 0)
                        totalTwips = qBound(936, qRound(fmt.width().rawValue() * 15), 28080);
                    QVector<int> cellX(cols);
                    for (int c = 0; c < cols; ++c)
                        cellX[c] = totalTwips * (c + 1) / cols;
                    QString grid;
                    for (int c = 0; c < cols; ++c)
                        grid += QStringLiteral("\\cellx%1").arg(cellX[c]);
                    const double borderPt = fmt.border();
                    const QString borderRtf = borderPt > 0 && fmt.borderStyle() != QTextFrameFormat::BorderStyle_None
                        ? QStringLiteral("\\brdrs\\brdrw%1\\brdrc%2\\trbrdrt\\trbrdrl\\trbrdrb\\trbrdrr\\trbrdrh\\trbrdrv")
                              .arg(qBound(2, qRound(borderPt * 20), 960))
                              .arg(colorRef(fmt.borderBrush().color().isValid() ? fmt.borderBrush().color()
                                                                                : QColor(0xBF, 0xBF, 0xBF)))
                        : QString();
                    for (int r = 0; r < tbl->rows(); ++r) {
                        int trh = 280;
                        if (cols > 0) {
                            QTextTableCell c0 = tbl->cellAt(r, 0);
                            if (c0.isValid()) {
                                const QTextBlockFormat bf = c0.firstCursorPosition().blockFormat();
                                const int ht = bf.lineHeightType();
                                if (ht == QTextBlockFormat::FixedHeight || ht == QTextBlockFormat::MinimumHeight) {
                                    const int px = qRound(bf.lineHeight(14.0, 1.0));
                                    if (px > 0)
                                        trh = qBound(40, px * 15, 9000);
                                }
                            }
                        }
                        body += QStringLiteral("\\trowd\\trgaph108\\trleft0\\trrh%1").arg(trh)
                                + borderRtf + grid + QStringLiteral("\n");
                        for (int c = 0; c < cols; ++c) {
                            QTextTableCell cell = tbl->cellAt(r, c);
                            QString cellPara = QStringLiteral("\\pard\\intbl\\ql\\sa0\\sl240\\slmult1 ");
                            if (r == 0)
                                cellPara += QStringLiteral("\\cb%1 ").arg(colorRef(QColor(0xEE, 0xF2, 0xF8)));
                            if (cell.isValid()) {
                                QTextBlock b = cell.firstCursorPosition().block();
                                const int lastPos = cell.lastCursorPosition().position();
                                bool first = true;
                                while (b.isValid() && b.position() <= lastPos) {
                                    if (!first) cellPara += QStringLiteral("\\line ");
                                    for (QTextBlock::iterator fit = b.begin(); !fit.atEnd(); ++fit)
                                        cellPara += fragmentRtf(fit.fragment());
                                    first = false;
                                    QTextBlock nx = b.next();
                                    if (!nx.isValid() || nx.position() > lastPos)
                                        break;
                                    b = nx;
                                }
                            }
                            body += cellPara + QStringLiteral("\\cell\n");
                        }
                        body += QStringLiteral("\\row\n\\pard\n");
                    }
                } else {
                    walkFrame(child);
                }
            } else {
                QTextBlock b = it.currentBlock();
                if (b.isValid())
                    blockRtf(b);
            }
        }
    }

    bool finish(const QString &path, const QString &title)
    {
        walkFrame(doc.rootFrame());
        QString header = QStringLiteral(
            "{\\rtf1\\ansi\\ansicpg936\\deff0\\uc1"
            "{\\fonttbl{\\f0\\fnil\\fcharset134 Microsoft YaHei;}{\\f1\\fmodern\\fcharset0 Consolas;}}");
        if (!title.isEmpty())
            header += QStringLiteral("{\\info{\\title %1}}").arg(esc(title));
        header += QStringLiteral("{\\colortbl ;");
        // colors 索引从 1 开始，但 colortbl 第一个分号表示自动色；上面已经写了 ";"
        for (const QRgb c : colors) {
            header += QStringLiteral("\\red%1\\green%2\\blue%3;")
                          .arg(qRed(c)).arg(qGreen(c)).arg(qBlue(c));
        }
        header += QStringLiteral("}");
        const QString full = header + QStringLiteral("\n") + body + QStringLiteral("}");
        QSaveFile f(path);
        f.setDirectWriteFallback(true);
        if (!f.open(QIODevice::WriteOnly))
            return false;
        f.write(full.toLatin1());
        return f.commit();
    }
};

} // namespace

QString composeHtml(const QString &title, const QString &meta, const QString &bodyHtml)
{
    return composeInternal(title, meta, bodyHtml);
}

bool writePdf(const QString &path, const QString &title, const QString &meta,
              const QString &bodyHtml, QString *err)
{
    ExportDocument doc;
    setupExportDocument(doc, title, meta, bodyHtml);
    capImageWidths(doc, 600);

    QPdfWriter writer(path);
    writer.setPageSize(QPageSize(QPageSize::A4));
    writer.setPageMargins(QMarginsF(17.0, 17.0, 17.0, 17.0), QPageLayout::Millimeter);
    writer.setTitle(title.isEmpty() ? QStringLiteral("记事本导出") : title);
    writer.setCreator(QStringLiteral("记事本"));
    writer.setResolution(300);
    doc.print(&writer);

    QFileInfo fi(path);
    if (!fi.exists() || fi.size() < 64) {
        if (err)
            *err = QStringLiteral("PDF 写入失败（目标目录不可写或文件被占用）");
        return false;
    }
    QFile f(path);
    if (f.open(QIODevice::ReadOnly)) {
        QByteArray head = f.read(5);
        if (!head.startsWith("%PDF")) {
            if (err)
                *err = QStringLiteral("生成的文件不是有效的 PDF");
            return false;
        }
    }
    return true;
}

bool writeDocx(const QString &path, const QString &title, const QString &meta,
               const QString &bodyHtml, QString *err)
{
    ExportDocument doc;
    setupExportDocument(doc, title, meta, bodyHtml);
    DocxBuilder b(doc);
    if (!b.finish(path, title)) {
        if (err)
            *err = QStringLiteral("无法写入 DOCX 文件");
        return false;
    }
    return true;
}

bool writeRtf(const QString &path, const QString &title, const QString &meta,
              const QString &bodyHtml, QString *err)
{
    ExportDocument doc;
    setupExportDocument(doc, title, meta, bodyHtml);
    RtfBuilder b(doc);
    if (!b.finish(path, title)) {
        if (err)
            *err = QStringLiteral("无法写入 RTF 文件");
        return false;
    }
    return true;
}

bool writeOdt(const QString &path, const QString &title, const QString &meta,
              const QString &bodyHtml, QString *err)
{
    Q_UNUSED(meta);
    ExportDocument doc;
    setupExportDocument(doc, title, meta, bodyHtml);
    QTextDocumentWriter writer(path, "odf");
    writer.setFormat("odf");
    const bool ok = writer.write(&doc);
    QFileInfo fi(path);
    if (!ok || !fi.exists() || fi.size() < 100) {
        if (err)
            *err = QStringLiteral("当前环境不支持写入 ODT（需要 Qt ODF 文档写入器）");
        return false;
    }
    return true;
}

} // namespace DocExport
