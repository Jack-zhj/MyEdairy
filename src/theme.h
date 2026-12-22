#ifndef NOTEPAD_THEME_H
#define NOTEPAD_THEME_H

#include <QHash>
#include <QList>
#include <QPair>
#include <QString>

// 10 套浅色主题 + 由少量基础色派生整套配色的 QSS 生成（与 Python 版配色公式一致）。
namespace Theme {

const char *const kDefault = "classic";

QList<QPair<QString, QString>> list();          // [(key, 显示名), ...]
bool exists(const QString &key);
QString label(const QString &key);
QHash<QString, QString> palette(const QString &key);
QString buildStyle(const QString &key, int baseFontPx = 13);

} // namespace Theme

#endif // NOTEPAD_THEME_H
