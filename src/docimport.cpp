#include "docimport.h"
#include "htmlstore.h"
#include "images.h"
#include "markdown.h"
#include "pdfimport.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QBuffer>
#include <QImage>
#include <QImageReader>
#include <QMap>
#include <QRegularExpression>
#include <QSet>
#include <QTextCodec>
#include <QTextDocument>
#include <QXmlStreamReader>
#include <QTextDocumentFragment>
#include <QVector>
#include <QUrl>
#include <zlib.h>
#include <algorithm>

namespace DocImport {

QString textToPlainTip(const QString &text);

namespace {

struct ZipEntry {
    QString name;
    quint16 method = 0;
    quint32 compSize = 0;
    quint32 size = 0;
    quint32 localOffset = 0;
};

quint16 rd16(const QByteArray &b, int p)
{
    return (quint16)(((unsigned char)b.at(p)) | (((unsigned char)b.at(p + 1)) << 8));
}

quint32 rd32(const QByteArray &b, int p)
{
    return (quint32)(((unsigned char)b.at(p)) | (((unsigned char)b.at(p + 1)) << 8)
                     | (((unsigned char)b.at(p + 2)) << 16) | (((unsigned char)b.at(p + 3)) << 24));
}

QVector<ZipEntry> parseZip(const QByteArray &zip)
{
    QVector<ZipEntry> entries;
    int eocd = -1;
    for (int i = zip.size() - 22; i >= qMax(0, zip.size() - 65557); --i) {
        if (zip.at(i) == 0x50 && zip.at(i + 1) == 0x4b && zip.at(i + 2) == 0x05 && zip.at(i + 3) == 0x06) {
            eocd = i;
            break;
        }
    }
    if (eocd < 0)
        return entries;
    int total = rd16(zip, eocd + 10);
    quint32 cdOff = rd32(zip, eocd + 16);
    int p = (int)cdOff;
    for (int i = 0; i < total && p + 46 <= zip.size(); ++i) {
        if (!(zip.at(p) == 0x50 && zip.at(p + 1) == 0x4b && zip.at(p + 2) == 0x01 && zip.at(p + 3) == 0x02))
            break;
        ZipEntry e;
        e.method = rd16(zip, p + 10);
        e.compSize = rd32(zip, p + 20);
        e.size = rd32(zip, p + 24);
        int nameLen = rd16(zip, p + 28);
        int extraLen = rd16(zip, p + 30);
        int commentLen = rd16(zip, p + 32);
        e.localOffset = rd32(zip, p + 42);
        if (p + 46 + nameLen > zip.size())
            break;
        e.name = QString::fromUtf8(zip.constData() + p + 46, nameLen);
        entries.append(e);
        p += 46 + nameLen + extraLen + commentLen;
    }
    return entries;
}

const ZipEntry *findEntry(const QVector<ZipEntry> &entries, const QString &name)
{
    for (const ZipEntry &e : entries) {
        if (e.name == name)
            return &e;
    }
    QString low = name.toLower();
    for (const ZipEntry &e : entries) {
        if (e.name.toLower() == low)
            return &e;
    }
    return nullptr;
}

bool extractEntry(const QByteArray &zip, const ZipEntry &e, QByteArray *out)
{
    int p = (int)e.localOffset;
    if (p + 30 > zip.size())
        return false;
    if (!(zip.at(p) == 0x50 && zip.at(p + 1) == 0x4b && zip.at(p + 2) == 0x03 && zip.at(p + 3) == 0x04))
        return false;
    int nameLen = rd16(zip, p + 26);
    int extraLen = rd16(zip, p + 28);
    int dataStart = p + 30 + nameLen + extraLen;
    if (dataStart + (int)e.compSize > zip.size() || e.compSize == 0) {
        if (e.compSize == 0) { if (out) out->clear(); return true; }
        return false;
    }
    const QByteArray comp = zip.mid(dataStart, (int)e.compSize);
    if (e.method == 0) {
        if (out) *out = comp;
        return true;
    }
    if (e.method != 8)
        return false;
    QByteArray plain;
    plain.reserve((int)e.size);
    z_stream zs;
    memset(&zs, 0, sizeof(zs));
    if (inflateInit2(&zs, -MAX_WBITS) != Z_OK)
        return false;
    zs.next_in = reinterpret_cast<Bytef *>(const_cast<char *>(comp.constData()));
    zs.avail_in = (uInt)comp.size();
    char buf[65536];
    int rc = Z_OK;
    while (true) {
        zs.next_out = reinterpret_cast<Bytef *>(buf);
        zs.avail_out = sizeof(buf);
        rc = inflate(&zs, Z_NO_FLUSH);
        int produced = (int)(sizeof(buf) - zs.avail_out);
        if (produced > 0)
            plain.append(buf, produced);
        if (rc == Z_STREAM_END)
            break;
        if (rc != Z_OK && rc != Z_BUF_ERROR) {
            inflateEnd(&zs);
            return false;
        }
        if (rc == Z_BUF_ERROR && zs.avail_in == 0)
            break;
    }
    inflateEnd(&zs);
    if (rc != Z_STREAM_END)
        return false;
    if (out) *out = plain;
    return true;
}

// 可选：从 zip 里按 name 取文本
QString zipText(const QByteArray &zip, const QVector<ZipEntry> &entries, const QString &name)
{
    const ZipEntry *e = findEntry(entries, name);
    if (!e)
        return QString();
    QByteArray raw;
    if (!extractEntry(zip, *e, &raw))
        return QString();
    return QString::fromUtf8(raw);
}

QString decodeText(const QByteArray &raw)
{
    if (raw.size() >= 3 && (unsigned char)raw[0] == 0xEF && (unsigned char)raw[1] == 0xBB && (unsigned char)raw[2] == 0xBF)
        return QString::fromUtf8(raw.mid(3));
    if (raw.size() >= 2 && (unsigned char)raw[0] == 0xFF && (unsigned char)raw[1] == 0xFE) {
        QString s = QString::fromUtf16(reinterpret_cast<const ushort *>(raw.constData() + 2), (raw.size() - 2) / 2);
        return s;
    }
    if (raw.size() >= 2 && (unsigned char)raw[0] == 0xFE && (unsigned char)raw[1] == 0xFF) {
        QByteArray swapped = raw.mid(2);
        for (int i = 0; i + 1 < swapped.size(); i += 2) {
            char t = swapped.at(i);
            swapped[i] = swapped.at(i + 1);
            swapped[i + 1] = t;
        }
        return QString::fromUtf16(reinterpret_cast<const ushort *>(swapped.constData()), swapped.size() / 2);
    }
    // 先试探 UTF-8 是否合法
    QTextCodec::ConverterState st(QTextCodec::ConvertInvalidToNull);
    QString utf8 = QTextCodec::codecForName("UTF-8")->toUnicode(raw.constData(), raw.size(), &st);
    if (st.invalidChars == 0)
        return utf8;
    QTextCodec *gbk = QTextCodec::codecForName("GBK");
    if (gbk)
        return gbk->toUnicode(raw);
    return QString::fromUtf8(raw);
}

QString esc(const QString &s)
{
    return s.toHtmlEscaped();
}

QString textToHtml(const QString &text)
{
    return QString("<pre style='white-space:pre-wrap;'>%1</pre>").arg(esc(text));
}

QString fitImgAttrs(const QString &savedAbs)
{
    // 仅读取图片头尺寸，避免导入带大量高清图的 Word 时逐张全量解码
    QImageReader rd(savedAbs);
    const QSize sz = rd.size();
    if (!sz.isValid() || sz.isEmpty())
        return QString();
    int w = sz.width(), h = sz.height();
    int maxW = Images::kMaxInsertWidth;
    if (w > maxW) {
        h = h * maxW / w;
        w = maxW;
    }
    return QString(" width=\"%1\" height=\"%2\"").arg(w).arg(h);
}

QString imageHtml(const QString &absSaved)
{
    if (absSaved.isEmpty())
        return QString();
    return QString("<p align=\"center\"><img src=\"%1\"%2 /></p>")
        .arg(esc(Images::relPath(absSaved)), fitImgAttrs(absSaved));
}

// ---------------------------------------------------------------- DOCX
QMap<QString, QString> docxRels(const QByteArray &zip, const QVector<ZipEntry> &entries)
{
    QMap<QString, QString> rels; // rId -> zip 内路径
    QString xml = zipText(zip, entries, "word/_rels/document.xml.rels");
    if (xml.isEmpty())
        return rels;
    QXmlStreamReader r(xml);
    while (!r.atEnd()) {
        r.readNext();
        if (r.isStartElement() && r.name() == "Relationship") {
            QString id = r.attributes().value("Id").toString();
            QString target = r.attributes().value("Target").toString();
            if (target.startsWith("/"))
                target = target.mid(1);
            else
                target = "word/" + target;
            rels.insert(id, target);
        }
    }
    return rels;
}

QString docxImage(const QString &rid, const QMap<QString, QString> &rels,
                  const QByteArray &zip, const QVector<ZipEntry> &entries,
                  QMap<QString, QString> &cache)
{
    if (cache.contains(rid))
        return cache.value(rid);
    QString part = rels.value(rid);
    if (part.isEmpty())
        return cache.insert(rid, QString()).value();
    const ZipEntry *e = findEntry(entries, part);
    if (!e) {
        cache.insert(rid, QString());
        return QString();
    }
    QByteArray raw;
    if (!extractEntry(zip, *e, &raw) || raw.isEmpty()) {
        cache.insert(rid, QString());
        return QString();
    }
    QString saved = Images::saveImageBytes(raw, QFileInfo(part).suffix());
    QString html = imageHtml(saved);
    cache.insert(rid, html);
    return html;
}

// 读取 OOXML 属性（兼容带 w: 前缀与无前缀两种写法）
static QString wAttr(const QXmlStreamReader &r, const char *local)
{
    QString v = r.attributes().value(QStringLiteral("w:") + QLatin1String(local)).toString();
    if (v.isEmpty())
        v = r.attributes().value(QLatin1String(local)).toString();
    return v;
}

// DOCX 表格属性：宽度 / 行高 / 边框磅值与颜色 / 内边距
struct DocxTableProps {
    QString widthAttr = QStringLiteral("100%");
    double borderPt = 1.0;
    QString borderColor = QStringLiteral("#b8b8b8");
    QString borderStyle = QStringLiteral("solid");
    double cellPadPx = 4.0;
    double rowHeightPx = 0.0;
    bool fixedRowHeight = false;
};

static QString cssBorderStyleName(const QString &wVal)
{
    if (wVal == QLatin1String("dashed")) return QStringLiteral("dashed");
    if (wVal == QLatin1String("dotted")) return QStringLiteral("dotted");
    if (wVal == QLatin1String("double")) return QStringLiteral("double");
    return QStringLiteral("solid");
}

// 将 document.xml 的节点流转换为 HTML（按 w:p / w:tbl 结构递归）
struct DocxParser {
    QXmlStreamReader r;
    const QByteArray &zip;
    const QVector<ZipEntry> &entries;
    QMap<QString, QString> rels;
    QMap<QString, QString> imgCache;

    DocxParser(const QString &xml, const QByteArray &z, const QVector<ZipEntry> &e)
        : r(xml), zip(z), entries(e) {}

    QString parse()
    {
        QString out;
        while (!r.atEnd()) {
            r.readNext();
            if (r.isStartElement()) {
                if (r.name() == "body") {
                    out += parseBody();
                    break;
                }
            }
        }
        return out;
    }

    QString parseBody()
    {
        QString out;
        while (!r.atEnd()) {
            r.readNext();
            if (r.isEndElement() && r.name() == "body")
                break;
            if (r.isStartElement()) {
                if (r.name() == "p")
                    out += parseParagraph();
                else if (r.name() == "tbl")
                    out += parseTable();
                else if (r.name() == "sectPr")
                    r.skipCurrentElement();
            }
        }
        return out;
    }

