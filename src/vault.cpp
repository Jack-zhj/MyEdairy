#include "vault.h"
#include "crypto.h"

#include <QDateTime>
#include <QRegExp>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QJsonValue>
#include <QSaveFile>
#include <QTextStream>
#include <QMutex>
#include <QMutexLocker>
#include <QHash>
#include <QCryptographicHash>
#include <cmath>
#ifdef Q_OS_WIN
#include <windows.h>
#endif

namespace Vault {

namespace {
// 会话内派生密钥与文件 Base64 收集缓存：避免每次保存都重复 20 万次 PBKDF2
// 以及反复读取/编码大体积原文件与图片，同时保持 DEDV1 文件格式完全兼容。
struct KeyCache {
    QString path;
    QByteArray passwordHash;
    QByteArray salt;
    QByteArray key;
};
struct B64Entry {
    qint64 size = -1;
    qint64 mtime = -1;
    QString b64;
};
QMutex g_cacheMutex;
KeyCache g_keyCache;
QHash<QString, B64Entry> g_b64Cache;
const qint64 kMaxB64CacheBytes = 256LL * 1024 * 1024;
qint64 g_b64CacheBytes = 0;
} // namespace

void clearCollectCache()
{
    QMutexLocker lk(&g_cacheMutex);
    g_b64Cache.clear();
    g_b64CacheBytes = 0;
}

QString humanSize(qint64 n)
{
    const char *units[] = {"B", "KB", "MB", "GB"};
    double v = (double)n;
    for (int i = 0; i < 4; ++i) {
        if (v < 1024.0 || i == 3) {
            return i == 0 ? QString("%1 %2").arg((qint64)v).arg(units[i])
                          : QString("%1 %2").arg(v, 0, 'f', 1).arg(units[i]);
        }
        v /= 1024.0;
    }
    return QString::number(n);
}

bool isVault(const QString &path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return false;
    QByteArray head = f.read(kMagicLen);
    return head == QByteArray(kMagic, kMagicLen);
}

VaultInfo info(const QString &path)
{
    VaultInfo it;
    QFileInfo fi(path);
    it.path = fi.absoluteFilePath();
    it.size = fi.size();
    it.mtime = fi.lastModified().toMSecsSinceEpoch() / 1000;
    it.sizeText = humanSize(it.size);
    it.mtimeText = fi.lastModified().toString("yyyy-MM-dd HH:mm:ss");
    return it;
}

QString backupDir(const QString &vaultPath)
{
    QString dir = QFileInfo(vaultPath).absolutePath();
    return QDir(dir).filePath(QStringLiteral("Backup"));
}

QStringList listBackups(const QString &vaultPath)
{
    QStringList result;
    QDir bd(backupDir(vaultPath));
    if (!bd.exists())
        return result;
    QStringList names = bd.entryList(QStringList() << QStringLiteral("*.data"), QDir::Files, QDir::Name);
    std::sort(names.begin(), names.end(), [](const QString &a, const QString &b) { return a > b; });
    for (const QString &fn : names) {
        QString fp = bd.filePath(fn);
        VaultInfo it = info(fp);
        result.append(fp);
    }
    return result;
}

void autoBackup(const QString &vaultPath, int keep)
{
    if (!QFileInfo::exists(vaultPath))
        return;
    QDir bd(backupDir(vaultPath));
    if (!QDir().mkpath(bd.absolutePath()))
        return;
    QString stamp = QDateTime::currentDateTime().toString("yyyyMMdd_HHmmss");
    QString base = QFileInfo(vaultPath).completeBaseName();
    QString dst = bd.filePath(QString("%1_%2.data").arg(base, stamp));
    int i = 1;
    while (QFileInfo::exists(dst)) {
        dst = bd.filePath(QString("%1_%2_%3.data").arg(base, stamp).arg(i++));
    }
    // 大仓库（含图片/原文件的 Base64）整份复制会显著拖慢每次保存与退出；
    // NTFS 同卷优先使用硬链接做 O(1) 快照，QSaveFile 以新文件原子替换仓库，
    // 旧 inode 由备份独立持有，既保留完整备份又几乎零成本。
    bool linked = false;
#ifdef Q_OS_WIN
    {
        QString srcW = QDir::toNativeSeparators(QFileInfo(vaultPath).absoluteFilePath());
        QString dstW = QDir::toNativeSeparators(QFileInfo(dst).absoluteFilePath());
        linked = CreateHardLinkW((LPCWSTR)dstW.utf16(), (LPCWSTR)srcW.utf16(), nullptr) != 0;
    }
#endif
    if (!linked) {
        QString tmp = dst + ".tmp";
        {
            QFile src(vaultPath);
            QSaveFile out(tmp);
            if (!src.open(QIODevice::ReadOnly) || !out.open(QIODevice::WriteOnly))
                return;
            char buf[1 << 20];
            while (!src.atEnd()) {
                qint64 n = src.read(buf, sizeof(buf));
                if (n <= 0) break;
                if (out.write(buf, n) != n) { out.cancelWriting(); return; }
            }
            out.commit();
        }
        QFile::remove(dst);
        if (!QFile::rename(tmp, dst)) {
            QFile::remove(tmp);
            return;
        }
    }
    // 只保留最近 keep 份
    QFileInfoList entries = QDir(bd.absolutePath()).entryInfoList(
        QStringList() << QStringLiteral("*.data"), QDir::Files, QDir::Time);
    // QDir::Time 可能同秒不稳定，按修改时间再排一次
    std::sort(entries.begin(), entries.end(), [](const QFileInfo &a, const QFileInfo &b) {
        return a.lastModified() > b.lastModified();
    });
    for (int idx = keep; idx < entries.size(); ++idx) {
        QFile::remove(entries.at(idx).absoluteFilePath());
    }
}

bool backupIfChanged(const QString &vaultPath, int keep)
{
    QFileInfo vf(vaultPath);
    if (!vf.exists())
        return false;
    // 最新备份与当前仓库的修改时间、体积完全一致 → 数据未变化，不重复生成
    QDir bd(backupDir(vaultPath));
    if (bd.exists()) {
        QFileInfoList entries = bd.entryInfoList(QStringList() << QStringLiteral("*.data"),
                                                 QDir::Files, QDir::Time);
        std::sort(entries.begin(), entries.end(), [](const QFileInfo &a, const QFileInfo &b) {
            return a.lastModified() > b.lastModified();
        });
        if (!entries.isEmpty()) {
            const QFileInfo &latest = entries.first();
            if (latest.size() == vf.size()
                && latest.lastModified().toMSecsSinceEpoch() == vf.lastModified().toMSecsSinceEpoch())
                return false;
        }
    }
    autoBackup(vaultPath, keep);
    return true;
}

bool save(const QJsonObject &payload, const QString &password, const QString &path,
          QString *err, const std::function<void(double)> &progress)
{
    auto fail = [&](const QString &msg) {
        if (err) *err = msg;
        return false;
    };
    const QByteArray pwdHash = QCryptographicHash::hash(password.toUtf8(), QCryptographicHash::Sha256);
    QByteArray salt, key;
    {
        QMutexLocker lk(&g_cacheMutex);
        if (g_keyCache.path == path && g_keyCache.passwordHash == pwdHash
            && g_keyCache.salt.size() == 16 && g_keyCache.key.size() == 32) {
            salt = g_keyCache.salt;
            key = g_keyCache.key;
        }
    }
    if (salt.size() != 16) {
        salt = Crypto::randomBytes(16);
        if (salt.size() != 16)
            return fail(QStringLiteral("随机数生成失败"));
        key = Crypto::deriveFernetKey(password, salt, kIterations);
        if (key.size() != 32)
            return fail(QStringLiteral("密钥派生失败"));
        QMutexLocker lk(&g_cacheMutex);
        g_keyCache.path = path;
        g_keyCache.passwordHash = pwdHash;
        g_keyCache.salt = salt;
        g_keyCache.key = key;
    }

    QByteArray raw = QJsonDocument(payload).toJson(QJsonDocument::Compact);

    QDir().mkpath(QFileInfo(path).absolutePath());

    // 自动保存只写仓库，不再每次增删改都生成备份；
    // 备份改为关闭窗口时生成（见 MainWindow::lockToTray / shutdown → backupIfChanged）。
    QSaveFile out(path);
    out.setDirectWriteFallback(true);
    if (!out.open(QIODevice::WriteOnly))
        return fail(QStringLiteral("无法写入仓库文件：%1").arg(out.errorString()));

    out.write(kMagic, kMagicLen);
    out.write(salt);
    qint64 total = raw.size();
    for (int i = 0; i < raw.size(); i += kSegSize) {
        QByteArray seg = raw.mid(i, kSegSize);
        QByteArray tok = Crypto::fernetEncrypt(key, seg);
        if (tok.isEmpty() || tok.size() > 0x7fffffff) {
            out.cancelWriting();
            return fail(QStringLiteral("加密失败"));
        }
        quint32 n = (quint32)tok.size();
        char lenBuf[4] = {char((n >> 24) & 0xff), char((n >> 16) & 0xff),
                          char((n >> 8) & 0xff), char(n & 0xff)};
        out.write(lenBuf, 4);
        out.write(tok);
        if (progress) {
            qint64 done = qMin<qint64>(total, (qint64)i + kSegSize);
            progress(total > 0 ? (double)done / (double)total : 1.0);
        }
    }
    if (!out.commit())
        return fail(QStringLiteral("写入仓库失败：%1").arg(out.errorString()));
    if (progress) progress(1.0);
    return true;
}

bool load(const QString &path, const QString &password, QJsonObject *payload,
          QString *err, const std::function<void(double)> &progress)
{
    auto fail = [&](const QString &msg) {
        if (err) *err = msg;
        return false;
    };
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return fail(QStringLiteral("无法打开仓库文件：%1").arg(f.errorString()));

    QByteArray head = f.read(kMagicLen + 16);
    if (head.size() < kMagicLen + 16 || head.left(kMagicLen) != QByteArray(kMagic, kMagicLen))
        return fail(QStringLiteral("不是有效的记事本加密仓库文件"));

    QByteArray salt = head.mid(kMagicLen, 16);
    QByteArray key = Crypto::deriveFernetKey(password, salt, kIterations);
    if (key.size() != 32)
        return fail(QStringLiteral("密钥派生失败"));

    qint64 totalSize = f.size();
    QByteArray all;
    bool first = true;
    while (true) {
        QByteArray lb = f.read(4);
        if (lb.isEmpty())
            break;
        if (lb.size() < 4)
            return fail(QStringLiteral("仓库文件已损坏（分段长度不完整）"));
        quint32 n = (quint32)(((unsigned char)lb.at(0) << 24) | ((unsigned char)lb.at(1) << 16) |
                              ((unsigned char)lb.at(2) << 8) | (unsigned char)lb.at(3));
        if (n == 0 || n > 64u * 1024u * 1024u)
            return fail(QStringLiteral("仓库文件已损坏（分段长度异常）"));
        QByteArray tok = f.read(n);
        if ((quint32)tok.size() != n)
            return fail(QStringLiteral("仓库文件已损坏（分段数据不完整）"));
        QString derr;
        QByteArray plain = Crypto::fernetDecrypt(key, tok, &derr);
        if (!derr.isEmpty()) {
            if (first)
                return fail(QStringLiteral("登录密码与仓库不匹配"));
            return fail(QStringLiteral("仓库校验失败：%1").arg(derr));
        }
        first = false;
        all.append(plain);
        if (progress && totalSize > 0)
            progress(qMin(1.0, (double)f.pos() / (double)totalSize));
    }
    if (progress) progress(1.0);

    QJsonParseError pe;
    QJsonDocument doc = QJsonDocument::fromJson(all, &pe);
    if (pe.error != QJsonParseError::NoError || !doc.isObject())
        return fail(QStringLiteral("仓库内容解析失败"));
    if (payload) *payload = doc.object();
    return true;
}

bool verifyPassword(const QString &path, const QString &password, QJsonObject *payload)
{
    QJsonObject tmp;
    if (!load(path, password, &tmp, nullptr))
        return false;
    if (payload) *payload = tmp;
    return true;
}

QStringList dataFiles()
{
    return QStringList() << QStringLiteral("日记数据.json") << QStringLiteral("日记目录.json")
                         << QStringLiteral("文档数据.json") << QStringLiteral("文档目录.json")
                         << QStringLiteral("account.json") << QStringLiteral("界面配置.json");
}

QStringList dataDirs()
{
    return QStringList() << QStringLiteral("原文件") << QStringLiteral("图片");
}

QJsonObject collect(const QString &workdir)
{
    QJsonObject payload;
    payload.insert("app", QStringLiteral("记事本"));
    payload.insert("format", QStringLiteral("vault-1"));
    qint64 now = QDateTime::currentMSecsSinceEpoch();
    payload.insert("createdAt", now);
    payload.insert("updatedAt", now);
    QJsonObject files;
    for (const QString &name : dataFiles()) {
        QFile f(QDir(workdir).filePath(name));
        if (f.open(QIODevice::ReadOnly))
            files.insert(name, QString::fromUtf8(f.readAll()));
    }
    payload.insert("files", files);
    QJsonObject dirs;
    for (const QString &d : dataDirs()) {
        QJsonObject entry;
        QDir dp(QDir(workdir).filePath(d));
        if (dp.exists()) {
            const QFileInfoList list = dp.entryInfoList(QDir::Files, QDir::Name);
            for (const QFileInfo &fi : list) {
                const QString abs = fi.absoluteFilePath();
                const qint64 sz = fi.size();
                const qint64 mt = fi.lastModified().toMSecsSinceEpoch();
                QString b64;
                {
                    QMutexLocker lk(&g_cacheMutex);
                    auto it = g_b64Cache.find(abs);
                    if (it != g_b64Cache.end() && it->size == sz && it->mtime == mt)
                        b64 = it->b64;
                }
                if (b64.isEmpty()) {
                    QFile f(abs);
                    if (f.open(QIODevice::ReadOnly)) {
                        b64 = QString::fromLatin1(f.readAll().toBase64());
                        QMutexLocker lk(&g_cacheMutex);
                        if (g_b64CacheBytes > kMaxB64CacheBytes) {
                            g_b64Cache.clear();
                            g_b64CacheBytes = 0;
                        }
                        if (sz >= 4096) {
                            B64Entry e;
                            e.size = sz;
                            e.mtime = mt;
                            e.b64 = b64;
                            g_b64Cache.insert(abs, e);
                            g_b64CacheBytes += sz;
                        }
                    }
                }
                if (!b64.isEmpty())
                    entry.insert(fi.fileName(), b64);
            }
        }
        dirs.insert(d, entry);
    }
    payload.insert("dirs", dirs);
    return payload;
}

static bool safeName(const QString &n)
{
    return !n.isEmpty() && n == QFileInfo(n).fileName() && n != "." && n != "..";
}

int restore(const QJsonObject &payload, const QString &workdir,
            const std::function<void(double)> &progress)
{
    clearCollectCache();
    QDir().mkpath(workdir);
    int n = 0;
    QJsonObject files = payload.value("files").toObject();
    QJsonObject dirs = payload.value("dirs").toObject();
    int total = files.size();
    for (auto dit = dirs.constBegin(); dit != dirs.constEnd(); ++dit) {
        if (dataDirs().contains(dit.key()))
            total += dit.value().toObject().size();
    }
    int done = 0;
    auto tick = [&]() {
        ++done;
        if (progress)
            progress(total > 0 ? qMin(1.0, (double)done / (double)total) : 1.0);
    };
    if (progress) progress(0.0);
    for (auto it = files.begin(); it != files.end(); ++it) {
        const QString name = it.key();
        if (!safeName(name)) continue;
        const QString text = it.value().isString() ? it.value().toString()
                                                   : QString::fromUtf8(QJsonDocument(it.value().toObject()).toJson(QJsonDocument::Compact));
        QSaveFile out(QDir(workdir).filePath(name));
        out.setDirectWriteFallback(true);
        if (!out.open(QIODevice::WriteOnly)) { tick(); continue; }
        out.write(text.toUtf8());
        if (out.commit()) ++n;
        tick();
    }
    for (auto it = dirs.begin(); it != dirs.end(); ++it) {
        const QString d = it.key();
        if (!dataDirs().contains(d)) { continue; }
        QJsonObject entry = it.value().toObject();
        QString dp = QDir(workdir).filePath(d);
        QDir().mkpath(dp);
        for (auto jt = entry.begin(); jt != entry.end(); ++jt) {
            const QString fn = jt.key();
            if (!safeName(fn)) { tick(); continue; }
            QByteArray raw = QByteArray::fromBase64(jt.value().toString().toLatin1());
            QFile f(QDir(dp).filePath(fn));
            if (f.open(QIODevice::WriteOnly)) {
                f.write(raw);
                f.close();
                ++n;
            }
            tick();
        }
    }
    if (progress) progress(1.0);
    return n;
}

int purgePlaintext(const QString &workdir)
{
    clearCollectCache();
    int removed = 0;
    for (const QString &name : dataFiles()) {
        if (name == QStringLiteral("account.json"))
            continue;
        QString p = QDir(workdir).filePath(name);
        if (QFileInfo::exists(p) && QFile::remove(p))
            ++removed;
    }
    for (const QString &d : dataDirs()) {
        QDir dp(QDir(workdir).filePath(d));
        if (!dp.exists()) continue;
        const QFileInfoList list = dp.entryInfoList(QDir::Files);
        for (const QFileInfo &fi : list) {
            if (QFile::remove(fi.absoluteFilePath()))
                ++removed;
        }
    }
    return removed;
}

// ---------------------------------------------------------------- Config.ini

QString readIniValue(const QString &iniPath, const QString &section, const QString &key)
{
    QFile f(iniPath);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text))
        return QString();
    QTextStream ts(&f);
    ts.setCodec("UTF-8");
    QString cur;
    bool inSec = false;
    while (!ts.atEnd()) {
        QString line = ts.readLine();
        QString t = line.trimmed();
        if (t.startsWith('[') && t.endsWith(']')) {
            cur = t.mid(1, t.length() - 2);
            inSec = (cur == section);
            continue;
        }
        if (!inSec) continue;
        int eq = line.indexOf('=');
        if (eq > 0) {
            QString k = line.left(eq).trimmed();
            if (k == key)
                return line.mid(eq + 1).trimmed();
        }
    }
    return QString();
}

