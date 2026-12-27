#include "images.h"

#include <QBuffer>
#include <QCache>
#include <QCryptographicHash>
#include <QRegExp>
#include <QDateTime>
#include <QMutex>
#include <QMutexLocker>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QImageReader>
#include <QIODevice>
#include <QSaveFile>

namespace Images {

namespace {
QString g_baseDir;

QString md5Hex(const QByteArray &raw)
{
    return QString::fromLatin1(QCryptographicHash::hash(raw, QCryptographicHash::Md5).toHex());
}

QString uniquePath(const QString &dir, const QString &name)
{
    QString path = QDir(dir).filePath(name);
    if (!QFileInfo::exists(path))
        return path;
    QString stem = QFileInfo(name).completeBaseName();
    QString ext = QFileInfo(name).suffix();
    int i = 1;
    while (true) {
        QString cand = QDir(dir).filePath(QString("%1_%2%3").arg(stem).arg(i)
                                          .arg(ext.isEmpty() ? QString() : "." + ext));
        if (!QFileInfo::exists(cand))
            return cand;
        ++i;
    }
}
} // namespace

void setBaseDir(const QString &workDir)
{
    if (!workDir.isEmpty())
        g_baseDir = QDir(workDir).absolutePath();
}

QString baseDir()
{
    return g_baseDir;
}

QString imageDir(bool create)
{
    QString d = QDir(g_baseDir).filePath(QStringLiteral("图片"));
    if (create)
        QDir().mkpath(d);
    return d;
}

QString relPath(const QString &absPath)
{
    QString rel = QDir(g_baseDir).relativeFilePath(absPath);
    return QDir::fromNativeSeparators(rel);
}

bool isImageFile(const QString &path)
{
    QImageReader r(path);
    return r.canRead();
}

QString saveBytes(const QByteArray &raw, const QString &ext)
{
    if (raw.isEmpty())
        return QString();
    QString d = imageDir(true);
    QString digest = md5Hex(raw);
    // 内容去重：同一张图重复粘贴只占一份空间
    QDir dir(d);
    const QFileInfoList list = dir.entryInfoList(QDir::Files);
    for (const QFileInfo &fi : list) {
        if (!fi.fileName().contains(digest.left(10)) || fi.size() != raw.size())
            continue;
        QFile f(fi.absoluteFilePath());
        if (f.open(QIODevice::ReadOnly) && md5Hex(f.readAll()) == digest)
            return fi.absoluteFilePath();
    }
    QString e = ext.isEmpty() ? QStringLiteral(".png") : ext.toLower();
    if (!e.startsWith('.')) e.prepend('.');
    QString name = QString("img_%1_%2%3")
                       .arg(QDateTime::currentDateTime().toString("yyyyMMdd_HHmmss"), digest.left(10), e);
    QString path = uniquePath(d, name);
    QSaveFile out(path);
    out.setDirectWriteFallback(true);
    if (!out.open(QIODevice::WriteOnly))
        return QString();
    out.write(raw);
    if (!out.commit())
        return QString();
    return path;
}

QString saveQImage(const QImage &img)
{
    if (img.isNull())
        return QString();
    QImage im = img;
    if (qMax(im.width(), im.height()) > kMaxKeepEdge)
        im = im.scaled(kMaxKeepEdge, kMaxKeepEdge, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    QByteArray raw;
    QBuffer buf(&raw);
    buf.open(QIODevice::WriteOnly);
    if (!im.save(&buf, "PNG"))
        return QString();
    buf.close();
    return saveBytes(raw, QStringLiteral(".png"));
}

QString saveImageBytes(const QByteArray &raw, const QString &ext, const QString &mime)
{
    if (raw.isEmpty())
        return QString();
    QString e = ext.trimmed().toLower();
    if (!e.isEmpty() && !e.startsWith('.'))
        e.prepend('.');
    if (e.isEmpty() && !mime.isEmpty()) {
        if (mime.contains("png")) e = ".png";
        else if (mime.contains("jpeg") || mime.contains("jpg")) e = ".jpg";
        else if (mime.contains("gif")) e = ".gif";
        else if (mime.contains("bmp")) e = ".bmp";
        else if (mime.contains("webp")) e = ".webp";
        else if (mime.contains("svg")) e = ".svg";
    }
    if (e == ".jpe" || e == ".jpeg") e = ".jpg";
    // 仅读图片头获取尺寸：Word/PDF 中常含 4000px 以上大图，原样落盘会让
    // 图片体积、加密仓库体积以及后续加载/搜索/退出全线变慢
    QBuffer headBuf(const_cast<QByteArray *>(&raw));
    headBuf.open(QIODevice::ReadOnly);
    QImageReader head(&headBuf);
    head.setDecideFormatFromContent(true);
    const QSize dim = head.size();
    const bool tooLarge = dim.isValid() && qMax(dim.width(), dim.height()) > kMaxKeepEdge;
    QImage img;
    bool qtOk = img.loadFromData(raw) && !img.isNull();
    if (qtOk) {
        static const QStringList okExts = QStringList()
            << ".png" << ".jpg" << ".jpeg" << ".gif" << ".bmp" << ".webp"
            << ".tif" << ".tiff" << ".ico" << ".ppm" << ".pgm" << ".pbm" << ".xbm" << ".xpm";
        if (!tooLarge && !e.isEmpty() && okExts.contains(e)) {
            QString p = saveBytes(raw, e);
            if (!p.isEmpty())
                return p;
        }
        // 超限大图等比缩放；JPEG 按 JPEG 质量 88 重编码以控制体积，其余统一 PNG
        QImage scaled = img;
        if (qMax(scaled.width(), scaled.height()) > kMaxKeepEdge)
            scaled = scaled.scaled(kMaxKeepEdge, kMaxKeepEdge, Qt::KeepAspectRatio, Qt::SmoothTransformation);
        QByteArray buf;
        if ((e == ".jpg" || e == ".jpeg") && scaled.hasAlphaChannel() == false) {
            QBuffer qb(&buf);
            qb.open(QIODevice::WriteOnly);
            if (scaled.save(&qb, "JPG", 88))
                return saveBytes(buf, ".jpg");
        }
        QBuffer qb(&buf);
        qb.open(QIODevice::WriteOnly);
        if (scaled.save(&qb, "PNG"))
            return saveBytes(buf, ".png");
        return saveQImage(scaled);
    }
    return QString();
}

QString importFile(const QString &src)
{
    if (src.isEmpty() || !QFileInfo::exists(src))
        return QString();
    QFile f(src);
    if (!f.open(QIODevice::ReadOnly))
        return QString();
    QByteArray raw = f.readAll();
    return saveImageBytes(raw, QFileInfo(src).suffix());
}

bool decodeDataUri(const QString &src, QByteArray *raw, QString *mime)
{
    if (!src.startsWith("data:", Qt::CaseInsensitive))
        return false;
    int comma = src.indexOf(',');
    if (comma < 0)
        return false;
    QString meta = src.mid(5, comma - 5);
    QString data = src.mid(comma + 1);
    if (mime) *mime = meta.section(';', 0, 0);
    if (meta.contains(";base64", Qt::CaseInsensitive)) {
        if (raw) *raw = QByteArray::fromBase64(data.toLatin1());
    } else {
        if (raw) *raw = QUrl::fromPercentEncoding(data.toUtf8()).toUtf8();
    }
    return raw ? !raw->isEmpty() : true;
}

static QString cleanSrc(const QString &s)
{
    QString v = s.trimmed();
    if (v.size() >= 2 && ((v.startsWith('"') && v.endsWith('"')) || (v.startsWith('\'') && v.endsWith('\''))))
        v = v.mid(1, v.size() - 2);
    return v.trimmed();
}

QString resolvePath(const QString &srcIn)
{
    QString v = cleanSrc(srcIn);
    if (v.isEmpty())
        return QString();
    QString low = v.toLower();
    if (low.startsWith("data:") || low.startsWith("http://") || low.startsWith("https://")
        || low.startsWith("//") || low.startsWith("about:") || low.startsWith("javascript:")
        || low.startsWith("cid:"))
        return QString();
    // 图片以内容哈希命名且不会原地覆盖：缓存已解析成功的相对路径，
    // 大文档大量图片重绘/滚动时不再对每个 src 反复做多路 QFileInfo 磁盘探测
    static QHash<QString, QString> s_hitCache;
    static QMutex s_hitMutex;
    const QString cacheKey = g_baseDir + QLatin1Char('|') + v;
    {
        QMutexLocker lk(&s_hitMutex);
        auto it = s_hitCache.constFind(cacheKey);
        if (it != s_hitCache.constEnd())
            return it.value();
    }
    QString resolved;
    QStringList variants;
    variants << v;
    QString decoded = QUrl::fromPercentEncoding(v.toUtf8());
    if (decoded != v)
        variants << decoded;
    for (QString cand : variants) {
        if (cand.toLower().startsWith("file:")) {
            QString lf = QUrl(cand).toLocalFile();
            if (!lf.isEmpty())
                cand = lf;
            else
                cand = cand.mid(5);
        }
        cand = QDir::fromNativeSeparators(cand);
        // 去掉查询串 / 锚点
        QString q = cand;
        int qp = q.indexOf(QRegExp("[?#]"));
        if (qp >= 0) q = q.left(qp);
        QStringList tries;
        if (QDir::isAbsolutePath(cand)) {
            tries << cand;
        } else {
            tries << QDir(g_baseDir).filePath(cand)
                  << QDir(imageDir(false)).filePath(cand)
                  << QDir(imageDir(false)).filePath(QFileInfo(cand).fileName())
                  << QDir::current().filePath(cand);
        }
        tries << cand;
        if (q != cand) {
            tries << QDir(g_baseDir).filePath(q)
                  << QDir(imageDir(false)).filePath(q);
        }
        for (const QString &t : tries) {
            if (!t.isEmpty() && QFileInfo(t).isFile()) {
                resolved = QFileInfo(t).absoluteFilePath();
                break;
            }
        }
        if (!resolved.isEmpty())
            break;
    }
    if (!resolved.isEmpty()) {
        QMutexLocker lk(&s_hitMutex);
        if (s_hitCache.size() > 4096)
            s_hitCache.clear();
        s_hitCache.insert(cacheKey, resolved);
    }
    return resolved;
}

QImage loadImage(const QString &src)
{
    if (src.trimmed().isEmpty())
        return QImage();
    if (src.startsWith("data:", Qt::CaseInsensitive)) {
        QByteArray raw;
        if (decodeDataUri(src, &raw, nullptr)) {
            QImage img;
            if (img.loadFromData(raw) && !img.isNull())
                return img;
        }
        return QImage();
    }
    QString path = resolvePath(src);
    if (path.isEmpty()) {
        QString low = src.toLower();
        if (low.startsWith("http://") || low.startsWith("https://") || low.startsWith("qrc:"))
            path = src;
    }
    if (path.isEmpty())
        return QImage();
    // 图片资源以内容哈希命名且不可变，跨文档切换/重绘时直接复用解码结果，
    // 避免每次打开文档或重绘都重新读盘解码大图导致点击/滚动卡顿
    const QFileInfo fi(path);
    static QCache<QString, QImage> cache(96 * 1024);   // 约 96MB
    static QMutex cacheMutex;
    QString key = path;
    if (fi.exists())
        key += QStringLiteral("|%1|%2").arg(fi.size()).arg(fi.lastModified().toMSecsSinceEpoch());
    {
        QMutexLocker locker(&cacheMutex);
        if (QImage *hit = cache.object(key))
            return *hit;
    }
    // 大图按显示需求缩放解码：编辑器中图片最大插入宽度 640px，PDF/DOCX 导出
    // 亦会限幅，避免为 2000px 图片分配数十 MB 内存并长时间阻塞 UI 重绘
    QImage img;
    const int kMaxDecodeEdge = 1600;
    QImageReader reader(path);
    reader.setAutoTransform(true);
    const QSize full = reader.size();
    if (full.isValid() && qMax(full.width(), full.height()) > kMaxDecodeEdge) {
        QSize scaled = full.scaled(kMaxDecodeEdge, kMaxDecodeEdge, Qt::KeepAspectRatio);
        reader.setScaledSize(scaled);
    }
    img = reader.read();
    if (img.isNull())
        img.load(path);
    if (!img.isNull()) {
        const int cost = qMax(1, int((qint64)img.width() * img.height() * qMax(1, img.depth() / 8) / 1024));
        QMutexLocker locker(&cacheMutex);
        cache.insert(key, new QImage(img), cost);
    }
    return img;
}

} // namespace Images