    QString parseParagraph()
    {
        QString inner;
        QString style;
        QString pStyle;
        bool hasImage = false;
        while (!r.atEnd()) {
            r.readNext();
            if (r.isEndElement() && r.name() == "p")
                break;
            if (r.isStartElement()) {
                if (r.name() == "pPr") {
                    while (!r.atEnd()) {
                        r.readNext();
                        if (r.isEndElement() && r.name() == "pPr") break;
                        if (!r.isStartElement()) continue;
                        const QString n = r.name().toString();
                        if (n == "pStyle")
                            style = r.attributes().value("w:val").toString();
                        else if (n == "jc") {
                            const QString v = r.attributes().value("w:val").toString();
                            if (v == "center") pStyle += QStringLiteral("text-align:center;");
                            else if (v == "right" || v == "end") pStyle += QStringLiteral("text-align:right;");
                            else if (v == "both" || v == "distribute") pStyle += QStringLiteral("text-align:justify;");
                        } else if (n == "shd") {
                            const QString f = r.attributes().value("w:fill").toString();
                            if (f.size() == 6 && f != "auto")
                                pStyle += QStringLiteral("background-color:#") + f + ';';
                        } else if (n == "ind") {
                            bool ok = false;
                            int tw = r.attributes().value("w:left").toInt(&ok);
                            if (ok && tw > 0)
                                pStyle += QStringLiteral("margin-left:%1pt;").arg(tw / 20.0, 0, 'f', 1);
                        }
                    }
                } else if (r.name() == "r") {
                    QString run = parseRun(&hasImage);
                    inner += run;
                } else if (r.name() == "hyperlink") {
                    // 超链接：其下 run 照常解析
                }
            }
        }
        if (inner.trimmed().isEmpty() && !hasImage)
            return QString();
        int heading = 0;
        QRegularExpressionMatch hm = QRegularExpression("Heading\\s*(\\d)", QRegularExpression::CaseInsensitiveOption).match(style);
        if (hm.hasMatch())
            heading = qBound(1, hm.captured(1).toInt(), 4);
        else if (style.compare("Title", Qt::CaseInsensitive) == 0)
            heading = 1;
        if (heading > 0) {
            static const char *sizes[] = {"21pt", "18pt", "15.5pt", "13.5pt"};
            pStyle += QStringLiteral("font-weight:700;");
            if (!pStyle.contains("font-size:"))
                pStyle += QStringLiteral("font-size:%1;").arg(sizes[heading - 1]);
            pStyle += QStringLiteral("margin:12px 0 6px 0;");
            return QString("<p style=\"%1\">%2</p>").arg(pStyle, inner);
        }
        if (!pStyle.contains("font-size:"))
            pStyle += QStringLiteral("font-size:12pt;");
        pStyle += QStringLiteral("margin:0 0 6px 0;");
        return QString("<p style=\"%1\">%2</p>").arg(pStyle, inner);
    }

    static QString docxHexColor(const QString &v)
    {
        if (v.size() == 6 && v != "auto") {
            bool ok = false;
            v.toInt(&ok, 16);
            if (ok) return QStringLiteral("#") + v;
        }
        return QString();
    }

    QString parseRun(bool *hasImage)
    {
        QString text;
        bool bold = false, italic = false, underline = false, strike = false;
        double pt = 0;
        QString color, bg, family, vAlign;
        QString imgHtml;
        while (!r.atEnd()) {
            r.readNext();
            if (r.isEndElement() && r.name() == "r")
                break;
            if (r.isStartElement()) {
                if (r.name() == "rPr") {
                    while (!r.atEnd()) {
                        r.readNext();
                        if (r.isEndElement() && r.name() == "rPr") break;
                        if (!r.isStartElement()) continue;
                        const QString n = r.name().toString();
                        const QString val = r.attributes().value("w:val").toString();
                        auto on = [&]() { return val.isEmpty() || (val != "0" && val != "false" && val != "none"); };
                        if (n == "b" || n == "bCs") bold = on();
                        else if (n == "i" || n == "iCs") italic = on();
                        else if (n == "u") underline = on();
                        else if (n == "strike" || n == "dstrike") strike = on();
                        else if (n == "sz" || n == "szCs") {
                            bool ok = false;
                            double v = val.toDouble(&ok);
                            if (ok && v > 0) pt = v / 2.0;
                        } else if (n == "color") {
                            color = docxHexColor(val);
                        } else if (n == "shd" || n == "highlight") {
                            QString c = n == "shd" ? docxHexColor(r.attributes().value("w:fill").toString())
                                                   : docxHexColor(val);
                            if (!c.isEmpty()) bg = c;
                        } else if (n == "rFonts") {
                            family = r.attributes().value("w:eastAsia").toString();
                            if (family.isEmpty()) family = r.attributes().value("w:ascii").toString();
                        } else if (n == "vertAlign") {
                            if (val == "superscript") vAlign = "super";
                            else if (val == "subscript") vAlign = "sub";
                        }
                    }
                } else if (r.name() == "t") {
                    text += esc(r.readElementText());
                } else if (r.name() == "br") {
                    text += "<br/>";
                } else if (r.name() == "tab") {
                    text += "　";
                } else if (r.name() == "drawing" || r.name() == "pict") {
                    QString rid;
                    // 读整个 drawing 子树找 blip/@r:embed
                    int depth = 1;
                    while (!r.atEnd() && depth > 0) {
                        r.readNext();
                        if (r.isStartElement()) {
                            ++depth;
                            if (r.name() == "blip") {
                                QString e = r.attributes().value("r:embed").toString();
                                if (e.isEmpty()) e = r.attributes().value("embed").toString();
                                if (!e.isEmpty()) rid = e;
                            }
                        } else if (r.isEndElement()) {
                            --depth;
                        }
                    }
                    if (!rid.isEmpty()) {
                        QString h = docxImage(rid, rels, zip, entries, imgCache);
                        if (!h.isEmpty()) {
                            imgHtml += h;
                            if (hasImage) *hasImage = true;
                        }
                    }
                }
            }
        }
        if (text.isEmpty() && imgHtml.isEmpty())
            return QString();
        QString out = text;
        if (!out.isEmpty()) {
            QString css;
            if (pt > 0) css += QStringLiteral("font-size:%1pt;").arg(pt, 0, 'f', 1);
            if (!color.isEmpty()) css += QStringLiteral("color:") + color + ';';
            if (!bg.isEmpty()) css += QStringLiteral("background-color:") + bg + ';';
            if (!family.isEmpty()) css += QStringLiteral("font-family:'") + family +QStringLiteral("';");
            if (bold) css += QStringLiteral("font-weight:700;");
            if (italic) css += QStringLiteral("font-style:italic;");
            if (underline) css += QStringLiteral("text-decoration:underline;");
            else if (strike) css += QStringLiteral("text-decoration:line-through;");
            if (!vAlign.isEmpty()) css += QStringLiteral("vertical-align:") + vAlign + ';';
            if (!css.isEmpty())
                out = QStringLiteral("<span style=\"%1\">%2</span>").arg(css, out);
            if (italic) out = "<i>" + out + "</i>";
            if (bold) out = "<b>" + out + "</b>";
            if (underline) out = "<u>" + out + "</u>";
            if (strike) out = "<s>" + out + "</s>";
        }
        return out + imgHtml;
    }

    void readTblPr(DocxTableProps &p)
    {
        while (r.readNextStartElement()) {
            const QString n = r.name().toString();
            if (n == QLatin1String("tblW")) {
                const QString type = wAttr(r, "type");
                const int w = wAttr(r, "w").toInt();
                if (type == QLatin1String("pct") && w > 0)
                    p.widthAttr = QStringLiteral("%1%").arg(w / 50.0, 0, 'f', 1);
                else if (type == QLatin1String("dxa") && w > 0)
                    p.widthAttr = QString::number(qBound(80, w / 15, 4000));
                r.skipCurrentElement();
            } else if (n == QLatin1String("tblBorders")) {
                while (r.readNextStartElement()) {
                    const QString val = wAttr(r, "val");
                    const int sz = wAttr(r, "sz").toInt();
                    const QString color = docxHexColor(wAttr(r, "color"));
                    if (val != QLatin1String("none") && val != QLatin1String("nil") && sz > 0) {
                        p.borderPt = sz / 8.0;
                        p.borderStyle = cssBorderStyleName(val);
                        if (!color.isEmpty())
                            p.borderColor = color;
                    }
                    r.skipCurrentElement();
                }
            } else if (n == QLatin1String("tblCellMar")) {
                double left = 0, right = 0, top = 0, bottom = 0;
                while (r.readNextStartElement()) {
                    const int w = wAttr(r, "w").toInt();
                    const QString side = r.name().toString();
                    if (side == QLatin1String("left")) left = w / 15.0;
                    else if (side == QLatin1String("right")) right = w / 15.0;
                    else if (side == QLatin1String("top")) top = w / 15.0;
                    else if (side == QLatin1String("bottom")) bottom = w / 15.0;
                    r.skipCurrentElement();
                }
                const double avg = (left + right + top + bottom) / 4.0;
                if (avg > 0)
                    p.cellPadPx = qBound(0.0, avg, 40.0);
            } else {
                r.skipCurrentElement();
            }
        }
    }

    void readTrPr(DocxTableProps &p, double &rowH, bool &fixedH)
    {
        rowH = 0;
        fixedH = false;
        while (r.readNextStartElement()) {
            if (r.name() == QLatin1String("trHeight")) {
                const int tw = wAttr(r, "val").toInt();
                if (tw > 0)
                    rowH = qBound(0.0, tw / 15.0, 600.0);
                fixedH = wAttr(r, "hRule") == QLatin1String("exact");
                r.skipCurrentElement();
            } else {
                r.skipCurrentElement();
            }
        }
        Q_UNUSED(p);
    }

    struct CellPr {
        QString widthAttr;
        QString bg;
        QString borderCss;
    };
    CellPr readTcPr()
    {
        CellPr cp;
        while (r.readNextStartElement()) {
            const QString n = r.name().toString();
            if (n == QLatin1String("tcW")) {
                const QString type = wAttr(r, "type");
                const int w = wAttr(r, "w").toInt();
                if (type == QLatin1String("pct") && w > 0)
                    cp.widthAttr = QStringLiteral("%1%").arg(w / 50.0, 0, 'f', 1);
                else if (w > 0)
                    cp.widthAttr = QString::number(qBound(10, w / 15, 4000));
                r.skipCurrentElement();
            } else if (n == QLatin1String("shd")) {
                const QString fill = docxHexColor(wAttr(r, "fill"));
                if (!fill.isEmpty())
                    cp.bg = fill;
                r.skipCurrentElement();
            } else if (n == QLatin1String("tcBorders")) {
                static const char *const sides[] = {"top", "left", "bottom", "right"};
                while (r.readNextStartElement()) {
                    const QString side = r.name().toString();
                    const QString val = wAttr(r, "val");
                    const int sz = wAttr(r, "sz").toInt();
                    const QString col = docxHexColor(wAttr(r, "color"));
                    if (val != QLatin1String("none") && val != QLatin1String("nil") && sz > 0 && !col.isEmpty()) {
                        for (const char *s : sides) {
                            if (side == QLatin1String(s)) {
                                cp.borderCss += QStringLiteral("border-%1:%2pt %3 %4;")
                                                    .arg(QLatin1String(s), QString::number(sz / 8.0, 'f', 2),
                                                         cssBorderStyleName(val), col);
                                break;
                            }
                        }
                    }
                    r.skipCurrentElement();
                }
            } else if (n == QLatin1String("tcMar")) {
                while (r.readNextStartElement()) {
                    const int w = wAttr(r, "w").toInt();
                    if (w > 0)
                        cp.borderCss += QStringLiteral("padding-%1:%2px;")
                                            .arg(r.name().toString(), QString::number(w / 15.0, 'f', 0));
                    r.skipCurrentElement();
                }
            } else {
                r.skipCurrentElement();
            }
        }
        return cp;
    }

