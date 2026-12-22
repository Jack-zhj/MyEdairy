#ifndef NOTEPAD_DOCIMPORT_H
#define NOTEPAD_DOCIMPORT_H

#include <QByteArray>
#include <QString>
#include <QStringList>

// 文件导入：txt/md/html/docx/xlsx/csv/tsv/pdf/rtf/odt/epub/pptx/图片 → Qt 富文本 HTML。
// DOCX/XLSX/ODT/EPUB/PPTX 通过内置的最小 ZIP 读取器 + XML 解析完成；
// PDF 由内置纯 C++ 解析器（pdfimport）提取文本与图片，无需 Office 或第三方库。
namespace DocImport {

struct Result {
    QString title;       // 默认取文件名（不含后缀）
    QString html;        // 富文本 HTML（写入 content_html）
    QString plain;       // 纯文本（写入 content）
    QString kind;        // html / md / text / docx / xlsx / csv / pdf / rtf / odt / epub / pptx / image / empty
    bool isMarkdown = false;
    bool readonly = false;
    QString note;        // 失败或降级说明（如「不支持 PDF」）
};

Result importFile(const QString &path);

// 最小 ZIP 读取（仅读；支持 store / deflate，非 zip64）
QStringList zipNames(const QByteArray &zip);
bool zipExtract(const QByteArray &zip, const QString &name, QByteArray *out);

QString htmlToPlain(const QString &html);

} // namespace DocImport

#endif // NOTEPAD_DOCIMPORT_H
