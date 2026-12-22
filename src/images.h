#ifndef NOTEPAD_IMAGES_H
#define NOTEPAD_IMAGES_H

#include <QByteArray>
#include <QImage>
#include <QString>
#include <QUrl>

// 图片统一管理（与 Python 版 image_support.py 的落盘规则一致）：
//   · 正文图片存到 数据目录/图片/，正文里只存相对路径 "图片/xxx.png"
//   · 文件名 img_YYYYMMDD_HHMMSS_<md5前10位><ext>，内容相同则复用已有文件
//   · 超过 2000px 的位图落盘时等比缩小
namespace Images {

const int kMaxInsertWidth = 640;
const int kMaxKeepEdge = 2000;

void setBaseDir(const QString &workDir);
QString baseDir();
QString imageDir(bool create = true);
QString relPath(const QString &absPath);
bool isImageFile(const QString &path);

QString saveBytes(const QByteArray &raw, const QString &ext = QStringLiteral(".png"));
QString saveQImage(const QImage &img);
QString saveImageBytes(const QByteArray &raw, const QString &ext = QString(),
                       const QString &mime = QString());
QString importFile(const QString &src);
QString resolvePath(const QString &src);
QImage loadImage(const QString &src);
bool decodeDataUri(const QString &src, QByteArray *raw, QString *mime);

} // namespace Images

#endif // NOTEPAD_IMAGES_H