    static void applyRowHeight(QString *cellInner, double rowH, bool fixedH)
    {
        if (!cellInner || rowH <= 0)
            return;
        const QString lh = QStringLiteral("line-height:%1; -qt-line-height-type:%2;")
                               .arg(rowH, 0, 'f', 0)
                               .arg(fixedH ? QStringLiteral("fixed") : QStringLiteral("minimum"));
        const int pIdx = cellInner->indexOf(QStringLiteral("<p"));
        if (pIdx >= 0) {
            const int gt = cellInner->indexOf(QLatin1Char('>'), pIdx);
            if (gt > pIdx) {
                const int st = cellInner->indexOf(QStringLiteral("style=\""), pIdx);
                if (st > pIdx && st < gt)
                    cellInner->insert(st + 7, lh);
                else
                    cellInner->insert(gt, QStringLiteral(" style=\"%1\"").arg(lh));
            }
        } else {
            *cellInner = QStringLiteral("<p style=\"%1\">%2</p>").arg(lh, *cellInner);
        }
    }

    QString parseTable()
    {
        DocxTableProps tp;
        QString rows;
        while (r.readNextStartElement()) {
            const QString n = r.name().toString();
            if (n == QLatin1String("tblPr")) {
                readTblPr(tp);
            } else if (n == QLatin1String("tr")) {
                QString cells;
                bool first = rows.isEmpty();
                double rowH = 0;
                bool fixedH = false;
                while (r.readNextStartElement()) {
                    const QString tn = r.name().toString();
                    if (tn == QLatin1String("trPr")) {
                        readTrPr(tp, rowH, fixedH);
                    } else if (tn == QLatin1String("tc")) {
                        QString cellInner;
                        CellPr cp;
                        while (r.readNextStartElement()) {
                            const QString cn = r.name().toString();
                            if (cn == QLatin1String("tcPr"))
                                cp = readTcPr();
                            else if (cn == QLatin1String("p"))
                                cellInner += parseParagraph();
                            else if (cn == QLatin1String("tbl"))
                                cellInner += parseTable();
                            else
                                r.skipCurrentElement();
                        }
                        applyRowHeight(&cellInner, rowH, fixedH);
                        QString css = QStringLiteral("padding:%1px;border:%2pt %3 %4;")
                                          .arg(tp.cellPadPx, 0, 'f', 0)
                                          .arg(tp.borderPt, 0, 'f', 2)
                                          .arg(tp.borderPt > 0 ? tp.borderStyle : QStringLiteral("none"),
                                               tp.borderColor);
                        if (first)
                            css += QStringLiteral("background-color:#eef2f8;font-weight:600;");
                        if (!cp.bg.isEmpty())
                            css += QStringLiteral("background-color:%1;").arg(cp.bg);
                        css += cp.borderCss;
                        const QString wAttrStr = cp.widthAttr.isEmpty() ? QString() : QStringLiteral(" width=\"%1\"").arg(cp.widthAttr);
                        cells += QStringLiteral("<td%1 style=\"%2\">%3</td>").arg(wAttrStr, css, cellInner);
                    } else {
                        r.skipCurrentElement();
                    }
                }
                rows += QStringLiteral("<tr>") + cells + QStringLiteral("</tr>");
            } else {
                r.skipCurrentElement();
            }
        }
        const QString style = QStringLiteral("border-collapse:collapse;margin:0 0 10px 0;border-style:%1;border-color:%2;")
                                  .arg(tp.borderPt > 0 ? tp.borderStyle : QStringLiteral("none"), tp.borderColor);
        return QStringLiteral("<table border=\"%1\" cellspacing=\"0\" cellpadding=\"%2\" width=\"%3\" style=\"%4\">%5</table>")
            .arg(tp.borderPt, 0, 'f', 2)
            .arg(tp.cellPadPx, 0, 'f', 0)
            .arg(tp.widthAttr, style, rows);
    }
};

Result importDocx(const QString &path)
{
    Result res;
    res.kind = "docx";
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        res.note = QStringLiteral("无法读取文件");
        res.html = textToHtml(res.note);
        return res;
    }
    QByteArray zip = f.readAll();
    QVector<ZipEntry> entries = parseZip(zip);
    if (entries.isEmpty()) {
        res.note = QStringLiteral("不是有效的 DOCX 文件");
        res.html = textToHtml(res.note);
        return res;
    }
    QString xml = zipText(zip, entries, "word/document.xml");
    if (xml.isEmpty()) {
        res.note = QStringLiteral("DOCX 缺少正文部件");
        res.html = textToHtml(res.note);
        return res;
    }
    DocxParser p(xml, zip, entries);
    p.rels = docxRels(zip, entries);
    QString body = p.parse();
    res.html = QString("<div style=\"font-size:12pt;\">%1</div>").arg(body);
    res.plain = htmlToPlain(res.html);
    return res;
}

// ---------------------------------------------------------------- XLSX
QStringList xlsxSharedStrings(const QByteArray &zip, const QVector<ZipEntry> &entries)
{
    QStringList out;
    QString xml = zipText(zip, entries, "xl/sharedStrings.xml");
    if (xml.isEmpty())
        return out;
    QXmlStreamReader r(xml);
    QString cur;
    bool inSi = false;
    while (!r.atEnd()) {
        r.readNext();
        if (r.isStartElement()) {
            if (r.name() == "si") { inSi = true; cur.clear(); }
            else if (r.name() == "t" && inSi) cur += r.readElementText();
        } else if (r.isEndElement() && r.name() == "si") {
            out.append(cur);
            inSi = false;
        }
    }
    return out;
}

int colIndex(const QString &ref)
{
    int n = 0;
    for (int i = 0; i < ref.size(); ++i) {
        QChar c = ref.at(i);
        if (c.isLetter()) {
            n = n * 26 + (c.toUpper().unicode() - 'A' + 1);
        } else {
            break;
        }
    }
    return n - 1;
}

QString sheetHtml(const QString &xml, const QStringList &shared)
{
    QString rowsHtml;
    QXmlStreamReader r(xml);
    int maxCol = 0;
    QVector<QStringList> rows;
    while (!r.atEnd()) {
        r.readNext();
        if (r.isStartElement() && r.name() == "row") {
            QStringList row;
            int nextCol = 0;
            while (!r.atEnd()) {
                r.readNext();
                if (r.isEndElement() && r.name() == "row")
                    break;
                if (r.isStartElement() && r.name() == "c") {
                    QString ref = r.attributes().value("r").toString();
                    QString type = r.attributes().value("t").toString();
                    int col = ref.isEmpty() ? nextCol : colIndex(ref);
                    QString val;
                    while (!r.atEnd()) {
                        r.readNext();
                        if (r.isEndElement() && r.name() == "c")
                            break;
                        if (r.isStartElement() && r.name() == "v")
                            val = r.readElementText();
                        else if (r.isStartElement() && r.name() == "t")
                            val += r.readElementText();     // inlineStr
                    }
                    if (type == "s") {
                        bool ok = false;
                        int idx = val.toInt(&ok);
                        val = (ok && idx >= 0 && idx < shared.size()) ? shared.at(idx) : QString();
                    } else if (type == "b") {
                        val = val == "1" ? QStringLiteral("TRUE") : QStringLiteral("FALSE");
                    }
                    while (row.size() < col)
                        row.append(QString());
                    if (row.size() == col)
                        row.append(val);
                    else
                        row[col] = val;
                    nextCol = col + 1;
                    if (col + 1 > maxCol) maxCol = col + 1;
                }
            }
            rows.append(row);
        }
    }
    if (rows.isEmpty())
        return QString();
    for (int i = 0; i < rows.size(); ++i) {
        QStringList cells = rows.at(i);
        while (cells.size() < maxCol)
            cells.append(QString());
        QString tr = "<tr>";
        for (const QString &c : cells) {
            QString style = i == 0 ? QStringLiteral(" style=\"background-color:#eef2f8;font-weight:600;padding:4px 6px;border:1px solid #b8b8b8;\"")
                                   : QStringLiteral(" style=\"padding:4px 6px;border:1px solid #b8b8b8;\"");
            tr += QString("<td%1>%2</td>").arg(style, c.toHtmlEscaped());
        }
        tr += "</tr>";
        rowsHtml += tr;
    }
    return QString("<table border=\"1\" cellspacing=\"0\" cellpadding=\"4\" "
                   "style=\"border-collapse:collapse;margin:0 0 10px 0;\">%1</table>").arg(rowsHtml);
}

Result importXlsx(const QString &path)
{
    Result res;
    res.kind = "xlsx";
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        res.note = QStringLiteral("无法读取文件");
        res.html = textToHtml(res.note);
        return res;
    }
    QByteArray zip = f.readAll();
    QVector<ZipEntry> entries = parseZip(zip);
    if (entries.isEmpty()) {
        res.note = QStringLiteral("不是有效的 XLSX 文件");
        res.html = textToHtml(res.note);
        return res;
    }
    QStringList shared = xlsxSharedStrings(zip, entries);
    // workbook 的 sheet 顺序 + 名称
    struct SheetRef { QString name, rid; };
    QVector<SheetRef> sheets;
    QString wb = zipText(zip, entries, "xl/workbook.xml");
    if (!wb.isEmpty()) {
        QXmlStreamReader r(wb);
        while (!r.atEnd()) {
            r.readNext();
            if (r.isStartElement() && r.name() == "sheet") {
                SheetRef s;
                s.name = r.attributes().value("name").toString();
                s.rid = r.attributes().value("r:id").toString();
                if (s.rid.isEmpty()) s.rid = r.attributes().value("id").toString();
                sheets.append(s);
            }
        }
    }
    QMap<QString, QString> rels;
    QString relXml = zipText(zip, entries, "xl/_rels/workbook.xml.rels");
    if (!relXml.isEmpty()) {
        QXmlStreamReader r(relXml);
        while (!r.atEnd()) {
            r.readNext();
            if (r.isStartElement() && r.name() == "Relationship") {
                QString id = r.attributes().value("Id").toString();
                QString target = r.attributes().value("Target").toString();
                if (target.startsWith("/"))
                    target = target.mid(1);
                else
                    target = "xl/" + target;
                rels.insert(id, target);
            }
        }
    }
    QString out;
    if (sheets.isEmpty()) {
        // 退路：按文件名顺序读所有 worksheet
        QStringList names;
        for (const ZipEntry &e : entries) {
            if (e.name.startsWith("xl/worksheets/") && e.name.endsWith(".xml"))
                names.append(e.name);
        }
        std::sort(names.begin(), names.end());
        for (const QString &n : names) {
            QString xml = zipText(zip, entries, n);
            QString t = sheetHtml(xml, shared);
            if (!t.isEmpty()) out += t;
        }
    } else {
        for (const SheetRef &s : sheets) {
            QString part = rels.value(s.rid);
            QString xml = part.isEmpty() ? QString() : zipText(zip, entries, part);
            if (xml.isEmpty())
                continue;
            out += QString("<h3>%1</h3>").arg(s.name.toHtmlEscaped());
            out += sheetHtml(xml, shared);
        }
    }
    if (out.isEmpty()) {
        res.note = QStringLiteral("未找到工作表内容");
        res.html = textToHtml(res.note);
        return res;
    }
    res.html = QString("<div style=\"font-size:12pt;\">%1</div>").arg(out);
    res.plain = htmlToPlain(res.html);
    return res;
}

} // namespace

QStringList zipNames(const QByteArray &zip)
{
    QStringList names;
    for (const ZipEntry &e : parseZip(zip))
        names.append(e.name);
    return names;
}

