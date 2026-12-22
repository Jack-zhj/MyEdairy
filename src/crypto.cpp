#include "crypto.h"

#include <windows.h>
#include <bcrypt.h>
#include <QDateTime>

#ifndef STATUS_SUCCESS
#define STATUS_SUCCESS ((NTSTATUS)0x00000000L)
#endif

namespace {

inline bool ok(NTSTATUS st) { return st >= 0; }

struct AlgHandle {
    BCRYPT_ALG_HANDLE h = nullptr;
    ~AlgHandle() { if (h) BCryptCloseAlgorithmProvider(h, 0); }
};

bool openSha256(AlgHandle &out)
{
    return ok(BCryptOpenAlgorithmProvider(&out.h, BCRYPT_SHA256_ALGORITHM, nullptr, BCRYPT_ALG_HANDLE_HMAC_FLAG));
}

QByteArray pkcs7Pad(const QByteArray &plain)
{
    int pad = 16 - (plain.size() % 16);
    QByteArray out = plain;
    out.append(QByteArray(pad, char(pad)));
    return out;
}

// 返回去除 padding 后的数据；padding 非法时返回空并设置 bad=true
QByteArray pkcs7Unpad(const QByteArray &data, bool *bad)
{
    *bad = false;
    if (data.isEmpty() || (data.size() % 16) != 0) {
        *bad = true;
        return QByteArray();
    }
    int pad = (unsigned char)data.at(data.size() - 1);
    if (pad < 1 || pad > 16 || pad > data.size()) {
        *bad = true;
        return QByteArray();
    }
    for (int i = data.size() - pad; i < data.size(); ++i) {
        if ((unsigned char)data.at(i) != pad) {
            *bad = true;
            return QByteArray();
        }
    }
    return data.left(data.size() - pad);
}

} // namespace

