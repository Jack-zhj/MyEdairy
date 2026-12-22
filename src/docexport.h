#ifndef NOTEPAD_DOCEXPORT_H
#define NOTEPAD_DOCEXPORT_H

#include <QString>

// 文档导出：把正文 HTML（含相对图片路径 "图片/xxx.png"、data URI、表格、标题、加粗等）
// 转为 PDF / DOCX（含图片）/ RTF / ODT。
namespace DocExport {

bool writePdf(const QString &path, const QString &title, const QString &meta,
              const QString &bodyHtml, QString *err = nullptr);
bool writeDocx(const QString &path, const QString &title, const QString &meta,
               const QString &bodyHtml, QString *err = nullptr);
bool writeRtf(const QString &path, const QString &title, const QString &meta,
              const QString &bodyHtml, QString *err = nullptr);
bool writeOdt(const QString &path, const QString &title, const QString &meta,
              const QString &bodyHtml, QString *err = nullptr);

// 供测试/调用方复用：把正文包成带标题与元信息的完整文档 HTML
QString composeHtml(const QString &title, const QString &meta, const QString &bodyHtml);

} // namespace DocExport

#endif // NOTEPAD_DOCEXPORT_H