bool zipExtract(const QByteArray &zip, const QString &name, QByteArray *out)
{
    QVector<ZipEntry> entries = parseZip(zip);
    const ZipEntry *e = findEntry(entries, name);
    if (!e)
        return false;
    return extractEntry(zip, *e, out);
}

QString htmlToPlain(const QString &html)
{
    QTextDocument doc;
    doc.setHtml(html);
    return doc.toPlainText();
}

// ---------------------------------------------------------------- 图片入库（HTML / Markdown）

QString saveImageFromLocal(const QString &path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return QString();
    QByteArray raw = f.readAll();
    QString saved = Images::saveImageBytes(raw, QFileInfo(path).suffix());
    return saved.isEmpty() ? QString() : Images::relPath(saved);
}

QString importImageSource(const QString &srcIn, const QDir &baseDir)
{
    QString src = srcIn.trimmed();
    if (src.size() >= 2 && ((src.startsWith('"') && src.endsWith('"'))
                            || (src.startsWith('\'') && src.endsWith('\''))))
        src = src.mid(1, src.size() - 2).trimmed();
    if (src.isEmpty())
        return QString();
    const QString low = src.toLower();
    if (low.startsWith("http://") || low.startsWith("https://") || low.startsWith("//")
        || low.startsWith("about:") || low.startsWith("javascript:"))
        return QString();
    if (low.startsWith("data:")) {
        QByteArray raw;
        QString mime;
        if (!Images::decodeDataUri(src, &raw, &mime))
            return QString();
        QString ext;
        const QString ml = mime.toLower();
        if (ml.contains("png")) ext = ".png";
        else if (ml.contains("jpeg") || ml.contains("jpg")) ext = ".jpg";
        else if (ml.contains("gif")) ext = ".gif";
        else if (ml.contains("bmp")) ext = ".bmp";
        else if (ml.contains("webp")) ext = ".webp";
        else if (ml.contains("svg")) ext = ".svg";
        QString saved = Images::saveImageBytes(raw, ext, mime);
        return saved.isEmpty() ? QString() : Images::relPath(saved);
    }
    QString cand = src;
    if (cand.toLower().startsWith("file:")) {
        QString lf = QUrl(cand).toLocalFile();
        cand = lf.isEmpty() ? cand.mid(5) : lf;
    }
    cand = QUrl::fromPercentEncoding(cand.toUtf8());
    cand = QDir::fromNativeSeparators(cand);
    int qp = cand.indexOf(QRegExp("[?#]"));
    if (qp >= 0)
        cand = cand.left(qp);
    QStringList tries;
    if (QDir::isAbsolutePath(cand)) {
        tries << cand;
    } else {
        tries << QDir(baseDir).filePath(cand)
              << QDir(baseDir).absoluteFilePath(cand);
    }
    for (const QString &t : tries) {
        QFileInfo fi(t);
        if (fi.exists() && fi.isFile()) {
            QString rel = saveImageFromLocal(fi.absoluteFilePath());
            if (!rel.isEmpty())
                return rel;
        }
    }
    return QString();
}

QString processHtmlImages(const QString &html, const QDir &baseDir)
{
    static const QRegularExpression re(
        QStringLiteral("(<img\\b[^>]*?\\bsrc\\s*=\\s*)([\"'])(.*?)\\2"),
        QRegularExpression::CaseInsensitiveOption);
    QString out;
    int last = 0;
    QRegularExpressionMatchIterator it = re.globalMatch(html);
    while (it.hasNext()) {
        QRegularExpressionMatch m = it.next();
        out += html.mid(last, m.capturedStart() - last);
        QString src = m.captured(3);
        QString rel = importImageSource(src, baseDir);
        if (!rel.isEmpty() && rel != src)
            out += m.captured(1) + m.captured(2) + rel + m.captured(2);
        else
            out += m.captured(0);
        last = m.capturedEnd();
    }
    out += html.mid(last);
    return out;
}

QString rewriteMarkdownImages(const QString &md, const QDir &baseDir)
{
    static const QRegularExpression re(
        QStringLiteral("(!\\[[^\\]]*\\]\\()(\\s*<?)([^)\\s>]+)(>?\\s*(?:\"[^\"]*\")?\\))"));
    QString out;
    int last = 0;
    QRegularExpressionMatchIterator it = re.globalMatch(md);
    while (it.hasNext()) {
        QRegularExpressionMatch m = it.next();
        out += md.mid(last, m.capturedStart() - last);
        const QString src = m.captured(3);
        QString rel = importImageSource(src, baseDir);
        if (!rel.isEmpty()) {
            QString tail = m.captured(4);
            tail.remove('>');
            out += m.captured(1) + rel + tail;
        } else {
            out += m.captured(0);
        }
        last = m.capturedEnd();
    }
    out += md.mid(last);
    return out;
}

// ---------------------------------------------------------------- CSV / TSV

Result importCsv(const QString &path, QChar delim)
{
    Result res;
    res.kind = "csv";
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        res.note = QStringLiteral("无法读取文件");
        res.html = textToPlainTip(res.note);
        return res;
    }
    const QString text = decodeText(f.readAll());
    QVector<QStringList> rows;
    QStringList row;
    QString cell;
    bool inQuotes = false;
    for (int i = 0; i < text.size(); ++i) {
        QChar ch = text.at(i);
        if (inQuotes) {
            if (ch == '"') {
                if (i + 1 < text.size() && text.at(i + 1) == '"') {
                    cell += '"';
                    ++i;
                } else {
                    inQuotes = false;
                }
            } else {
                cell += ch;
            }
        } else if (ch == '"' && cell.isEmpty()) {
            inQuotes = true;
        } else if (ch == delim) {
            row << cell;
            cell.clear();
        } else if (ch == '\r' || ch == '\n') {
            if (ch == '\r' && i + 1 < text.size() && text.at(i + 1) == '\n')
                ++i;
            row << cell;
            cell.clear();
            if (!(row.size() == 1 && row.at(0).trimmed().isEmpty()))
                rows.append(row);
            row.clear();
        } else {
            cell += ch;
        }
    }
    if (!cell.isEmpty() || !row.isEmpty()) {
        row << cell;
        if (!(row.size() == 1 && row.at(0).trimmed().isEmpty()))
            rows.append(row);
    }
    if (rows.isEmpty()) {
        res.kind = "empty";
        res.note = QStringLiteral("表格为空");
        res.html = textToPlainTip(res.note);
        return res;
    }
    int maxCol = 0;
    for (const QStringList &r : rows)
        maxCol = qMax(maxCol, r.size());
    QString table;
    for (int r = 0; r < rows.size(); ++r) {
        QStringList cells = rows.at(r);
        while (cells.size() < maxCol)
            cells.append(QString());
        table += QStringLiteral("<tr>");
        for (const QString &c : cells) {
            QString t = c.toHtmlEscaped();
            t.replace('\n', QStringLiteral("<br/>"));
            const QString style = r == 0
                ? QStringLiteral(" style=\"background-color:#eef2f8;font-weight:600;padding:4px 6px;border:1px solid #b8b8b8;\"")
                : QStringLiteral(" style=\"padding:4px 6px;border:1px solid #b8b8b8;\"");
            table += QStringLiteral("<td%1>%2</td>").arg(style, t);
        }
        table += QStringLiteral("</tr>");
    }
    res.html = QStringLiteral("<div style=\"font-size:12pt;\"><table border=\"1\" cellspacing=\"0\" cellpadding=\"4\" "
                              "style=\"border-collapse:collapse;margin:0 0 10px 0;\">%1</table></div>").arg(table);
    res.plain = text;
    return res;
}

// ---------------------------------------------------------------- RTF

QString rtfCodecName(int cp)
{
    switch (cp) {
    case 936: return QStringLiteral("GBK");
    case 950: return QStringLiteral("Big5");
    case 932: return QStringLiteral("Shift-JIS");
    case 949: return QStringLiteral("EUC-KR");
    case 65001: return QStringLiteral("UTF-8");
    case 1252: return QStringLiteral("Windows-1252");
    default: return QStringLiteral("GBK");
    }
}

struct RtfState {
    bool bold = false;
    bool italic = false;
    bool underline = false;
    bool strike = false;
    bool skip = false;
    bool inPict = false;
    bool inTable = false;
    QString pictExt;
    QByteArray pictData;
    QString vAlign;
    int uc = 1;
    int fs = 24;         // 半磅，默认 12pt
    int cf = 0;          // 文字颜色索引
    int cb = 0;          // 段落底纹索引
    int hl = 0;          // 高亮颜色索引
    int align = 0;       // 0 左 1 中 2 右 3 两端
    int indent = 0;      // twips

    QString css(const QVector<QColor> &colors) const
    {
        QString c;
        if (fs > 2) c += QStringLiteral("font-size:%1pt;").arg(fs / 2.0, 0, 'f', 1);
        auto colAt = [&](int idx) -> QString {
            if (idx <= 0 || idx >= colors.size() || !colors.at(idx).isValid())
                return QString();
            return colors.at(idx).name(QColor::HexRgb);
        };
        const QString fg = colAt(cf);
        const QString bgc = hl > 0 ? colAt(hl) : colAt(cb);
        if (!fg.isEmpty()) c += QStringLiteral("color:") + fg + ';';
        if (!bgc.isEmpty()) c += QStringLiteral("background-color:") + bgc + ';';
        if (bold) c += QStringLiteral("font-weight:700;");
        if (italic) c += QStringLiteral("font-style:italic;");
        if (underline) c += QStringLiteral("text-decoration:underline;");
        else if (strike) c += QStringLiteral("text-decoration:line-through;");
        if (!vAlign.isEmpty()) c += QStringLiteral("vertical-align:") + vAlign + ';';
        return c;
    }
    QString paraCss(const QVector<QColor> &colors) const
    {
        QString c = QStringLiteral("margin:0 0 6px 0;");
        if (align == 1) c += QStringLiteral("text-align:center;");
        else if (align == 2) c += QStringLiteral("text-align:right;");
        else if (align == 3) c += QStringLiteral("text-align:justify;");
        if (indent > 0) c += QStringLiteral("margin-left:%1pt;").arg(indent / 20.0, 0, 'f', 1);
        if (cb > 0 && cb < colors.size() && colors.at(cb).isValid())
            c += QStringLiteral("background-color:") + colors.at(cb).name(QColor::HexRgb) + ';';
        return c;
    }
};

static QVector<QColor> parseRtfColorTable(const QString &latin)
{
    QVector<QColor> colors;
    colors.append(QColor(0, 0, 0)); // 索引 0 = auto
    int pos = latin.indexOf(QStringLiteral("\\colortbl"));
    if (pos < 0)
        return colors;
    const int semi = latin.indexOf('}', pos);
    const QString tbl = latin.mid(pos, semi < 0 ? -1 : semi - pos);
    QRegularExpression entryRe(QStringLiteral("\\\\red(-?\\d+)\\\\green(-?\\d+)\\\\blue(-?\\d+)"));
    QRegularExpressionMatchIterator it = entryRe.globalMatch(tbl);
    while (it.hasNext()) {
        QRegularExpressionMatch m = it.next();
        colors.append(QColor(m.captured(1).toInt(), m.captured(2).toInt(), m.captured(3).toInt()));
        if (colors.size() > 4096)
            break;
    }
    return colors;
}

bool isRtfSkipDest(const QString &w)
{
    static const QSet<QString> dests = []() {
        QSet<QString> s;
        const char *names[] = {"fonttbl", "colortbl", "stylesheet", "info", "header", "footer",
                               "headerl", "headerr", "footerl", "footerr", "listtable", "listoverridetable",
                               "revtbl", "rsidtbl", "generator", "themedata", "colorschememapping",
                               "latentstyles", "datastore", "xmlnstbl", "object", "fldinst", "bkmkstart",
                               "bkmkend", "listname", "listid", "listlevel", "filetbl", "nonshppict"};
        for (const char *n : names)
            s.insert(QString::fromLatin1(n));
        return s;
    }();
    return dests.contains(w);
}