static bool writeIniKey(const QString &iniPath, const QString &section,
                        const QMap<QString, QString> &values)
{
    QStringList lines;
    {
        QFile f(iniPath);
        if (f.open(QIODevice::ReadOnly | QIODevice::Text)) {
            QTextStream ts(&f);
            ts.setCodec("UTF-8");
            while (!ts.atEnd())
                lines.append(ts.readLine());
        }
    }
    int secStart = -1;
    int secEnd = lines.size();
    for (int i = 0; i < lines.size(); ++i) {
        QString t = lines.at(i).trimmed();
        if (t.startsWith('[') && t.endsWith(']')) {
            if (secStart >= 0) { secEnd = i; break; }
            if (t.mid(1, t.length() - 2) == section)
                secStart = i;
        }
    }
    if (secStart < 0) {
        if (!lines.isEmpty() && !lines.last().trimmed().isEmpty())
            lines.append(QString());
        lines.append(QString("[%1]").arg(section));
        secStart = lines.size() - 1;
        secEnd = lines.size();
    }
    for (auto it = values.begin(); it != values.end(); ++it) {
        bool found = false;
        for (int i = secStart + 1; i < secEnd && i < lines.size(); ++i) {
            int eq = lines.at(i).indexOf('=');
            if (eq > 0 && lines.at(i).left(eq).trimmed() == it.key()) {
                lines[i] = QString("%1 = %2").arg(it.key(), it.value());
                found = true;
                break;
            }
        }
        if (!found) {
            lines.insert(secEnd, QString("%1 = %2").arg(it.key(), it.value()));
            ++secEnd;
        }
    }
    QSaveFile out(iniPath);
    out.setDirectWriteFallback(true);
    if (!out.open(QIODevice::WriteOnly | QIODevice::Text))
        return false;
    QTextStream ts(&out);
    ts.setCodec("UTF-8");
    for (const QString &l : lines)
        ts << l << "\n";
    ts.flush();
    return out.commit();
}

