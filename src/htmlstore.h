#ifndef NOTEPAD_HTMLSTORE_H
#define NOTEPAD_HTMLSTORE_H

#include <QByteArray>
#include <QString>

// 与 Python 版 html_store.py 完全兼容：
//   普通 HTML 原样保存；超过 64KB 的精简后压为 "z1:" + base64(zlib.compress(html, 6))。
// 另外 minifyQtHtml 会去掉 Qt 富文本默认样式的冗余属性，让 JSON 显著变小。
namespace HtmlStore {

const int kPackLimit = 64 * 1024;

QString minifyQtHtml(const QString &html);
QString pack(const QString &html);
QString unpack(const QString &value);
bool isPacked(const QString &value);

// 通用 zlib 工具（与 Python zlib / gzip 兼容）
QByteArray zlibCompress(const QByteArray &raw, int level = 6);
QByteArray zlibDecompress(const QByteArray &raw, bool *ok = nullptr);

} // namespace HtmlStore

#endif // NOTEPAD_HTMLSTORE_H