Result importRtf(const QString &path)
{
    Result res;
    res.kind = "rtf";
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        res.note = QStringLiteral("无法读取文件");
        res.html = textToPlainTip(res.note);
        return res;
    }
    const QByteArray raw = f.readAll();
    const QString latin = QString::fromLatin1(raw);
    int cp = 936;
    QRegularExpressionMatch cm = QRegularExpression(QStringLiteral("\\\\ansicpg(\\d+)")).match(latin);
    if (cm.hasMatch())
        cp = cm.captured(1).toInt();
    QTextCodec *codec = QTextCodec::codecForName(rtfCodecName(cp).toLatin1());
    if (!codec)
        codec = QTextCodec::codecForName("UTF-8");

    const QVector<QColor> rtfColors = parseRtfColorTable(latin);
    RtfState st;
    QVector<RtfState> stack;
    QString htmlBody, curPara, plainAll;
    QString cellBuf, tableHtml;
    QStringList rowCells;
    bool tableOpen = false;
    auto flushTable = [&]() {
        if (!tableOpen)
            return;
        htmlBody += tableHtml + QStringLiteral("</table>\n");
        tableHtml.clear();
        tableOpen = false;
    };
    QString spanCss, spanBuf;
    QByteArray hexBuf;
    int ucSkip = 0;

    auto flushSpan = [&]() {
        if (spanBuf.isEmpty())
            return;
        if (spanCss.isEmpty())
            curPara += spanBuf;
        else
            curPara += QStringLiteral("<span style=\"%1\">%2</span>").arg(spanCss, spanBuf);
        spanBuf.clear();
    };
    auto emitText = [&](const QString &s) {
        if (s.isEmpty() || st.skip)
            return;
        plainAll += s;
        const QString css = st.css(rtfColors);
        if (css != spanCss) {
            flushSpan();
            spanCss = css;
        }
        spanBuf += s.toHtmlEscaped();
    };
    auto flushHex = [&]() {
        if (hexBuf.isEmpty())
            return;
        QString s = codec ? codec->toUnicode(hexBuf) : QString::fromLatin1(hexBuf);
        hexBuf.clear();
        emitText(s);
    };
    auto endPara = [&]() {
        flushHex();
        flushSpan();
        if (!curPara.trimmed().isEmpty()) {
            if (st.inTable) {
                if (!cellBuf.isEmpty()) cellBuf += QStringLiteral("<br/>");
                cellBuf += curPara;
            } else {
                flushTable();
                htmlBody += QStringLiteral("<p style=\"%1\">%2</p>\n").arg(st.paraCss(rtfColors), curPara);
                if (!plainAll.endsWith('\n'))
                    plainAll += '\n';
            }
        }
        curPara.clear();
        spanCss.clear();
    };

    const int n = raw.size();
    int i = 0;
    while (i < n) {
        char c = raw.at(i);
        if (st.inPict && c != '{' && c != '}' && c != '\\') {
            if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'))
                st.pictData.append(c);
            ++i;
            continue;
        }
        if (c == '{') {
            flushHex();
            stack.append(st);
            ++i;
            continue;
        }
        if (c == '}') {
            flushHex();
            if (st.inPict && !st.pictData.isEmpty()) {
                QByteArray img = QByteArray::fromHex(st.pictData);
                st.pictData.clear();
                QString saved = img.isEmpty() ? QString()
                                              : Images::saveImageBytes(img, st.pictExt);
                if (!saved.isEmpty()) {
                    flushHex();
                    flushSpan();
                    if (!curPara.trimmed().isEmpty())
                        endPara();
                    htmlBody += imageHtml(saved) + QStringLiteral("\n");
                    if (!plainAll.isEmpty() && !plainAll.endsWith('\n'))
                        plainAll += '\n';
                    plainAll += QStringLiteral("［图片］\n");
                }
            }
            if (!stack.isEmpty())
                st = stack.takeLast();
            ++i;
            continue;
        }
        if (c == '\\') {
            ++i;
            if (i >= n)
                break;
            char nx = raw.at(i);
            if (nx == '*') {
                flushHex();
                ++i;
                while (i < n && (raw.at(i) == ' ' || raw.at(i) == '\r' || raw.at(i) == '\n'))
                    ++i;
                // \*\shppict 组内包含真正的 \pict 图片数据，不能整组跳过
                if (raw.mid(i, 7) == "shppict") {
                    i += 7;
                    continue;
                }
                st.skip = true;
                continue;
            }
            if (nx == '\'') {
                ++i;
                int hi = i < n ? QString(QChar(raw.at(i))).toInt(nullptr, 16) : -1;
                // 手工解析两位十六进制
                auto hexVal = [](char h) -> int {
                    if (h >= '0' && h <= '9') return h - '0';
                    if (h >= 'a' && h <= 'f') return h - 'a' + 10;
                    if (h >= 'A' && h <= 'F') return h - 'A' + 10;
                    return -1;
                };
                (void)hi;
                if (i + 1 < n) {
                    int v1 = hexVal(raw.at(i)), v2 = hexVal(raw.at(i + 1));
                    if (v1 >= 0 && v2 >= 0) {
                        i += 2;
                        if (st.skip) {
                            // 跳过目标里的文本
                        } else if (ucSkip > 0) {
                            --ucSkip;
                        } else {
                            hexBuf.append(char((v1 << 4) | v2));
                        }
                        continue;
                    }
                }
                continue;
            }
            if (nx == '\\' || nx == '{' || nx == '}') {
                flushHex();
                ++i;
                emitText(QString(QChar(nx)));
                continue;
            }
            if (nx == '~') {
                flushHex();
                ++i;
                emitText(QString(QChar(0x00A0)));
                continue;
            }
            if (nx == '_' || nx == '-') {
                flushHex();
                ++i;
                if (nx == '_')
                    emitText(QStringLiteral("-"));
                continue;
            }
            if (!((nx >= 'a' && nx <= 'z') || (nx >= 'A' && nx <= 'Z'))) {
                ++i;
                continue;
            }
            // 控制字
            int wstart = i;
            while (i < n && ((raw.at(i) >= 'a' && raw.at(i) <= 'z') || (raw.at(i) >= 'A' && raw.at(i) <= 'Z')))
                ++i;
            const QString word = QString::fromLatin1(raw.mid(wstart, i - wstart)).toLower();
            bool hasParam = false;
            int param = 0;
            int sign = 1;
            int pstart = i;
            if (i < n && raw.at(i) == '-') {
                sign = -1;
                ++i;
            }
            int dstart = i;
            while (i < n && raw.at(i) >= '0' && raw.at(i) <= '9')
                ++i;
            if (i > dstart) {
                hasParam = true;
                param = sign * raw.mid(dstart, i - dstart).toInt();
            } else {
                i = pstart;
            }
            if (i < n && raw.at(i) == ' ')
                ++i;
            if (word == "ansicpg" && hasParam) {
                QTextCodec *nc = QTextCodec::codecForName(rtfCodecName(param).toLatin1());
                if (nc)
                    codec = nc;
                continue;
            }
            if (word == "pict") {
                flushHex();
                st.inPict = true;
                st.skip = true;
                st.pictExt = QStringLiteral("png");
                st.pictData.clear();
                continue;
            }
            if (st.inPict) {
                if (word == "pngblip")
                    st.pictExt = QStringLiteral("png");
                else if (word == "jpegblip")
                    st.pictExt = QStringLiteral("jpg");
                else if (word == "emfblip")
                    st.pictExt = QStringLiteral("emf");
                else if (word == "wmetafile")
                    st.pictExt = QStringLiteral("wmf");
                else if (word == "macpict")
                    st.pictExt = QStringLiteral("pict");
                continue;
            }
            if (st.skip)
                continue;
            if (isRtfSkipDest(word)) {
                flushHex();
                st.skip = true;
                continue;
            }
            flushHex();
            if (word == "uc") {
                st.uc = hasParam ? param : 1;
            } else if (word == "u") {
                int v = hasParam ? param : 0;
                if (v < 0)
                    v += 65536;
                emitText(QString(QChar((ushort)(v & 0xFFFF))));
                ucSkip = qMax(0, st.uc);
            } else if (word == "b") {
                st.bold = hasParam ? (param != 0) : true;
            } else if (word == "i") {
                st.italic = hasParam ? (param != 0) : true;
            } else if (word == "ul") {
                st.underline = hasParam ? (param != 0) : true;
            } else if (word == "ulnone") {
                st.underline = false;
            } else if (word == "strike") {
                st.strike = hasParam ? (param != 0) : true;
            } else if (word == "plain") {
                st.bold = st.italic = st.underline = st.strike = false;
                st.cf = st.hl = 0;
                st.fs = 24;
                st.vAlign.clear();
            } else if (word == "pard") {
                st.align = 0;
                st.indent = 0;
                st.cb = 0;
            } else if (word == "fs" && hasParam && param > 0) {
                st.fs = qBound(4, param, 400);
            } else if (word == "cf" && hasParam) {
                st.cf = qMax(0, param);
            } else if (word == "cb" && hasParam) {
                st.cb = qMax(0, param);
            } else if (word == "highlight" && hasParam) {
                st.hl = qMax(0, param);
            } else if (word == "qc") {
                st.align = 1;
            } else if (word == "qr") {
                st.align = 2;
            } else if (word == "qj") {
                st.align = 3;
            } else if (word == "ql") {
                st.align = 0;
            } else if (word == "li" && hasParam) {
                st.indent = qMax(0, param);
            } else if (word == "super") {
                st.vAlign = QStringLiteral("super");
            } else if (word == "sub") {
                st.vAlign = QStringLiteral("sub");
            } else if (word == "nosupersub") {
                st.vAlign.clear();
            } else if (word == "trowd") {
                flushHex();
                flushSpan();
                endPara();
                st.inTable = true;
                rowCells.clear();
                cellBuf.clear();
            } else if (word == "cell") {
                flushHex();
                flushSpan();
                if (!curPara.trimmed().isEmpty()) {
                    if (!cellBuf.isEmpty()) cellBuf += QStringLiteral("<br/>");
                    cellBuf += curPara;
                    curPara.clear();
                }
                if (st.inTable) {
                    QString css = QStringLiteral("padding:4px 6px;border:1px solid #b8b8b8;");
                    if (st.cb > 0 && st.cb < rtfColors.size() && rtfColors.at(st.cb).isValid())
                        css += QStringLiteral("background-color:") + rtfColors.at(st.cb).name(QColor::HexRgb) + ';';
                    rowCells += QStringLiteral("<td style=\"%1\">%2</td>").arg(css, cellBuf.trimmed());
                    cellBuf.clear();
                    spanCss.clear();
                    plainAll += QStringLiteral("\t");
                }
            } else if (word == "row") {
                flushHex();
                flushSpan();
                if (st.inTable && !rowCells.isEmpty()) {
                    if (!tableOpen) {
                        tableHtml = QStringLiteral("<table border=\"1\" cellspacing=\"0\" cellpadding=\"4\" "
                                                   "style=\"border-collapse:collapse;margin:6px 0 10px 0;\">");
                        tableOpen = true;
                    }
                    tableHtml += QStringLiteral("<tr>") + rowCells.join(QString()) + QStringLiteral("</tr>");
                    if (!plainAll.endsWith('\n'))
                        plainAll += '\n';
                }
                rowCells.clear();
                cellBuf.clear();
                spanCss.clear();
            } else if (word == "par") {
                endPara();
            } else if (word == "line") {
                flushSpan();
                curPara += QStringLiteral("<br/>");
                plainAll += '\n';
            } else if (word == "tab") {
                flushSpan();
                curPara += QStringLiteral("&nbsp;&nbsp;&nbsp;&nbsp;");
                plainAll += '\t';
            } else if (word == "emdash") {
                emitText(QString::fromUtf8("—"));
            } else if (word == "endash") {
                emitText(QString::fromUtf8("–"));
            } else if (word == "bullet") {
                emitText(QString::fromUtf8("•"));
            } else if (word == "lquote") {
                emitText(QString::fromUtf8("‘"));
            } else if (word == "rquote") {
                emitText(QString::fromUtf8("’"));
            } else if (word == "ldblquote") {
                emitText(QString::fromUtf8("“"));
            } else if (word == "rdblquote") {
                emitText(QString::fromUtf8("”"));
            }
            continue;
        }
        if (c == '\r' || c == '\n') {
            ++i;
            continue;
        }
        if (st.skip) {
            ++i;
            continue;
        }
        if (ucSkip > 0) {
            --ucSkip;
            ++i;
            continue;
        }
        flushHex();
        emitText(QString(QChar(uchar(c))));
        ++i;
    }
    flushHex();
    endPara();
    flushTable();
    if (htmlBody.trimmed().isEmpty()) {
        res.kind = "empty";
        res.note = QStringLiteral("未能从 RTF 中解析出文本");
        res.html = textToPlainTip(res.note);
        return res;
    }
    res.html = QStringLiteral("<div style=\"font-size:12pt;\">%1</div>").arg(htmlBody);
    res.plain = plainAll.trimmed();
    return res;
}

