#include "htmlstore.h"

#include <QRegularExpression>
#include <zlib.h>

namespace HtmlStore {

namespace {
const char *kMagic = "z1:";
}

QString minifyQtHtml(const QString &html)
{
    if (html.size() < kPackLimit)
        return html;
    if (!html.left(800).contains(QStringLiteral("qrichtext")))
        return html;
    QString x = html;
    static const QRegularExpression reDoctype(QStringLiteral("<!DOCTYPE[^>]*>"),
                                              QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression reHead(QStringLiteral("<head>.*?</head>"),
                                           QRegularExpression::CaseInsensitiveOption | QRegularExpression::DotMatchesEverythingOption);
    static const QRegularExpression reHtmlTag(QStringLiteral("</?html[^>]*>"),
                                              QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression reJunk(
        QStringLiteral("\\s*(?:margin-top|margin-bottom|margin-left|margin-right|-qt-block-indent|text-indent|-qt-user-state)\\s*:\\s*[^;\"]+;"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression reDefaultSize(
        QStringLiteral("\\s*style=\"\\s*font-size:\\s*15px;?\\s*\""),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression reEmptyStyle(QStringLiteral("\\s*style\\s*=\\s*\"\\s*\""),
                                                 QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression rePlainSpan(QStringLiteral("<span\\s*>(.*?)</span>"),
                                                QRegularExpression::CaseInsensitiveOption | QRegularExpression::DotMatchesEverythingOption);
    x.remove(reDoctype);
    x.remove(reHead);
    x.remove(reHtmlTag);
    x.remove(reJunk);
    x.remove(reDefaultSize);
    x.remove(reEmptyStyle);
    QString prev;
    while (prev != x) {
        prev = x;
        x.replace(rePlainSpan, QStringLiteral("\\1"));
    }
    x.remove(reEmptyStyle);
    return x;
}

QString pack(const QString &html)
{
    if (html.isEmpty())
        return html;
    if (html.startsWith(QLatin1String(kMagic)))
        return html;
    QString minified = minifyQtHtml(html);
    if (minified.size() < kPackLimit)
        return minified;
    QByteArray raw = minified.toUtf8();
    QByteArray comp = zlibCompress(raw, 6);
    if (comp.isEmpty())
        return minified;
    return QString::fromLatin1(kMagic) + QString::fromLatin1(comp.toBase64());
}

QString unpack(const QString &value)
{
    if (value.isEmpty() || !value.startsWith(QLatin1String(kMagic)))
        return value;
    QByteArray raw = QByteArray::fromBase64(value.mid(3).toLatin1());
    bool ok = false;
    QByteArray plain = zlibDecompress(raw, &ok);
    if (!ok)
        return QString();
    return QString::fromUtf8(plain);
}

bool isPacked(const QString &value)
{
    return value.startsWith(QLatin1String(kMagic));
}

QByteArray zlibCompress(const QByteArray &raw, int level)
{
    if (raw.isEmpty())
        return QByteArray();
    uLongf bound = compressBound((uLong)raw.size());
    QByteArray out((int)bound, '\0');
    int rc = compress2(reinterpret_cast<Bytef *>(out.data()), &bound,
                       reinterpret_cast<const Bytef *>(raw.constData()),
                       (uLong)raw.size(), level);
    if (rc != Z_OK)
        return QByteArray();
    out.truncate((int)bound);
    return out;
}

QByteArray zlibDecompress(const QByteArray &raw, bool *ok)
{
    if (ok) *ok = false;
    if (raw.isEmpty())
        return QByteArray();
    z_stream zs;
    memset(&zs, 0, sizeof(zs));
    if (inflateInit(&zs) != Z_OK)
        return QByteArray();
    zs.next_in = reinterpret_cast<Bytef *>(const_cast<char *>(raw.constData()));
    zs.avail_in = (uInt)raw.size();
    QByteArray out;
    char buf[65536];
    int rc = Z_OK;
    while (true) {
        zs.next_out = reinterpret_cast<Bytef *>(buf);
        zs.avail_out = sizeof(buf);
        rc = inflate(&zs, Z_NO_FLUSH);
        int produced = (int)(sizeof(buf) - zs.avail_out);
        if (produced > 0)
            out.append(buf, produced);
        if (rc == Z_STREAM_END)
            break;
        if (rc != Z_OK && rc != Z_BUF_ERROR) {
            inflateEnd(&zs);
            return QByteArray();
        }
        if (rc == Z_BUF_ERROR && zs.avail_in == 0)
            break;
    }
    inflateEnd(&zs);
    if (rc != Z_STREAM_END)
        return QByteArray();
    if (ok) *ok = true;
    return out;
}

} // namespace HtmlStore
