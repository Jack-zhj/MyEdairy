#ifndef NOTEPAD_VERSION_H
#define NOTEPAD_VERSION_H

// 版本沿用 Python 原版 v2.2 的迭代序列：v2.10 为 C++ 原生版当前版本。
// 每次迭代只需修改此处，安装脚本 installer.nsi / res/app.rc 同步对应数值。
#include <QString>

namespace AppVersion {

static const char *kVersion = "v2.10";
static const char *kUpdateDate = "2026-12-28";

inline QString title()
{
    return QStringLiteral("记事本 ") + QLatin1String(kVersion);
}

inline QString fullLine()
{
    return QStringLiteral("版本 %1 · 更新日期 %2")
        .arg(QLatin1String(kVersion), QLatin1String(kUpdateDate));
}

inline QString infoLine()
{
    return QStringLiteral("版本：%1　更新日期：%2")
        .arg(QLatin1String(kVersion), QLatin1String(kUpdateDate));
}

} // namespace AppVersion

#endif // NOTEPAD_VERSION_H