// ---------------------------------------------------------------- ODT

QString xmlAttr(const QXmlStreamAttributes &attrs, const QString &local)
{
    for (const QXmlStreamAttribute &a : attrs) {
        if (a.name() == local || a.name().endsWith(QLatin1Char(':') + local))
            return a.value().toString();
    }
    // 有时命名空间处理后 qualifiedName 带前缀
    for (const QXmlStreamAttribute &a : attrs) {
        if (a.qualifiedName().endsWith(QLatin1Char(':') + local))
            return a.value().toString();
    }
    return QString();
}

struct OdtStyle {
    QString css;
    QString parent;
};
using OdtStyleMap = QHash<QString, OdtStyle>;

QString odtLenToCss(const QString &v)
{
    if (v.isEmpty() || v == "auto")
        return QString();
    bool ok = false;
    double num = v.toDouble(&ok);
    if (!ok)
        return v;
    if (v.endsWith("mm")) return QStringLiteral("%1pt").arg(num * 72.0 / 25.4, 0, 'f', 1);
    if (v.endsWith("cm")) return QStringLiteral("%1pt").arg(num * 72.0 / 2.54, 0, 'f', 1);
    if (v.endsWith("in")) return QStringLiteral("%1pt").arg(num * 72.0, 0, 'f', 1);
    if (v.endsWith("pt") || v.endsWith("px") || v.endsWith("em"))
        return QStringLiteral("%1%2").arg(num).arg(v.right(2));
    return QStringLiteral("%1pt").arg(num, 0, 'f', 1);
}

QString odtPropsToCss(const QXmlStreamAttributes &attrs, const QString &kind)
{
    QString css;
    auto add = [&](const char *local, const char *prop, bool len = false) {
        const QString v = xmlAttr(attrs, QString::fromLatin1(local));
        if (v.isEmpty() || v == "auto")
            return;
        css += QString::fromLatin1(prop) + (len ? odtLenToCss(v) : v) + ';';
    };
    if (kind == QLatin1String("paragraph-properties")) {
        const QString align = xmlAttr(attrs, QStringLiteral("text-align"));
        if (align == QLatin1String("center")) css += QStringLiteral("text-align:center;");
        else if (align == QLatin1String("right") || align == QLatin1String("end")) css += QStringLiteral("text-align:right;");
        else if (align == QLatin1String("justify")) css += QStringLiteral("text-align:justify;");
        add("background-color", "background-color:");
        add("margin-left", "margin-left:", true);
        add("margin-right", "margin-right:", true);
        add("padding-left", "padding-left:", true);
        add("padding-right", "padding-right:", true);
    } else if (kind == QLatin1String("text-properties")) {
        const QString fs = xmlAttr(attrs, QStringLiteral("font-size"));
        if (!fs.isEmpty()) css += QStringLiteral("font-size:") + odtLenToCss(fs) + ';';
        add("color", "color:");
        add("background-color", "background-color:");
        const QString fw = xmlAttr(attrs, QStringLiteral("font-weight"));
        if (fw == QLatin1String("bold") || fw == QLatin1String("700") || fw == QLatin1String("800") || fw == QLatin1String("900"))
            css += QStringLiteral("font-weight:700;");
        else if (fw == QLatin1String("normal"))
            css += QStringLiteral("font-weight:400;");
        const QString fs2 = xmlAttr(attrs, QStringLiteral("font-style"));
        if (fs2 == QLatin1String("italic") || fs2 == QLatin1String("oblique"))
            css += QStringLiteral("font-style:italic;");
        QString deco;
        const QString ul = xmlAttr(attrs, QStringLiteral("text-underline-style"));
        if (!ul.isEmpty() && ul != QLatin1String("none")) deco = QStringLiteral("underline");
        const QString st = xmlAttr(attrs, QStringLiteral("text-line-through-style"));
        if (!st.isEmpty() && st != QLatin1String("none"))
            deco = deco.isEmpty() ? QStringLiteral("line-through") : QStringLiteral("underline line-through");
        if (!deco.isEmpty()) css += QStringLiteral("text-decoration:") + deco + ';';
        const QString fn = xmlAttr(attrs, QStringLiteral("font-name"));
        if (!fn.isEmpty()) css += QStringLiteral("font-family:'") + fn + QStringLiteral("';");
    }
    return css;
}

void parseOdtStylesXml(const QString &xml, OdtStyleMap &out)
{
    if (xml.isEmpty())
        return;
    QXmlStreamReader r(xml);
    while (!r.atEnd()) {
        r.readNext();
        if (!r.isStartElement())
            continue;
        const QString n = r.name().toString();
        if (n != QLatin1String("style") && n != QLatin1String("default-style"))
            continue;
        const QString name = xmlAttr(r.attributes(), QStringLiteral("name"));
        const QString family = xmlAttr(r.attributes(), QStringLiteral("family"));
        const QString parent = xmlAttr(r.attributes(), QStringLiteral("parent-style-name"));
        OdtStyle st;
        st.parent = parent;
        while (!r.atEnd()) {
            r.readNext();
            if (r.isEndElement() && r.name() == n)
                break;
            if (!r.isStartElement())
                continue;
            const QString pn = r.name().toString();
            if (pn == QLatin1String("paragraph-properties") || pn == QLatin1String("text-properties"))
                st.css += odtPropsToCss(r.attributes(), pn);
            else if (pn == QLatin1String("map") || pn == QLatin1String("tab-stops"))
                r.skipCurrentElement();
        }
        if (n == QLatin1String("default-style")) {
            if (family == QLatin1String("paragraph")) out.insert(QStringLiteral("__default_para__"), st);
            else if (family == QLatin1String("text")) out.insert(QStringLiteral("__default_text__"), st);
        } else if (!name.isEmpty()) {
            out.insert(name, st);
        }
    }
}

QString odtStyleCss(const OdtStyleMap &styles, const QString &name, int depth = 0)
{
    if (name.isEmpty() || depth > 8)
        return QString();
    OdtStyleMap::const_iterator it = styles.constFind(name);
    if (it == styles.constEnd())
        return QString();
    return odtStyleCss(styles, it.value().parent, depth + 1) + it.value().css;
}

QString odtImageTag(const QString &hrefIn, const QByteArray &zip, const QVector<ZipEntry> &entries)
{
    QString href = hrefIn.trimmed();
    while (href.startsWith("./"))
        href = href.mid(2);
    while (href.startsWith('/'))
        href = href.mid(1);
    if (href.isEmpty())
        return QString();
    QByteArray raw;
    if (!zipExtract(zip, href, &raw)) {
        // 尝试解码百分号
        QString dec = QUrl::fromPercentEncoding(href.toUtf8());
        if (dec != href)
            zipExtract(zip, dec, &raw);
    }
    if (raw.isEmpty())
        return QString();
    QString saved = Images::saveImageBytes(raw, QFileInfo(href).suffix());
    if (saved.isEmpty())
        return QString();
    return QStringLiteral("<img src=\"%1\"%2 />").arg(Images::relPath(saved), fitImgAttrs(saved));
}

QString parseOdtInline(QXmlStreamReader &r, const QString &endName, const QByteArray &zip,
                       const QVector<ZipEntry> &entries, const OdtStyleMap &styles);

QString odtBlocks(QXmlStreamReader &r, const QString &endName, const QByteArray &zip,
                  const QVector<ZipEntry> &entries, const OdtStyleMap &styles);

QString odtTable(QXmlStreamReader &r, const QByteArray &zip, const QVector<ZipEntry> &entries,
                 const OdtStyleMap &styles)
{
    QString rowsHtml;
    bool firstRow = true;
    while (!r.atEnd()) {
        r.readNext();
        if (r.isEndElement() && r.name() == QLatin1String("table"))
            break;
        if (r.isStartElement() && r.name() == QLatin1String("table-row")) {
            QString cells;
            while (!r.atEnd()) {
                r.readNext();
                if (r.isEndElement() && r.name() == QLatin1String("table-row"))
                    break;
                if (r.isStartElement() && (r.name() == QLatin1String("table-cell")
                                           || r.name() == QLatin1String("covered-table-cell"))) {
                    const QString cellName = r.name().toString();
                    QString inner = odtBlocks(r, cellName, zip, entries, styles);
                    const QString style = firstRow
                        ? QStringLiteral(" style=\"padding:4px 6px;border:1px solid #b8b8b8;background-color:#eef2f8;font-weight:600;\"")
                        : QStringLiteral(" style=\"padding:4px 6px;border:1px solid #b8b8b8;\"");
                    cells += QStringLiteral("<td%1>%2</td>").arg(style, inner);
                }
            }
            rowsHtml += QStringLiteral("<tr>") + cells + QStringLiteral("</tr>");
            firstRow = false;
        }
    }
    return QStringLiteral("<table border=\"1\" cellspacing=\"0\" cellpadding=\"4\" "
                          "style=\"border-collapse:collapse;margin:0 0 10px 0;\">%1</table>").arg(rowsHtml);
}

QString odtBlocks(QXmlStreamReader &r, const QString &endName, const QByteArray &zip,
                  const QVector<ZipEntry> &entries, const OdtStyleMap &styles)
{
    QString out;
    while (!r.atEnd()) {
        r.readNext();
        if (r.isEndElement() && r.name() == endName)
            break;
        if (!r.isStartElement())
            continue;
        const QString name = r.name().toString();
        const QString sCss = odtStyleCss(styles, xmlAttr(r.attributes(), QStringLiteral("style-name")));
        if (name == QLatin1String("p")) {
            QString inner = parseOdtInline(r, name, zip, entries, styles);
            if (!inner.trimmed().isEmpty()) {
                QString css = sCss;
                if (!css.contains("margin:")) css += QStringLiteral("margin:0 0 6px 0;");
                out += QStringLiteral("<p style=\"%1\">%2</p>").arg(css, inner);
            }
        } else if (name == QLatin1String("h")) {
            int lvl = 1;
            QString lv = xmlAttr(r.attributes(), QStringLiteral("outline-level"));
            if (!lv.isEmpty())
                lvl = qBound(1, lv.toInt(), 4);
            QString inner = parseOdtInline(r, name, zip, entries, styles);
            if (!inner.trimmed().isEmpty()) {
                QString css = QStringLiteral("font-weight:700;") + sCss;
                if (!css.contains("font-size:")) css += QStringLiteral("font-size:%1pt;").arg(qMax(11, 20 - lvl * 2));
                if (!css.contains("margin:")) css += QStringLiteral("margin:8px 0 4px 0;");
                out += QStringLiteral("<h%1 style=\"%2\">%3</h%1>").arg(lvl).arg(css, inner);
            }
        } else if (name == QLatin1String("table")) {
            out += odtTable(r, zip, entries, styles);
        } else if (name == QLatin1String("frame")) {
            QString inner = parseOdtInline(r, name, zip, entries, styles);
            if (inner.contains(QStringLiteral("<img")))
                out += QStringLiteral("<p align=\"center\" style=\"margin:6px 0;\">") + inner + QStringLiteral("</p>");
            else if (!inner.trimmed().isEmpty()) {
                QString css = sCss;
                if (!css.contains("margin:")) css += QStringLiteral("margin:0 0 6px 0;");
                out += QStringLiteral("<p style=\"%1\">%2</p>").arg(css, inner);
            }
        } else if (name == QLatin1String("notes") || name == QLatin1String("annotation")) {
            r.skipCurrentElement();
        }
    }
    return out;
}

