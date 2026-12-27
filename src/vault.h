#ifndef NOTEPAD_VAULT_H
#define NOTEPAD_VAULT_H

#include <QByteArray>
#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <functional>

struct VaultInfo {
    QString path;
    qint64 size = 0;
    qint64 mtime = 0;
    QString sizeText;
    QString mtimeText;
};

// DEDV1 单文件加密仓库：与 Python 版 vault.py 完全兼容。
// 文件头 6 字节 "DEDV1\0" + 16 字节盐 + N 段（4 字节大端长度 + Fernet token）。
namespace Vault {

const int kIterations = 200000;
const int kSegSize = 1024 * 1024;
const char kMagic[] = "DEDV1";
const int kMagicLen = 6;
const char *const kSuffix = ".data";
const char *const kBaseName = "我的记事本.data";

QString humanSize(qint64 n);
bool isVault(const QString &path);
VaultInfo info(const QString &path);
QString backupDir(const QString &vaultPath);
QStringList listBackups(const QString &vaultPath);
// 立即生成一份仓库快照备份（仅保留最近 keep 份，默认 3 份）
void autoBackup(const QString &vaultPath, int keep = 3);
// 关闭窗口时调用：仓库自上次备份后无变化则跳过，避免重复快照挤掉有效历史
bool backupIfChanged(const QString &vaultPath, int keep = 3);

bool save(const QJsonObject &payload, const QString &password, const QString &path,
          QString *err, const std::function<void(double)> &progress = nullptr);
bool load(const QString &path, const QString &password, QJsonObject *payload,
          QString *err, const std::function<void(double)> &progress = nullptr);
// 用密码试解锁；成功返回 true 并写入 payload。
bool verifyPassword(const QString &path, const QString &password, QJsonObject *payload);

// payload <-> 明文工作目录
QStringList dataFiles();
QStringList dataDirs();
QJsonObject collect(const QString &workdir);
int restore(const QJsonObject &payload, const QString &workdir,
            const std::function<void(double)> &progress = nullptr);
int purgePlaintext(const QString &workdir);
// 清空「原文件 / 图片」Base64 收集缓存（还原或清理明文后调用）
void clearCollectCache();

// Config.ini（eDiary 风格轻量配置）
QString readIniValue(const QString &iniPath, const QString &section, const QString &key);
bool writeIniVaultPath(const QString &iniPath, const QString &vaultPath, const QString &lastUser);
void removeLegacyVaultJson(const QString &dataDir);

} // namespace Vault

// 账号：PBKDF2-HMAC-SHA256 加盐哈希，不存明文。
namespace Account {

QByteArray hashSecret(const QString &text, const QByteArray &salt, int iterations = 120000);
QString normalizeAnswer(const QString &s);
QJsonObject make(const QString &username, const QString &password,
                 const QString &question, const QString &answer);
bool verifyPassword(const QJsonObject &acc, const QString &password);
bool verifyAnswer(const QJsonObject &acc, const QString &answer);
QStringList securityQuestions();

} // namespace Account

#endif // NOTEPAD_VAULT_H