bool writeIniVaultPath(const QString &iniPath, const QString &vaultPath, const QString &lastUser)
{
    QMap<QString, QString> vals;
    vals.insert("path", QDir::toNativeSeparators(QFileInfo(vaultPath).absoluteFilePath()));
    if (!lastUser.isNull())
        vals.insert("last_user", lastUser);
    return writeIniKey(iniPath, QStringLiteral("Vault"), vals);
}

void removeLegacyVaultJson(const QString &dataDir)
{
    QString legacy = QDir(dataDir).filePath(QStringLiteral("仓库位置.json"));
    if (QFileInfo::exists(legacy))
        QFile::remove(legacy);
}

} // namespace Vault

// ---------------------------------------------------------------- Account

namespace Account {

QByteArray hashSecret(const QString &text, const QByteArray &salt, int iterations)
{
    QByteArray dk = Crypto::pbkdf2Sha256(text.toUtf8(), salt, iterations, 32);
    return dk.toHex();
}

QString normalizeAnswer(const QString &s)
{
    QStringList parts = s.trimmed().toLower().split(QRegExp("\\s+"), QString::SkipEmptyParts);
    return parts.join(" ");
}

QJsonObject make(const QString &username, const QString &password,
                 const QString &question, const QString &answer)
{
    QByteArray pwSalt = Crypto::randomBytes(16);
    QByteArray qaSalt = Crypto::randomBytes(16);
    QJsonObject acc;
    acc.insert("username", username.trimmed());
    acc.insert("pw_salt", QString::fromLatin1(pwSalt.toHex()));
    acc.insert("pw_hash", QString::fromLatin1(hashSecret(password, pwSalt)));
    acc.insert("question", question.trimmed());
    acc.insert("qa_salt", QString::fromLatin1(qaSalt.toHex()));
    acc.insert("qa_hash", QString::fromLatin1(hashSecret(normalizeAnswer(answer), qaSalt)));
    acc.insert("createdAt", QDateTime::currentMSecsSinceEpoch());
    return acc;
}

bool verifyPassword(const QJsonObject &acc, const QString &password)
{
    try {
        if (acc.value("pw_hash").toString().isEmpty())
            return false;
        QByteArray salt = QByteArray::fromHex(acc.value("pw_salt").toString().toLatin1());
        if (salt.isEmpty())
            return false;
        QByteArray calc = hashSecret(password, salt);
        QByteArray stored = acc.value("pw_hash").toString().toLatin1().toLower();
        return Crypto::constantTimeEqual(calc.toLower(), stored);
    } catch (...) {
        return false;
    }
}

bool verifyAnswer(const QJsonObject &acc, const QString &answer)
{
    try {
        if (acc.value("qa_hash").toString().isEmpty())
            return false;
        QByteArray salt = QByteArray::fromHex(acc.value("qa_salt").toString().toLatin1());
        if (salt.isEmpty())
            return false;
        QByteArray calc = hashSecret(normalizeAnswer(answer), salt);
        QByteArray stored = acc.value("qa_hash").toString().toLatin1().toLower();
        return Crypto::constantTimeEqual(calc.toLower(), stored);
    } catch (...) {
        return false;
    }
}

QStringList securityQuestions()
{
    return QStringList()
        << QStringLiteral("你母亲的名字是？")
        << QStringLiteral("你父亲的名字是？")
        << QStringLiteral("你出生城市的名称是？")
        << QStringLiteral("你第一只宠物的名字是？")
        << QStringLiteral("你就读小学的名称是？")
        << QStringLiteral("你最喜欢的一本书是？")
        << QStringLiteral("自定义问题…");
}

} // namespace Account