QString parseOdtInline(QXmlStreamReader &r, const QString &endName, const QByteArray &zip,
                       const QVector<ZipEntry> &entries, const OdtStyleMap &styles)
{
    QString out;
    while (!r.atEnd()) {
        r.readNext();
        if (r.isEndElement() && r.name() == endName)
            break;
        if (r.isStartElement()) {
            const QString name = r.name().toString();
            if (name == QLatin1String("s")) {
                int cnt = 1;
                QString c = xmlAttr(r.attributes(), QStringLiteral("c"));
                if (!c.isEmpty())
                    cnt = qBound(1, c.toInt(), 200);
                out += QString(cnt, QChar(0x00A0));
            } else if (name == QLatin1String("tab")) {
                out += QStringLiteral("&nbsp;&nbsp;&nbsp;&nbsp;");
            } else if (name == QLatin1String("line-break")) {
                out += QStringLiteral("<br/>");
            } else if (name == QLatin1String("image")) {
                QString href = xmlAttr(r.attributes(), QStringLiteral("href"));
                QString tag = odtImageTag(href, zip, entries);
                if (!tag.isEmpty())
                    out += tag;
                r.skipCurrentElement();
            } else if (name == QLatin1String("note") || name == QLatin1String("annotation")) {
                r.skipCurrentElement();
            } else if (name == QLatin1String("a") || name == QLatin1String("span")
                       || name == QLatin1String("bookmark") || name == QLatin1String("bookmark-start")
                       || name == QLatin1String("bookmark-end")) {
                if (name == QLatin1String("a") || name == QLatin1String("span")) {
                    const QString sCss = odtStyleCss(styles, xmlAttr(r.attributes(), QStringLiteral("style-name")));
                    QString inner = parseOdtInline(r, name, zip, entries, styles);
                    if (!inner.isEmpty() && !sCss.isEmpty())
                        out += QStringLiteral("<span style=\"%1\">%2</span>").arg(sCss, inner);
                    else
                        out += inner;
                }
            }
        } else if (r.isCharacters()) {
            out += r.text().toString().toHtmlEscaped();
        }
    }
    return out;
}

Result importOdt(const QString &path)
{
    Result res;
    res.kind = "odt";
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        res.note = QStringLiteral("无法读取文件");
        res.html = textToPlainTip(res.note);
        return res;
    }
    const QByteArray zip = f.readAll();
    QVector<ZipEntry> entries = parseZip(zip);
    if (entries.isEmpty()) {
        res.note = QStringLiteral("不是有效的 ODT 文件");
        res.html = textToPlainTip(res.note);
        return res;
    }
    QString xml = zipText(zip, entries, QStringLiteral("content.xml"));
    if (xml.isEmpty()) {
        res.note = QStringLiteral("ODT 缺少 content.xml");
        res.html = textToPlainTip(res.note);
        return res;
    }
    OdtStyleMap styles;
    parseOdtStylesXml(xml, styles);
    parseOdtStylesXml(zipText(zip, entries, QStringLiteral("styles.xml")), styles);
    const QString defCss = styles.value(QStringLiteral("__default_para__")).css
                         + styles.value(QStringLiteral("__default_text__")).css;

    QXmlStreamReader r(xml);
    QString body;
    // 定位 office:text 并解析其内容
    while (!r.atEnd()) {
        r.readNext();
        if (r.isStartElement() && r.name() == QLatin1String("text")) {
            body = odtBlocks(r, QStringLiteral("text"), zip, entries, styles);
            break;
        }
        if (r.isStartElement() && r.name() == QLatin1String("body")) {
            // 继续向下找 text
        }
    }
    if (body.trimmed().isEmpty()) {
        res.note = QStringLiteral("未从 ODT 中找到正文");
        res.html = textToPlainTip(res.note);
        return res;
    }
    const QString rootCss = defCss.isEmpty() ? QStringLiteral("font-size:12pt;") : defCss;
    res.html = QStringLiteral("<div style=\"%1\">%2</div>").arg(rootCss, body);
    res.plain = htmlToPlain(res.html);
    return res;
}

// ---------------------------------------------------------------- EPUB

Result importEpub(const QString &path)
{
    Result res;
    res.kind = "epub";
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        res.note = QStringLiteral("无法读取文件");
        res.html = textToPlainTip(res.note);
        return res;
    }
    const QByteArray zip = f.readAll();
    QVector<ZipEntry> entries = parseZip(zip);
    if (entries.isEmpty()) {
        res.note = QStringLiteral("不是有效的 EPUB 文件");
        res.html = textToPlainTip(res.note);
        return res;
    }
    QString opfPath;
    QString container = zipText(zip, entries, QStringLiteral("META-INF/container.xml"));
    if (!container.isEmpty()) {
        QRegularExpressionMatch m = QRegularExpression(QStringLiteral("full-path\\s*=\\s*\"([^\"]+)\"")).match(container);
        if (m.hasMatch())
            opfPath = m.captured(1);
    }
    QStringList htmlFiles;
    QString title;
    QString opfDir;
    if (!opfPath.isEmpty()) {
        opfDir = QFileInfo(opfPath).path();
        if (opfDir == ".")
            opfDir.clear();
        QString opf = zipText(zip, entries, opfPath);
        // manifest: id -> href
        QMap<QString, QString> manifest;
        QRegularExpression itemRe(QStringLiteral("<item\\b[^>]*>"), QRegularExpression::CaseInsensitiveOption);
        QRegularExpressionMatchIterator iit = itemRe.globalMatch(opf);
        while (iit.hasNext()) {
            QString tag = iit.next().captured(0);
            QRegularExpression idRe(QStringLiteral("\\bid\\s*=\\s*\"([^\"]+)\""));
            QRegularExpression hrefRe(QStringLiteral("\\bhref\\s*=\\s*\"([^\"]+)\""));
            QRegularExpressionMatch idm = idRe.match(tag), hm = hrefRe.match(tag);
            if (idm.hasMatch() && hm.hasMatch())
                manifest.insert(idm.captured(1), hm.captured(1));
        }
        QRegularExpression refRe(QStringLiteral("<itemref\\b[^>]*\\bidref\\s*=\\s*\"([^\"]+)\""));
        QRegularExpressionMatchIterator rit = refRe.globalMatch(opf);
        while (rit.hasNext()) {
            QString idref = rit.next().captured(1);
            QString href = manifest.value(idref);
            if (href.isEmpty())
                continue;
            QString full = opfDir.isEmpty() ? href : opfDir + "/" + href;
            htmlFiles << full;
        }
        QRegularExpressionMatch tm = QRegularExpression(QStringLiteral("<dc:title[^>]*>([^<]*)</dc:title>")).match(opf);
        if (tm.hasMatch())
            title = tm.captured(1).trimmed();
    }
    if (htmlFiles.isEmpty()) {
        for (const ZipEntry &e : entries) {
            QString low = e.name.toLower();
            if (low.endsWith(".xhtml") || low.endsWith(".html") || low.endsWith(".htm"))
                htmlFiles << e.name;
        }
    }
    if (htmlFiles.isEmpty()) {
        res.note = QStringLiteral("EPUB 中没有可读的章节");
        res.html = textToPlainTip(res.note);
        return res;
    }
    QStringList blocks;
    auto decodeImg = [&](const QString &href, const QString &docDir) -> QString {
        QString p = href;
        int q = p.indexOf(QRegExp("[?#]"));
        if (q >= 0) p = p.left(q);
        p = QUrl::fromPercentEncoding(p.toUtf8());
        QString full = p;
        if (!p.startsWith('/') && !docDir.isEmpty())
            full = docDir + "/" + p;
        // 规范化路径
        full = QDir::cleanPath(full);
        while (full.startsWith('/'))
            full = full.mid(1);
        QByteArray raw;
        if (!zipExtract(zip, full, &raw)) {
            // 有些书 href 已含目录
            if (!zipExtract(zip, p, &raw))
                return QString();
        }
        QString saved = Images::saveImageBytes(raw, QFileInfo(p).suffix());
        return saved.isEmpty() ? QString() : Images::relPath(saved);
    };
    for (const QString &hf : htmlFiles) {
        QString xhtml = zipText(zip, entries, hf);
        if (xhtml.isEmpty())
            continue;
        const QString docDir = QFileInfo(hf).path() == "." ? QString() : QFileInfo(hf).path();
        // 取 body
        QRegularExpression bodyRe(QStringLiteral("<body\\b[^>]*>([\\s\\S]*?)</body>"),
                                  QRegularExpression::CaseInsensitiveOption);
        QRegularExpressionMatch bm = bodyRe.match(xhtml);
        QString body = bm.hasMatch() ? bm.captured(1) : xhtml;
        body.remove(QRegularExpression(QStringLiteral("<head\\b[^>]*>[\\s\\S]*?</head>"),
                                       QRegularExpression::CaseInsensitiveOption));
        body.remove(QRegularExpression(QStringLiteral("<script\\b[^>]*>[\\s\\S]*?</script>"),
                                       QRegularExpression::CaseInsensitiveOption));
        body.remove(QRegularExpression(QStringLiteral("<style\\b[^>]*>[\\s\\S]*?</style>"),
                                       QRegularExpression::CaseInsensitiveOption));
        // 图片替换为占位符
        QStringList imgHtml;
        QRegularExpression imgRe(QStringLiteral("<img\\b[^>]*\\bsrc\\s*=\\s*[\"']([^\"']+)[\"'][^>]*>"),
                                 QRegularExpression::CaseInsensitiveOption);
        {
            QString out;
            int last = 0;
            QRegularExpressionMatchIterator it = imgRe.globalMatch(body);
            while (it.hasNext()) {
                QRegularExpressionMatch m = it.next();
                out += body.mid(last, m.capturedStart() - last);
                QString rel = decodeImg(m.captured(1), docDir);
                if (!rel.isEmpty()) {
                    out += QStringLiteral("\n[[IMG%1]]\n").arg(imgHtml.size());
                    imgHtml << QStringLiteral("<p align=\"center\" style=\"margin:6px 0;\"><img src=\"%1\" /></p>").arg(rel.toHtmlEscaped());
                }
                last = m.capturedEnd();
            }
            out += body.mid(last);
            body = out;
        }
        // 块级结束标签换行
        body.replace(QRegularExpression(QStringLiteral("</(p|div|section|article|li|ul|ol|blockquote|tr|table|h[1-6]|pre)>|\\<br\\s*/?>"),
                                        QRegularExpression::CaseInsensitiveOption),
                     QStringLiteral("\n"));
        body.replace(QRegularExpression(QStringLiteral("<td\\b[^>]*>"), QRegularExpression::CaseInsensitiveOption),
                     QStringLiteral("\t"));
        body.remove(QRegularExpression(QStringLiteral("<[^>]+>")));
        // 实体解码（转成纯文本，保留换行）
        QString withBreaks = body;
        withBreaks.replace(QStringLiteral("\n"), QStringLiteral("<br/>"));
        QString decoded = QTextDocumentFragment::fromHtml(withBreaks).toPlainText();
        QStringList lines = decoded.split('\n');
        for (QString line : lines) {
            line = line.trimmed();
            if (line.isEmpty())
                continue;
            // 行内图片占位符
            QRegularExpression ph(QStringLiteral("\\[\\[IMG(\\d+)\\]\\]"));
            if (ph.match(line).hasMatch()) {
                int last = 0;
                QRegularExpressionMatchIterator it = ph.globalMatch(line);
                while (it.hasNext()) {
                    QRegularExpressionMatch m = it.next();
                    QString pre = line.mid(last, m.capturedStart() - last).trimmed();
                    if (!pre.isEmpty())
                        blocks << QStringLiteral("<p style=\"margin:0 0 6px 0;\">%1</p>").arg(pre.toHtmlEscaped());
                    int idx = m.captured(1).toInt();
                    if (idx >= 0 && idx < imgHtml.size())
                        blocks << imgHtml.at(idx);
                    last = m.capturedEnd();
                }
                QString post = line.mid(last).trimmed();
                if (!post.isEmpty())
                    blocks << QStringLiteral("<p style=\"margin:0 0 6px 0;\">%1</p>").arg(post.toHtmlEscaped());
            } else {
                blocks << QStringLiteral("<p style=\"margin:0 0 6px 0;\">%1</p>").arg(line.toHtmlEscaped());
            }
        }
    }
    if (blocks.isEmpty()) {
        res.note = QStringLiteral("未从 EPUB 中提取到内容");
        res.html = textToPlainTip(res.note);
        return res;
    }
    if (!title.isEmpty())
        res.title = title;
    res.html = QStringLiteral("<div style=\"font-size:12pt;\">%1</div>").arg(blocks.join(QString()));
    res.plain = htmlToPlain(res.html);
    return res;
}

