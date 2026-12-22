#ifndef NOTEPAD_MARKDOWN_H
#define NOTEPAD_MARKDOWN_H

#include <QHash>
#include <QString>

// 轻量 Markdown 渲染器（移植自 md_render.py），输出 Qt 富文本 HTML。
// 支持标题、粗体/斜体/删除线/行内代码、围栏与缩进代码块、列表与任务列表、
// 引用、分割线、表格、链接、图片、自动链接。
namespace Markdown {

bool looksLikeCode(const QString &text);
bool looksLikeMarkdown(const QString &text);
QString detectLang(const QString &code);

QString renderMarkdown(const QString &src, const QHash<QString, QString> &pal);
QString renderCode(const QString &text, const QHash<QString, QString> &pal,
                   const QString &lang = QString());

} // namespace Markdown

#endif // NOTEPAD_MARKDOWN_H