namespace Crypto {

QByteArray randomBytes(int n)
{
    QByteArray out(n, '\0');
    if (n > 0) {
        NTSTATUS st = BCryptGenRandom(nullptr, reinterpret_cast<PUCHAR>(out.data()),
                                      (ULONG)n, BCRYPT_USE_SYSTEM_PREFERRED_RNG);
        if (!ok(st))
            out = QByteArray(n, '\0');
    }
    return out;
}

QByteArray pbkdf2Sha256(const QByteArray &password, const QByteArray &salt,
                        int iterations, int dkLen)
{
    AlgHandle alg;
    if (!openSha256(alg))
        return QByteArray();
    QByteArray out(dkLen, '\0');
    NTSTATUS st = BCryptDeriveKeyPBKDF2(
        alg.h,
        reinterpret_cast<PUCHAR>(const_cast<char *>(password.constData())),
        (ULONG)password.size(),
        reinterpret_cast<PUCHAR>(const_cast<char *>(salt.constData())),
        (ULONG)salt.size(),
        (ULONGLONG)iterations,
        reinterpret_cast<PUCHAR>(out.data()),
        (ULONG)dkLen, 0);
    if (!ok(st))
        return QByteArray();
    return out;
}

QByteArray hmacSha256(const QByteArray &key, const QByteArray &data)
{
    AlgHandle alg;
    if (!openSha256(alg))
        return QByteArray();
    BCRYPT_HASH_HANDLE hh = nullptr;
    if (!ok(BCryptCreateHash(alg.h, &hh, nullptr, 0,
                             reinterpret_cast<PUCHAR>(const_cast<char *>(key.constData())),
                             (ULONG)key.size(), 0)))
        return QByteArray();
    QByteArray out(32, '\0');
    bool good = ok(BCryptHashData(hh, reinterpret_cast<PUCHAR>(const_cast<char *>(data.constData())),
                                  (ULONG)data.size(), 0))
                && ok(BCryptFinishHash(hh, reinterpret_cast<PUCHAR>(out.data()), 32, 0));
    BCryptDestroyHash(hh);
    return good ? out : QByteArray();
}

QByteArray aes128CbcEncrypt(const QByteArray &key16, const QByteArray &iv16,
                            const QByteArray &plain)
{
    if (key16.size() != 16 || iv16.size() != 16)
        return QByteArray();
    QByteArray input = pkcs7Pad(plain);
    AlgHandle alg;
    if (!ok(BCryptOpenAlgorithmProvider(&alg.h, BCRYPT_AES_ALGORITHM, nullptr, 0)))
        return QByteArray();
    if (!ok(BCryptSetProperty(alg.h, BCRYPT_CHAINING_MODE,
                              (PUCHAR)BCRYPT_CHAIN_MODE_CBC,
                              sizeof(BCRYPT_CHAIN_MODE_CBC), 0)))
        return QByteArray();
    BCRYPT_KEY_HANDLE kh = nullptr;
    if (!ok(BCryptGenerateSymmetricKey(alg.h, &kh, nullptr, 0,
                                       reinterpret_cast<PUCHAR>(const_cast<char *>(key16.constData())),
                                       (ULONG)key16.size(), 0)))
        return QByteArray();
    QByteArray iv = iv16;
    QByteArray out(input.size() + 16, '\0');
    ULONG written = 0;
    NTSTATUS st = BCryptEncrypt(kh,
                                reinterpret_cast<PUCHAR>(input.data()), (ULONG)input.size(),
                                nullptr, reinterpret_cast<PUCHAR>(iv.data()), (ULONG)iv.size(),
                                reinterpret_cast<PUCHAR>(out.data()), (ULONG)out.size(),
                                &written, 0 /* 已手动 PKCS7，不填充 */);
    BCryptDestroyKey(kh);
    if (!ok(st))
        return QByteArray();
    out.truncate((int)written);
    return out;
}

QByteArray aes128CbcDecrypt(const QByteArray &key16, const QByteArray &iv16,
                            const QByteArray &cipher)
{
    if (key16.size() != 16 || iv16.size() != 16 || cipher.isEmpty() || (cipher.size() % 16) != 0)
        return QByteArray();
    AlgHandle alg;
    if (!ok(BCryptOpenAlgorithmProvider(&alg.h, BCRYPT_AES_ALGORITHM, nullptr, 0)))
        return QByteArray();
    if (!ok(BCryptSetProperty(alg.h, BCRYPT_CHAINING_MODE,
                              (PUCHAR)BCRYPT_CHAIN_MODE_CBC,
                              sizeof(BCRYPT_CHAIN_MODE_CBC), 0)))
        return QByteArray();
    BCRYPT_KEY_HANDLE kh = nullptr;
    if (!ok(BCryptGenerateSymmetricKey(alg.h, &kh, nullptr, 0,
                                       reinterpret_cast<PUCHAR>(const_cast<char *>(key16.constData())),
                                       (ULONG)key16.size(), 0)))
        return QByteArray();
    QByteArray iv = iv16;
    QByteArray out(cipher.size(), '\0');
    ULONG written = 0;
    NTSTATUS st = BCryptDecrypt(kh,
                                reinterpret_cast<PUCHAR>(const_cast<char *>(cipher.constData())),
                                (ULONG)cipher.size(), nullptr,
                                reinterpret_cast<PUCHAR>(iv.data()), (ULONG)iv.size(),
                                reinterpret_cast<PUCHAR>(out.data()), (ULONG)out.size(),
                                &written, 0);
    BCryptDestroyKey(kh);
    if (!ok(st))
        return QByteArray();
    out.truncate((int)written);
    bool bad = false;
    QByteArray plain = pkcs7Unpad(out, &bad);
    return bad ? QByteArray() : plain;
}

QByteArray deriveFernetKey(const QString &password, const QByteArray &salt, int iterations)
{
    return pbkdf2Sha256(password.toUtf8(), salt, iterations, 32);
}

QByteArray fernetEncrypt(const QByteArray &key32, const QByteArray &plain)
{
    if (key32.size() != 32)
        return QByteArray();
    QByteArray signingKey = key32.left(16);
    QByteArray encKey = key32.mid(16, 16);

    QByteArray body;
    body.append(char(0x80));
    quint64 ts = (quint64)QDateTime::currentSecsSinceEpoch();
    for (int i = 7; i >= 0; --i)
        body.append(char((ts >> (8 * i)) & 0xff));
    QByteArray iv = randomBytes(16);
    body.append(iv);
    QByteArray ct = aes128CbcEncrypt(encKey, iv, plain);
    if (ct.isEmpty())
        return QByteArray();
    body.append(ct);

    QByteArray mac = hmacSha256(signingKey, body);
    if (mac.size() != 32)
        return QByteArray();
    return toBase64Url(body + mac).toLatin1();
}

QByteArray fernetDecrypt(const QByteArray &key32, const QByteArray &token, QString *err)
{
    auto fail = [&](const QString &msg) {
        if (err) *err = msg;
        return QByteArray();
    };
    if (key32.size() != 32)
        return fail(QStringLiteral("密钥无效"));
    QByteArray raw = fromBase64Url(token);
    // version(1) + timestamp(8) + iv(16) + ct(>=16) + hmac(32)
    if (raw.size() < 1 + 8 + 16 + 16 + 32)
        return fail(QStringLiteral("令牌长度异常"));
    if ((unsigned char)raw.at(0) != 0x80)
        return fail(QStringLiteral("令牌版本不支持"));

    QByteArray signingKey = key32.left(16);
    QByteArray encKey = key32.mid(16, 16);
    QByteArray body = raw.left(raw.size() - 32);
    QByteArray mac = raw.right(32);
    QByteArray calc = hmacSha256(signingKey, body);
    if (calc.size() != 32 || !constantTimeEqual(calc, mac))
        return fail(QStringLiteral("密码错误或数据校验失败"));

    QByteArray iv = body.mid(9, 16);
    QByteArray ct = body.mid(25);
    if (ct.isEmpty() || (ct.size() % 16) != 0)
        return fail(QStringLiteral("密文长度异常"));
    QByteArray plain = aes128CbcDecrypt(encKey, iv, ct);
    if (plain.isEmpty() && ct.size() > 0 && ct.size() <= 16) {
        // 空明文会加密成 16 字节，这里 plain 为空是合法结果
    }
    return plain;
}

QString toBase64Url(const QByteArray &raw)
{
    return QString::fromLatin1(raw.toBase64(QByteArray::Base64UrlEncoding));  // 带 '=' 填充，与 Python urlsafe_b64encode 完全一致
}

QByteArray fromBase64Url(const QByteArray &text)
{
    QByteArray t = text;
    t = t.trimmed();
    // 补齐 '='，否则 Qt 解码器按严格规则可能失败
    int rem = t.size() % 4;
    if (rem == 2) t.append("==");
    else if (rem == 3) t.append("=");
    // 兼容标准 base64 字符
    for (int i = 0; i < t.size(); ++i) {
        if (t.at(i) == '+') t[i] = '-';
        else if (t.at(i) == '/') t[i] = '_';
    }
    return QByteArray::fromBase64(t, QByteArray::Base64UrlEncoding);
}

QString toHex(const QByteArray &raw)
{
    return QString::fromLatin1(raw.toHex());
}

QByteArray fromHex(const QString &hex)
{
    return QByteArray::fromHex(hex.trimmed().toLatin1());
}

bool constantTimeEqual(const QByteArray &a, const QByteArray &b)
{
    if (a.size() != b.size())
        return false;
    unsigned char diff = 0;
    for (int i = 0; i < a.size(); ++i)
        diff |= (unsigned char)a.at(i) ^ (unsigned char)b.at(i);
    return diff == 0;
}

} // namespace Crypto
