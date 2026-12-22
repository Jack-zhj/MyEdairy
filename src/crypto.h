#ifndef NOTEPAD_CRYPTO_H
#define NOTEPAD_CRYPTO_H

#include <QByteArray>
#include <QString>

// Windows BCrypt 实现的加密原语（无需 OpenSSL 开发包）。
// 完全兼容 Python cryptography.fernet 的 token 格式，用于读写 DEDV1 加密仓库。
namespace Crypto {

QByteArray randomBytes(int n);
QByteArray pbkdf2Sha256(const QByteArray &password, const QByteArray &salt,
                        int iterations, int dkLen = 32);
QByteArray hmacSha256(const QByteArray &key, const QByteArray &data);
QByteArray aes128CbcEncrypt(const QByteArray &key16, const QByteArray &iv16,
                            const QByteArray &plain);
QByteArray aes128CbcDecrypt(const QByteArray &key16, const QByteArray &iv16,
                            const QByteArray &cipher);

// Fernet: key32 = PBKDF2 输出（32 字节）；token 输出为 base64url ASCII 字节（无 '='）。
QByteArray deriveFernetKey(const QString &password, const QByteArray &salt,
                           int iterations = 200000);
QByteArray fernetEncrypt(const QByteArray &key32, const QByteArray &plain);
// 失败返回空字节数组并在 err 里写入原因（密码错误 / 格式错误 / HMAC 不匹配）。
QByteArray fernetDecrypt(const QByteArray &key32, const QByteArray &token,
                         QString *err = nullptr);

QString toBase64Url(const QByteArray &raw);
QByteArray fromBase64Url(const QByteArray &text);
QString toHex(const QByteArray &raw);
QByteArray fromHex(const QString &hex);
bool constantTimeEqual(const QByteArray &a, const QByteArray &b);

} // namespace Crypto

#endif // NOTEPAD_CRYPTO_H