// ---------------------------------------------------------------- PPTX

Result importPptx(const QString &path)
{
    Result res;
    res.kind = "pptx";
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        res.note = QStringLiteral("无法读取文件");
        res.html = textToPlainTip(res.note);
        return res;
    }
    const QByteArray zip = f.readAll();
    QVector<ZipEntry> entries = parseZip(zip);
    if (entries.isEmpty()) {
        res.note = QStringLiteral("不是有效的 PPTX 文件");
        res.html = textToPlainTip(res.note);
        return res;
    }
    QMap<int, QString> slides;
    for (const ZipEntry &e : entries) {
        QRegularExpressionMatch m = QRegularExpression(QStringLiteral("^ppt/slides/slide(\\d+)\\.xml$"),
                                                        QRegularExpression::CaseInsensitiveOption).match(e.name);
        if (m.hasMatch())
            slides.insert(m.captured(1).toInt(), e.name);
    }
    if (slides.isEmpty()) {
        res.note = QStringLiteral("PPTX 中没有幻灯片");
        res.html = textToPlainTip(res.note);
        return res;
    }
    QString htmlBody, plainAll;
    int slideNo = 0;
    for (QMap<int, QString>::const_iterator sit = slides.constBegin(); sit != slides.constEnd(); ++sit) {
        ++slideNo;
        const QString xml = zipText(zip, entries, sit.value());
        if (xml.isEmpty())
            continue;
        htmlBody += QStringLiteral("<h3 style=\"margin:10px 0 4px 0;\">幻灯片 %1</h3>").arg(slideNo);
        plainAll += QStringLiteral("【幻灯片 %1】\n").arg(slideNo);
        QXmlStreamReader r(xml);
        QString curPara;
        auto flushP = [&]() {
            if (!curPara.trimmed().isEmpty()) {
                htmlBody += QStringLiteral("<p style=\"margin:0 0 4px 0;\">%1</p>").arg(curPara.toHtmlEscaped());
                plainAll += curPara + "\n";
            }
            curPara.clear();
        };
        while (!r.atEnd()) {
            r.readNext();
            if (r.isStartElement() && r.name() == QLatin1String("t")) {
                curPara += r.readElementText();
            } else if (r.isStartElement() && r.name() == QLatin1String("br")) {
                curPara += '\n';
            } else if (r.isEndElement() && r.name() == QLatin1String("p")) {
                flushP();
            }
        }
        flushP();
        // 幻灯片图片
        QString relsXml = zipText(zip, entries, QStringLiteral("ppt/slides/_rels/slide%1.xml.rels").arg(sit.key()));
        if (!relsXml.isEmpty()) {
            QRegularExpression relRe(QStringLiteral("<Relationship\\b[^>]*>"));
            QRegularExpressionMatchIterator it = relRe.globalMatch(relsXml);
            while (it.hasNext()) {
                QString tag = it.next().captured(0);
                if (!tag.contains(QStringLiteral("/image")))
                    continue;
                QRegularExpressionMatch tm = QRegularExpression(QStringLiteral("\\bTarget\\s*=\\s*\"([^\"]+)\"")).match(tag);
                if (!tm.hasMatch())
                    continue;
                QString target = tm.captured(1);
                QString full = target.startsWith('/') ? target.mid(1)
                                                      : QDir::cleanPath(QStringLiteral("ppt/slides/") + target);
                QByteArray raw;
                if (!zipExtract(zip, full, &raw))
                    continue;
                QString saved = Images::saveImageBytes(raw, QFileInfo(full).suffix());
                if (!saved.isEmpty()) {
                    htmlBody += QStringLiteral("<p align=\"center\" style=\"margin:6px 0;\"><img src=\"%1\"%2 /></p>")
                                    .arg(Images::relPath(saved), fitImgAttrs(saved));
                    plainAll += QStringLiteral("［图片］\n");
                }
            }
        }
    }
    if (htmlBody.trimmed().isEmpty()) {
        res.note = QStringLiteral("未从 PPTX 中提取到内容");
        res.html = textToPlainTip(res.note);
        return res;
    }
    res.html = QStringLiteral("<div style=\"font-size:12pt;\">%1</div>").arg(htmlBody);
    res.plain = plainAll.trimmed();
    return res;
}

Result importFile(const QString &path)
{
    Result res;
    QFileInfo fi(path);
    QString ext = fi.suffix().toLower();
    res.title = fi.completeBaseName();

    if (!fi.exists()) {
        res.note = QStringLiteral("文件不存在");
        res.html = textToPlainTip(res.note);
        return res;
    }

    if (ext == "html" || ext == "htm") {
        QFile f(path);
        if (!f.open(QIODevice::ReadOnly)) {
            res.note = QStringLiteral("无法读取文件");
            return res;
        }
        res.kind = "html";
        res.html = processHtmlImages(decodeText(f.readAll()), QDir(fi.absolutePath()));
        res.plain = htmlToPlain(res.html);
        return res;
    }
    if (ext == "md" || ext == "markdown" || ext == "mdown" || ext == "mkd") {
        QFile f(path);
        if (!f.open(QIODevice::ReadOnly)) {
            res.note = QStringLiteral("无法读取文件");
            return res;
        }
        res.kind = "md";
        res.isMarkdown = true;
        res.plain = rewriteMarkdownImages(decodeText(f.readAll()), QDir(fi.absolutePath()));
        res.html.clear();
        return res;
    }
    if (ext == "docx" || ext == "docm") {
        Result r = importDocx(path);
        r.title = res.title;
        return r;
    }
    if (ext == "xlsx" || ext == "xlsm") {
        Result r = importXlsx(path);
        r.title = res.title;
        return r;
    }
    if (ext == "csv" || ext == "tsv") {
        Result r = importCsv(path, ext == "tsv" ? QChar('\t') : QChar(','));
        r.title = res.title;
        return r;
    }
    if (ext == "pdf") {
        PdfImport::Result pr = PdfImport::extract(path);
        res.kind = "pdf";
        if (!pr.ok) {
            res.note = pr.note;
            res.plain = pr.note;
            res.html = textToPlainTip(pr.note);
            return res;
        }
        // 磁盘文件名由系统提供真实 Unicode；元数据 /Title 一旦被检出乱码或经过修复，
        // 说明导出器写入了双重编码，此时优先采用磁盘文件名（同样做乱码修复）。
        QString fileTitle = PdfImport::repairMojibake(res.title).trimmed();
        QString metaTitle = PdfImport::repairMojibake(pr.title).trimmed();
        auto hasWeirdLatin = [](const QString &s) {
            int n = 0;
            for (QChar c : s)
                if (c.unicode() >= 0x00c0 && c.unicode() <= 0x00ff) ++n;
            return n;
        };
        const bool metaClean = !metaTitle.isEmpty() && hasWeirdLatin(metaTitle) == 0;
        if (!pr.titleGarbled && metaClean)
            res.title = metaTitle;
        else
            res.title = fileTitle.isEmpty() ? (metaTitle.isEmpty() ? res.title : metaTitle) : fileTitle;
        res.html = pr.html;
        res.plain = pr.plain;
        return res;
    }
    if (ext == "rtf") {
        Result r = importRtf(path);
        if (r.title.isEmpty()) r.title = res.title;
        return r;
    }
    if (ext == "odt") {
        Result r = importOdt(path);
        if (r.title.isEmpty()) r.title = res.title;
        return r;
    }
    if (ext == "epub") {
        Result r = importEpub(path);
        if (r.title.isEmpty()) r.title = res.title;
        return r;
    }
    if (ext == "pptx" || ext == "ppsx") {
        Result r = importPptx(path);
        if (r.title.isEmpty()) r.title = res.title;
        return r;
    }
    if (ext == "doc" || ext == "xls" || ext == "ppt" || ext == "wps" || ext == "et") {
        res.kind = "empty";
        res.readonly = true;
        res.note = QStringLiteral("旧版 .%1 二进制格式暂不支持直接解析：请先用 Office/WPS 另存为 .%2 后重新导入。")
                       .arg(ext, (ext == "xls" || ext == "et") ? QStringLiteral("xlsx")
                                 : (ext == "ppt" ? QStringLiteral("pptx") : QStringLiteral("docx")));
        res.html = textToPlainTip(res.note);
        res.plain = res.note;
        return res;
    }
    // 图片
    {
        QImage probe;
        QFile f(path);
        if (f.open(QIODevice::ReadOnly)) {
            QByteArray raw = f.readAll();
            if (probe.loadFromData(raw) && !probe.isNull()) {
                QString saved = Images::saveImageBytes(raw, ext);
                if (!saved.isEmpty()) {
                    res.kind = "image";
                    res.readonly = true;
                    res.html = imageHtml(saved);
                    res.plain.clear();
                    return res;
                }
            }
        }
    }
    // 其余按纯文本处理
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        res.note = QStringLiteral("无法读取文件");
        res.html = textToPlainTip(res.note);
        return res;
    }
    QByteArray raw = f.readAll();
    // 二进制探测（含 NUL 且不是文本编码）
    if (raw.left(4096).contains(char(0)) && !(raw.startsWith("\xFF\xFE") || raw.startsWith("\xFE\xFF"))) {
        res.kind = "empty";
        res.readonly = true;
        res.note = QStringLiteral("不支持的二进制文件类型：.%1").arg(ext);
        res.html = textToPlainTip(res.note);
        return res;
    }
    res.kind = "text";
    res.plain = decodeText(raw);
    res.html = textToHtml(res.plain);
    return res;
}

QString textToPlainTip(const QString &text)
{
    return QString("<p>%1</p>").arg(text.toHtmlEscaped());
}

} // namespace DocImport
