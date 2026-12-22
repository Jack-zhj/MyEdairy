#include "pdfimport.h"
#include "images.h"

#include <QBuffer>
#include <QtMath>
#include <QRectF>
#include <QTransform>
#include <algorithm>
#include <QColor>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QImage>
#include <QMap>
#include <QRegularExpression>
#include <QSet>
#include <QStringList>
#include <QTextCodec>
#include <QVector>
#include <zlib.h>

#include <cmath>
#include <cstdlib>

namespace PdfImport {

namespace {
int mojiCjkCount(const QString &s)
{
    int n = 0;
    for (QChar c : s) {
        const ushort u = c.unicode();
        if ((u >= 0x3400 && u <= 0x9fff) || (u >= 0x3000 && u <= 0x303f)
            || (u >= 0xff00 && u <= 0xffef))
            ++n;
    }
    return n;
}

int mojiWeirdCount(const QString &s)
{
    int n = 0;
    for (QChar c : s) {
        const ushort u = c.unicode();
        if (u >= 0x0080 && u <= 0x00ff)
            ++n;
    }
    return n;
}
} // namespace

QString repairMojibake(const QString &raw)
{
    if (raw.isEmpty())
        return raw;
    const int rawWeird = mojiWeirdCount(raw);
    // 只有含可疑 Latin-1 补充字符且不含中日韩字符时才可能是乱码
    if (rawWeird == 0 || mojiCjkCount(raw) > 0)
        return raw;
    QByteArray latin = raw.toLatin1();
    if (latin.size() != raw.size())
        return raw;

    int bestScore = 0;
    QString best;
    auto consider = [&](const QString &cand, int bonus) {
        if (cand.isEmpty() || cand == raw || cand.contains(QChar(0xFFFD)))
            return;
        const int cjk = mojiCjkCount(cand);
        const int weird = mojiWeirdCount(cand);
        if (weird > rawWeird)
            return;
        if (cjk == 0 && weird >= rawWeird)
            return;
        const int score = cjk * 12 + (rawWeird - weird) * 5 + bonus;
        if (score > bestScore) {
            bestScore = score;
            best = cand;
        }
    };

    // 优先：UTF-8 字节被按 Latin-1 解读（如 "Ã©" → "é"，"æˆ‘" → "我"）
    // 有效 UTF-8 解码能减少可疑字符时直接采用，避免误判为 GBK 汉字
    const QString utf8 = QString::fromUtf8(latin);
    if (!utf8.isEmpty() && !utf8.contains(QChar(0xFFFD)) && mojiWeirdCount(utf8) < rawWeird)
        return utf8;
    consider(utf8, 2);
    // 其次：GBK / GB18030 字节被按 Latin-1 解读（如 "íÂ" → "砺"）
    if (QTextCodec *gb = QTextCodec::codecForName("GB18030"))
        consider(gb->toUnicode(latin), 0);
    // 处理 CP1252 中 0x80-0x9F 的映射字符
    if (QTextCodec *cp = QTextCodec::codecForName("Windows-1252")) {
        QByteArray b = cp->fromUnicode(raw);
        if (b.size() == raw.size()) {
            const QString u8 = QString::fromUtf8(b);
            if (!u8.isEmpty() && !u8.contains(QChar(0xFFFD)) && mojiWeirdCount(u8) < rawWeird)
                return u8;
            consider(u8, 2);
            if (QTextCodec *gb = QTextCodec::codecForName("GB18030"))
                consider(gb->toUnicode(b), 0);
        }
    }
    return best.isEmpty() ? raw : best;
}

namespace {

bool isWs(char c)
{
    return c == 0 || c == 9 || c == 10 || c == 12 || c == 13 || c == 32;
}

bool isDelim(char c)
{
    return isWs(c) || c == '(' || c == ')' || c == '<' || c == '>' || c == '['
        || c == ']' || c == '{' || c == '}' || c == '/' || c == '%';
}

bool isDigit(char c)
{
    return c >= '0' && c <= '9';
}

QByteArray trimBytes(const QByteArray &b)
{
    int s = 0, e = b.size();
    while (s < e && (b.at(s) == ' ' || b.at(s) == '\t' || b.at(s) == '\r' || b.at(s) == '\n'))
        ++s;
    while (e > s && (b.at(e - 1) == ' ' || b.at(e - 1) == '\t' || b.at(e - 1) == '\r' || b.at(e - 1) == '\n'))
        --e;
    return b.mid(s, e - s);
}

struct Value {
    enum Kind { Null, Bool, Num, Str, Name, Array, Dict, Ref } kind = Null;
    bool b = false;
    double num = 0;
    bool isInt = false;
    int gen = 0;
    QByteArray bytes;
    QVector<Value> arr;
    QMap<QByteArray, Value> dict;
};

struct Obj {
    Value val;
    bool hasStream = false;
    QByteArray raw;
    int order = 0;
};

struct Cursor {
    const char *s;
    int n;
    int p;
    Cursor(const QByteArray &b, int pos = 0)
        : s(b.constData()), n(b.size()), p(pos) {}
    char peek() const { return p < n ? s[p] : 0; }
    void skipWs()
    {
        while (p < n) {
            char c = s[p];
            if (isWs(c)) {
                ++p;
            } else if (c == '%') {
                while (p < n && s[p] != '\n' && s[p] != '\r')
                    ++p;
            } else {
                break;
            }
        }
    }
    bool startsWith(const char *lit) const
    {
        int len = (int)qstrlen(lit);
        if (p + len > n)
            return false;
        return qstrncmp(s + p, lit, len) == 0;
    }
};

Value parseValue(Cursor &c, int depth = 0);

bool parseLiteralString(Cursor &c, QByteArray *out)
{
    if (c.p >= c.n || c.s[c.p] != '(')
        return false;
    ++c.p;
    int depth = 1;
    QByteArray buf;
    while (c.p < c.n) {
        char ch = c.s[c.p++];
        if (ch == '\\') {
            if (c.p >= c.n)
                break;
            char e = c.s[c.p++];
            switch (e) {
            case 'n': buf.append('\n'); break;
            case 'r': buf.append('\r'); break;
            case 't': buf.append('\t'); break;
            case 'b': buf.append('\b'); break;
            case 'f': buf.append('\f'); break;
            case '(': buf.append('('); break;
            case ')': buf.append(')'); break;
            case '\\': buf.append('\\'); break;
            case '\r':
                if (c.p < c.n && c.s[c.p] == '\n')
                    ++c.p;
                break;
            case '\n': break;
            default:
                if (e >= '0' && e <= '7') {
                    int v = e - '0';
                    for (int k = 0; k < 2 && c.p < c.n && c.s[c.p] >= '0' && c.s[c.p] <= '7'; ++k) {
                        v = v * 8 + (c.s[c.p] - '0');
                        ++c.p;
                    }
                    buf.append(char(v & 0xff));
                } else {
                    buf.append(e);
                }
                break;
            }
        } else if (ch == '(') {
            ++depth;
            buf.append(ch);
        } else if (ch == ')') {
            --depth;
            if (depth == 0)
                break;
            buf.append(ch);
        } else {
            buf.append(ch);
        }
    }
    if (out)
        *out = buf;
    return true;
}

bool parseHexString(Cursor &c, QByteArray *out)
{
    if (c.p >= c.n || c.s[c.p] != '<')
        return false;
    ++c.p;
    QByteArray hex;
    while (c.p < c.n && c.s[c.p] != '>') {
        char ch = c.s[c.p++];
        if ((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f') || (ch >= 'A' && ch <= 'F'))
            hex.append(ch);
    }
    if (c.p < c.n && c.s[c.p] == '>')
        ++c.p;
    if (hex.size() % 2)
        hex.append('0');
    if (out)
        *out = QByteArray::fromHex(hex);
    return true;
}

bool parseName(Cursor &c, QByteArray *out)
{
    if (c.p >= c.n || c.s[c.p] != '/')
        return false;
    ++c.p;
    QByteArray raw;
    while (c.p < c.n && !isDelim(c.s[c.p]))
        raw.append(c.s[c.p++]);
    QByteArray name;
    for (int i = 0; i < raw.size(); ++i) {
        if (raw.at(i) == '#' && i + 2 < raw.size()) {
            bool ok = false;
            int v = raw.mid(i + 1, 2).toInt(&ok, 16);
            if (ok) {
                name.append(char(v));
                i += 2;
                continue;
            }
        }
        name.append(raw.at(i));
    }
    if (out)
        *out = name;
    return true;
}

bool parseNumberToken(Cursor &c, QByteArray *tok, bool *isInt)
{
    int start = c.p;
    if (c.p < c.n && (c.s[c.p] == '+' || c.s[c.p] == '-'))
        ++c.p;
    bool digits = false;
    while (c.p < c.n && isDigit(c.s[c.p])) {
        ++c.p;
        digits = true;
    }
    if (c.p < c.n && c.s[c.p] == '.') {
        ++c.p;
        while (c.p < c.n && isDigit(c.s[c.p])) {
            ++c.p;
            digits = true;
        }
    }
    if (!digits) {
        c.p = start;
        return false;
    }
    QByteArray t(c.s + start, c.p - start);
    if (tok)
        *tok = t;
    if (isInt)
        *isInt = !t.contains('.');
    return true;
}

Value parseValue(Cursor &c, int depth)
{
    if (depth > 64)
        return Value();
    c.skipWs();
    if (c.p >= c.n)
        return Value();
    char ch = c.s[c.p];
    if (ch == '<' && c.p + 1 < c.n && c.s[c.p + 1] == '<') {
        Value v;
        v.kind = Value::Dict;
        c.p += 2;
        while (c.p < c.n) {
            c.skipWs();
            if (c.p + 1 < c.n && c.s[c.p] == '>' && c.s[c.p + 1] == '>') {
                c.p += 2;
                break;
            }
            if (c.p >= c.n)
                break;
            if (c.s[c.p] != '/') {
                int before = c.p;
                Value junk = parseValue(c, depth + 1);
                Q_UNUSED(junk);
                if (c.p == before)
                    ++c.p;
                continue;
            }
            QByteArray key;
            parseName(c, &key);
            Value val = parseValue(c, depth + 1);
            if (!key.isEmpty())
                v.dict.insert(key, val);
        }
        return v;
    }
    if (ch == '[') {
        Value v;
        v.kind = Value::Array;
        ++c.p;
        while (c.p < c.n) {
            c.skipWs();
            if (c.p >= c.n)
                break;
            if (c.s[c.p] == ']') {
                ++c.p;
                break;
            }
            int before = c.p;
            Value item = parseValue(c, depth + 1);
            if (c.p == before) {
                ++c.p;
                continue;
            }
            v.arr.append(item);
        }
        return v;
    }
    if (ch == '/') {
        Value v;
        v.kind = Value::Name;
        parseName(c, &v.bytes);
        return v;
    }
    if (ch == '(') {
        Value v;
        v.kind = Value::Str;
        parseLiteralString(c, &v.bytes);
        return v;
    }
    if (ch == '<') {
        Value v;
        v.kind = Value::Str;
        parseHexString(c, &v.bytes);
        return v;
    }
    if (ch == '+' || ch == '-' || ch == '.' || isDigit(ch)) {
        int start = c.p;
        QByteArray tok;
        bool isInt = false;
        if (!parseNumberToken(c, &tok, &isInt)) {
            c.p = start;
            ++c.p;
            return Value();
        }
        double num = tok.toDouble();
        if (isInt) {
            int save = c.p;
            c.skipWs();
            QByteArray genTok;
            bool genInt = false;
            if (parseNumberToken(c, &genTok, &genInt) && genInt) {
                int afterGen = c.p;
                c.skipWs();
                if (c.p < c.n && c.s[c.p] == 'R'
                    && (c.p + 1 >= c.n || isDelim(c.s[c.p + 1]))) {
                    ++c.p;
                    Value r;
                    r.kind = Value::Ref;
                    r.num = num;
                    r.gen = genTok.toInt();
                    return r;
                }
                c.p = afterGen;
            }
            c.p = save;
        }
        Value v;
        v.kind = Value::Num;
        v.num = num;
        v.isInt = isInt;
        return v;
    }
    // 关键字 true / false / null
    if (c.startsWith("true") && (c.p + 4 >= c.n || isDelim(c.s[c.p + 4]))) {
        c.p += 4;
        Value v;
        v.kind = Value::Bool;
        v.b = true;
        return v;
    }
    if (c.startsWith("false") && (c.p + 5 >= c.n || isDelim(c.s[c.p + 5]))) {
        c.p += 5;
        Value v;
        v.kind = Value::Bool;
        v.b = false;
        return v;
    }
    if (c.startsWith("null") && (c.p + 4 >= c.n || isDelim(c.s[c.p + 4]))) {
        c.p += 4;
        return Value();
    }
    // 未知记号：吃掉一个 token，避免死循环
    while (c.p < c.n && !isDelim(c.s[c.p]))
        ++c.p;
    if (c.p < c.n && c.s[c.p] != '/' && c.s[c.p] != '(' && c.s[c.p] != '<')
        ++c.p;
    return Value();
}

bool matchKeyword(Cursor &c, const char *kw)
{
    int len = (int)qstrlen(kw);
    if (c.p + len > c.n)
        return false;
    if (qstrncmp(c.s + c.p, kw, len) != 0)
        return false;
    if (c.p + len < c.n && !isDelim(c.s[c.p + len]) && !isWs(c.s[c.p + len]))
        return false;
    c.p += len;
    return true;
}

void parseObjects(const QByteArray &data, QMap<int, Obj> &objs)
{
    // 预扫描形如 "12 0 obj 3456 endobj" 的间接整数对象（/Length 常以此形式给出）
    QHash<int, int> intObjs;
    {
        const QRegularExpression intRe(QStringLiteral("(\\d+)\\s+\\d+\\s+obj\\s+(\\d+)\\s+endobj"));
        QRegularExpressionMatchIterator it = intRe.globalMatch(QString::fromLatin1(data));
        while (it.hasNext()) {
            QRegularExpressionMatch m = it.next();
            bool ok1 = false, ok2 = false;
            int onum = m.captured(1).toInt(&ok1);
            int oval = m.captured(2).toInt(&ok2);
            if (ok1 && ok2 && oval >= 0)
                intObjs.insert(onum, oval);
        }
    }
    int search = 0;
    int order = 0;
    const int n = data.size();
    while (search < n - 3) {
        int idx = data.indexOf("obj", search);
        if (idx < 0)
            break;
        // 向前找 "num gen"
        int q = idx - 1;
        while (q >= 0 && isWs(data[q]))
            --q;
        int genEnd = q;
        while (q >= 0 && isDigit(data[q]))
            --q;
        if (genEnd == q) {
            search = idx + 3;
            continue;
        }
        int gen = data.mid(q + 1, genEnd - q).toInt();
        while (q >= 0 && isWs(data[q]))
            --q;
        int numEnd = q;
        while (q >= 0 && isDigit(data[q]))
            --q;
        if (numEnd == q) {
            search = idx + 3;
            continue;
        }
        int objNum = data.mid(q + 1, numEnd - q).toInt();
        if (q >= 0 && !isDelim(data[q]) && !isWs(data[q])) {
            search = idx + 3;
            continue;
        }
        if (idx + 3 < n && !isDelim(data[idx + 3]) && !isWs(data[idx + 3])) {
            search = idx + 3;
            continue;
        }
        Cursor c(data, idx + 3);
        Obj o;
        o.val = parseValue(c);
        o.order = order++;
        c.skipWs();
        if (matchKeyword(c, "stream")) {
            // 跳过 stream 后的行尾
            if (c.p < c.n && c.s[c.p] == '\r') {
                ++c.p;
                if (c.p < c.n && c.s[c.p] == '\n')
                    ++c.p;
            } else if (c.p < c.n && c.s[c.p] == '\n') {
                ++c.p;
            }
            int streamStart = c.p;
            int len = -1;
            QMap<QByteArray, Value>::const_iterator lit = o.val.dict.constFind("Length");
            if (lit != o.val.dict.constEnd()) {
                int cand = -1;
                if (lit.value().kind == Value::Num && lit.value().isInt && lit.value().num >= 0)
                    cand = (int)lit.value().num;
                else if (lit.value().kind == Value::Ref)
                    cand = intObjs.value((int)lit.value().num, -1);
                if (cand >= 0 && streamStart + cand <= n)
                    len = cand;
            }
            int endStreamPos = -1;
            if (len >= 0) {
                int probe = streamStart + len;
                int q2 = probe;
                while (q2 < n && (data[q2] == '\r' || data[q2] == '\n' || data[q2] == ' '))
                    ++q2;
                if (q2 + 9 <= n && data.mid(q2, 9) == "endstream") {
                    endStreamPos = q2;
                } else {
                    len = -1;
                }
            }
            if (len < 0) {
                int pos = data.indexOf("endstream", streamStart);
                if (pos < 0) {
                    pos = n;
                    endStreamPos = n;
                } else {
                    endStreamPos = pos;
                }
                int e = pos;
                while (e > streamStart && (data[e - 1] == '\n' || data[e - 1] == '\r'))
                    --e;
                len = e - streamStart;
            }
            if (len < 0)
                len = 0;
            o.hasStream = true;
            o.raw = data.mid(streamStart, len);
            int after = endStreamPos >= 0 ? endStreamPos + 9 : streamStart + len;
            int eo = data.indexOf("endobj", after);
            search = eo >= 0 ? eo + 6 : qMin(n, after + 16);
        } else {
            int eo = data.indexOf("endobj", c.p);
            search = eo >= 0 ? eo + 6 : qMin(n, c.p + 1);
        }
        objs.insert(objNum, o);
        if (search <= idx)
            search = idx + 3;
    }
}

QByteArray decodeFlateImpl(const QByteArray &in, bool *ok)
{
    if (ok)
        *ok = false;
    if (in.isEmpty()) {
        if (ok)
            *ok = true;
        return QByteArray();
    }
    for (int attempt = 0; attempt < 2; ++attempt) {
        z_stream zs;
        memset(&zs, 0, sizeof(zs));
        int wbits = attempt == 0 ? MAX_WBITS : -MAX_WBITS;
        if (inflateInit2(&zs, wbits) != Z_OK)
            continue;
        zs.next_in = reinterpret_cast<Bytef *>(const_cast<char *>(in.constData()));
        zs.avail_in = (uInt)in.size();
        QByteArray out;
        char buf[65536];
        int rc = Z_OK;
        while (true) {
            zs.next_out = reinterpret_cast<Bytef *>(buf);
            zs.avail_out = sizeof(buf);
            rc = inflate(&zs, Z_NO_FLUSH);
            int produced = (int)(sizeof(buf) - zs.avail_out);
            if (produced > 0)
                out.append(buf, produced);
            if (rc == Z_STREAM_END)
                break;
            if (rc != Z_OK && rc != Z_BUF_ERROR) {
                break;
            }
            if (rc == Z_BUF_ERROR && zs.avail_in == 0)
                break;
            if (out.size() > 512 * 1024 * 1024)
                break;
        }
        inflateEnd(&zs);
        if (rc == Z_STREAM_END) {
            if (ok)
                *ok = true;
            return out;
        }
    }
    return QByteArray();
}

quint8 paeth(quint8 a, quint8 b, quint8 c)
{
    int p = (int)a + (int)b - (int)c;
    int pa = qAbs(p - (int)a);
    int pb = qAbs(p - (int)b);
    int pc = qAbs(p - (int)c);
    if (pa <= pb && pa <= pc)
        return a;
    if (pb <= pc)
        return b;
    return c;
}

QByteArray applyPredictor(const QByteArray &in, int predictor, int colors, int bpc, int columns)
{
    if (predictor <= 1 || columns <= 0)
        return in;
    if (predictor == 2) {
        if (bpc != 8)
            return in;
        int bpp = qMax(1, (colors * bpc + 7) / 8);
        int rowLen = (columns * colors * bpc + 7) / 8;
        QByteArray out = in;
        int rows = out.size() / rowLen;
        for (int r = 0; r < rows; ++r) {
            int base = r * rowLen;
            for (int i = bpp; i < rowLen; ++i) {
                out[base + i] = char((quint8)out.at(base + i) + (quint8)out.at(base + i - bpp));
            }
        }
        return out;
    }
    if (predictor >= 10) {
        int bpp = qMax(1, (colors * bpc + 7) / 8);
        int rowLen = (columns * colors * bpc + 7) / 8;
        int stride = rowLen + 1;
        if (stride <= 1)
            return in;
        QByteArray out;
        QByteArray prev(rowLen, '\0');
        QByteArray cur(rowLen, '\0');
        int pos = 0;
        while (pos + stride <= in.size()) {
            int filter = (quint8)in.at(pos);
            pos += 1;
            for (int i = 0; i < rowLen; ++i)
                cur[i] = in.at(pos + i);
            pos += rowLen;
            for (int i = 0; i < rowLen; ++i) {
                quint8 left = i >= bpp ? (quint8)cur.at(i - bpp) : 0;
                quint8 up = (quint8)prev.at(i);
                quint8 upLeft = i >= bpp ? (quint8)prev.at(i - bpp) : 0;
                quint8 v = (quint8)cur.at(i);
                switch (filter) {
                case 0: break;
                case 1: v = quint8(v + left); break;
                case 2: v = quint8(v + up); break;
                case 3: v = quint8(v + ((int(left) + int(up)) / 2)); break;
                case 4: v = quint8(v + paeth(left, up, upLeft)); break;
                default: break;
                }
                cur[i] = char(v);
            }
            out.append(cur);
            prev = cur;
        }
        return out;
    }
    return in;
}

QByteArray decodeASCIIHex(const QByteArray &in)
{
    QByteArray hex;
    for (int i = 0; i < in.size(); ++i) {
        char c = in.at(i);
        if (c == '>')
            break;
        if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'))
            hex.append(c);
    }
    if (hex.size() % 2)
        hex.append('0');
    return QByteArray::fromHex(hex);
}

QByteArray decodeASCII85(const QByteArray &in)
{
    QByteArray out;
    quint32 acc = 0;
    int count = 0;
    int i = 0;
    while (i < in.size()) {
        char c = in.at(i++);
        if (isWs(c))
            continue;
        if (c == '~') {
            if (i < in.size() && in.at(i) == '>')
                break;
            continue;
        }
        if (c == 'z' && count == 0) {
            out.append(4, '\0');
            continue;
        }
        if (c < '!' || c > 'u')
            continue;
        acc = acc * 85 + quint32(c - '!');
        ++count;
        if (count == 5) {
            out.append(char((acc >> 24) & 0xff));
            out.append(char((acc >> 16) & 0xff));
            out.append(char((acc >> 8) & 0xff));
            out.append(char(acc & 0xff));
            acc = 0;
            count = 0;
        }
    }
    if (count > 0) {
        for (int k = count; k < 5; ++k)
            acc = acc * 85 + 84;
        if (count >= 2) out.append(char((acc >> 24) & 0xff));
        if (count >= 3) out.append(char((acc >> 16) & 0xff));
        if (count >= 4) out.append(char((acc >> 8) & 0xff));
    }
    return out;
}

QByteArray decodeRunLength(const QByteArray &in)
{
    QByteArray out;
    int i = 0;
    while (i < in.size()) {
        int len = (quint8)in.at(i++);
        if (len == 128)
            break;
        if (len < 128) {
            if (i + len + 1 > in.size())
                break;
            out.append(in.mid(i, len + 1));
            i += len + 1;
        } else {
            if (i >= in.size())
                break;
            char c = in.at(i++);
            out.append(257 - len, c);
        }
    }
    return out;
}

struct PdfDoc {
    QMap<int, Obj> objs;

    const Value *resolveVal(const Value &v) const
    {
        if (v.kind == Value::Ref) {
            QMap<int, Obj>::const_iterator it = objs.constFind((int)v.num);
            if (it != objs.constEnd())
                return &it.value().val;
        }
        return &v;
    }
    const Obj *resolveObj(const Value &v) const
    {
        if (v.kind == Value::Ref) {
            QMap<int, Obj>::const_iterator it = objs.constFind((int)v.num);
            if (it != objs.constEnd())
                return &it.value();
        }
        return nullptr;
    }
    // 按键读取并解引用，返回副本，避免悬空指针
    Value get(const Value &dict, const char *key) const
    {
        if (dict.kind != Value::Dict)
            return Value();
        QMap<QByteArray, Value>::const_iterator it = dict.dict.constFind(key);
        if (it == dict.dict.constEnd())
            return Value();
        const Value *v = resolveVal(it.value());
        return v ? *v : Value();
    }
    QByteArray streamData(const Obj &o, bool *ok = nullptr) const
    {
        if (!o.hasStream) {
            if (ok)
                *ok = false;
            return QByteArray();
        }
        QByteArray data = o.raw;
        QStringList filters;
        QVector<Value> parms;
        if (o.val.kind == Value::Dict) {
            Value fv = get(o.val, "Filter");
            if (fv.kind == Value::Name) {
                filters << QString::fromLatin1(fv.bytes);
            } else if (fv.kind == Value::Array) {
                for (const Value &x : fv.arr) {
                    const Value *rx = resolveVal(x);
                    if (rx && rx->kind == Value::Name)
                        filters << QString::fromLatin1(rx->bytes);
                }
            }
            Value pv = get(o.val, "DecodeParms");
            if (pv.kind == Value::Null)
                pv = get(o.val, "DP");
            if (pv.kind == Value::Dict) {
                parms.append(pv);
            } else if (pv.kind == Value::Array) {
                for (const Value &x : pv.arr) {
                    const Value *rx = resolveVal(x);
                    parms.append((rx && rx->kind == Value::Dict) ? *rx : Value());
                }
            }
        }
        bool anyOk = false;
        for (int i = 0; i < filters.size(); ++i) {
            const QString f = filters.at(i);
            const Value &pm = i < parms.size() ? parms.at(i) : Value();
            if (f == QLatin1String("FlateDecode") || f == QLatin1String("Fl")) {
                bool iok = false;
                QByteArray out = decodeFlateImpl(data, &iok);
                if (!iok)
                    return QByteArray();
                data = out;
                anyOk = true;
            } else if (f == QLatin1String("ASCIIHexDecode") || f == QLatin1String("AHx")) {
                data = decodeASCIIHex(data);
                anyOk = true;
            } else if (f == QLatin1String("ASCII85Decode") || f == QLatin1String("A85")) {
                data = decodeASCII85(data);
                anyOk = true;
            } else if (f == QLatin1String("RunLengthDecode") || f == QLatin1String("RL")) {
                data = decodeRunLength(data);
                anyOk = true;
            } else {
                // 图片滤镜（DCT/JPX）等：数据保持原样，由调用方处理
                anyOk = true;
            }
            if (pm.kind == Value::Dict && pm.dict.contains("Predictor")) {
                int pred = 1, colors = 1, bpc = 8, columns = 1;
                Value v = get(pm, "Predictor");
                if (v.kind == Value::Num) pred = (int)v.num;
                v = get(pm, "Colors");
                if (v.kind == Value::Num) colors = qMax(1, (int)v.num);
                v = get(pm, "BitsPerComponent");
                if (v.kind == Value::Num) bpc = qMax(1, (int)v.num);
                v = get(pm, "Columns");
                if (v.kind == Value::Num) columns = qMax(1, (int)v.num);
                if (pred > 1)
                    data = applyPredictor(data, pred, colors, bpc, columns);
            }
        }
        if (ok)
            *ok = anyOk;
        return data;
    }
};

QString utf16beToString(const QByteArray &bytes)
{
    QString out;
    int start = (bytes.size() >= 2 && (quint8)bytes.at(0) == 0xFE && (quint8)bytes.at(1) == 0xFF) ? 2 : 0;
    int n = bytes.size() / 2;
    out.reserve(n);
    for (int i = start / 2; i < n; ++i) {
        ushort u = (ushort)(((quint8)bytes.at(i * 2) << 8) | (quint8)bytes.at(i * 2 + 1));
        if (u)
            out.append(QChar(u));
    }
    return out;
}

QString decodePdfString(const QByteArray &bytes, bool *repaired)
{
    QString out;
    if (bytes.size() >= 2 && (quint8)bytes.at(0) == 0xFE && (quint8)bytes.at(1) == 0xFF)
        out = utf16beToString(bytes.mid(2));
    else if (bytes.size() >= 2 && (quint8)bytes.at(0) == 0xFF && (quint8)bytes.at(1) == 0xFE) {
        QByteArray swapped = bytes.mid(2);
        for (int i = 0; i + 1 < swapped.size(); i += 2) {
            char t = swapped.at(i);
            swapped[i] = swapped.at(i + 1);
            swapped[i + 1] = t;
        }
        out = QString::fromUtf16(reinterpret_cast<const ushort *>(swapped.constData()), swapped.size() / 2);
    } else if (bytes.size() >= 4 && bytes.size() % 2 == 0) {
        // 无 BOM 的 UTF-16BE（Word / WPS 导出中文 PDF 常见）
        int zeroHigh = 0;
        const int pairs = bytes.size() / 2;
        for (int i = 0; i < bytes.size(); i += 2)
            if (bytes.at(i) == 0)
                ++zeroHigh;
        if (zeroHigh * 2 >= pairs)
            out = utf16beToString(bytes);
    }
    if (out.isEmpty()) {
        QString utf8 = QString::fromUtf8(bytes);
        if (!utf8.contains(QChar(0xFFFD)))
            out = utf8;
        else if (QTextCodec *gb = QTextCodec::codecForName("GB18030")) {
            QString cand = gb->toUnicode(bytes);
            if (!cand.contains(QChar(0xFFFD)))
                out = cand;
        }
        if (out.isEmpty()) {
            QTextCodec *cp = QTextCodec::codecForName("Windows-1252");
            out = cp ? cp->toUnicode(bytes) : QString::fromLatin1(bytes);
        }
    }
    const QString fixed = repairMojibake(out);
    if (repaired)
        *repaired = (fixed != out);
    return fixed;
}

QString sanitizePdfTitle(const QString &raw)
{
    const QString fixed = repairMojibake(raw);
    QString t;
    for (QChar c : fixed) {
        const ushort u = c.unicode();
        if (u == 0xFFFD)
            return QString();   // 解码失败，宁可用文件名也不要乱码
        if (u < 0x20 && u != ' ' && u != '\t')
            continue;
        if (u >= 0x7f && u <= 0x9f)
            continue;
        t.append(c);
    }
    t = t.trimmed();
    if (t.isEmpty() || t.size() > 180)
        return QString();
    int readable = 0, weird = 0;
    for (QChar c : t) {
        const ushort u = c.unicode();
        if ((u >= 0x20 && u <= 0x7e) || (u >= 0x4e00 && u <= 0x9fff)
            || (u >= 0x3000 && u <= 0x303f) || (u >= 0xff00 && u <= 0xffef)
            || u == 0x2014 || u == 0x2018 || u == 0x2019 || u == 0x201c || u == 0x201d || u == 0x2026)
            ++readable;
        else if (u >= 0x00c0 && u <= 0x00ff)
            ++weird;
    }
    if (readable * 4 < t.size() || weird * 3 > t.size())
        return QString();
    // 无中文却残留两个以上 Latin-1 补充字符（或典型 UTF-8 乱码前缀 Â/Ã），判为未修复的乱码
    const int cjk = mojiCjkCount(t);
    if (cjk == 0 && weird > 0
        && (weird >= 2 || t.contains(QChar(0x00c2)) || t.contains(QChar(0x00c3))
            || t.contains(QChar(0x00c4)) || t.contains(QChar(0x00c5))))
        return QString();
    return t;
}

QByteArray hexClean(const QString &s)
{
    QString h;
    for (int i = 0; i < s.size(); ++i) {
        QChar c = s.at(i);
        if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'))
            h.append(c);
    }
    if (h.size() % 2)
        h.append('0');
    return QByteArray::fromHex(h.toLatin1());
}

struct CMapData {
    QMap<quint32, QString> map;
    QMap<int, int> codeLenCount;
    QSet<int> codeSpaceLens;
};

CMapData parseCMap(const QByteArray &data)
{
    CMapData cm;
    const QString text = QString::fromLatin1(data);
    static const QRegularExpression csRe(
        QStringLiteral("begincodespacerange([\\s\\S]*?)endcodespacerange"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression csPairRe(QStringLiteral("<([0-9A-Fa-f]+)>\\s*<([0-9A-Fa-f]+)>"));
    QRegularExpressionMatchIterator csBlocks = csRe.globalMatch(text);
    while (csBlocks.hasNext()) {
        QRegularExpressionMatchIterator cit = csPairRe.globalMatch(csBlocks.next().captured(1));
        while (cit.hasNext()) {
            QRegularExpressionMatch m = cit.next();
            QByteArray lo = hexClean(m.captured(1));
            QByteArray hi = hexClean(m.captured(2));
            if (!lo.isEmpty() && lo.size() == hi.size())
                cm.codeSpaceLens.insert(lo.size());
        }
    }
    static const QRegularExpression bfcharRe(
        QStringLiteral("beginbfchar([\\s\\S]*?)endbfchar"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression pairRe(
        QStringLiteral("<([0-9A-Fa-f\\s]+)>\\s*<([0-9A-Fa-f\\s]+)>"));
    QRegularExpressionMatchIterator blocks = bfcharRe.globalMatch(text);
    while (blocks.hasNext()) {
        QString body = blocks.next().captured(1);
        QRegularExpressionMatchIterator it = pairRe.globalMatch(body);
        while (it.hasNext()) {
            QRegularExpressionMatch m = it.next();
            QByteArray src = hexClean(m.captured(1));
            QByteArray dst = hexClean(m.captured(2));
            if (src.isEmpty())
                continue;
            quint32 code = 0;
            for (int i = 0; i < src.size(); ++i)
                code = (code << 8) | (quint8)src.at(i);
            cm.map.insert(code, utf16beToString(dst));
            cm.codeLenCount[src.size()] += 1;
        }
    }
    static const QRegularExpression bfrangeRe(
        QStringLiteral("beginbfrange([\\s\\S]*?)endbfrange"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression rangeRe(
        QStringLiteral("<([0-9A-Fa-f]+)>\\s*<([0-9A-Fa-f]+)>\\s*(?:<([0-9A-Fa-f]+)>|\\[([^\\]]*)\\])"));
    static const QRegularExpression dstItemRe(QStringLiteral("<([0-9A-Fa-f\\s]+)>"));
    blocks = bfrangeRe.globalMatch(text);
    while (blocks.hasNext()) {
        QString body = blocks.next().captured(1);
        QRegularExpressionMatchIterator it = rangeRe.globalMatch(body);
        while (it.hasNext()) {
            QRegularExpressionMatch m = it.next();
            QByteArray loB = hexClean(m.captured(1));
            QByteArray hiB = hexClean(m.captured(2));
            if (loB.isEmpty() || hiB.isEmpty() || loB.size() > 4)
                continue;
            quint32 lo = 0, hi = 0;
            for (int i = 0; i < loB.size(); ++i)
                lo = (lo << 8) | (quint8)loB.at(i);
            for (int i = 0; i < hiB.size(); ++i)
                hi = (hi << 8) | (quint8)hiB.at(i);
            if (hi < lo || hi - lo > 65535)
                continue;
            cm.codeLenCount[loB.size()] += 1;
            if (!m.captured(3).isEmpty()) {
                QByteArray baseB = hexClean(m.captured(3));
                QString base = utf16beToString(baseB);
                if (base.isEmpty())
                    continue;
                for (quint32 code = lo; code <= hi; ++code) {
                    QString s = base;
                    int delta = int(code - lo);
                    if (!s.isEmpty())
                        s[s.size() - 1] = QChar(ushort(s.at(s.size() - 1).unicode() + delta));
                    cm.map.insert(code, s);
                    if (code == 0xFFFFFFFFu)
                        break;
                }
            } else {
                QString arr = m.captured(4);
                QRegularExpressionMatchIterator dit = dstItemRe.globalMatch(arr);
                quint32 code = lo;
                while (dit.hasNext() && code <= hi) {
                    QByteArray db = hexClean(dit.next().captured(1));
                    cm.map.insert(code, utf16beToString(db));
                    ++code;
                }
            }
        }
    }
    return cm;
}

QString glyphNameToUnicode(const QByteArray &rawName)
{
    QString name = QString::fromLatin1(rawName);
    static const QHash<QString, QString> map = []() {
        QHash<QString, QString> h;
        h.insert("space", " ");
        h.insert("exclam", "!");
        h.insert("quotedbl", "\"");
        h.insert("numbersign", "#");
        h.insert("dollar", "$");
        h.insert("percent", "%");
        h.insert("ampersand", "&");
        h.insert("quotesingle", "'");
        h.insert("parenleft", "(");
        h.insert("parenright", ")");
        h.insert("asterisk", "*");
        h.insert("plus", "+");
        h.insert("comma", ",");
        h.insert("hyphen", "-");
        h.insert("period", ".");
        h.insert("slash", "/");
        h.insert("zero", "0");
        h.insert("one", "1");
        h.insert("two", "2");
        h.insert("three", "3");
        h.insert("four", "4");
        h.insert("five", "5");
        h.insert("six", "6");
        h.insert("seven", "7");
        h.insert("eight", "8");
        h.insert("nine", "9");
        h.insert("colon", ":");
        h.insert("semicolon", ";");
        h.insert("less", "<");
        h.insert("equal", "=");
        h.insert("greater", ">");
        h.insert("question", "?");
        h.insert("at", "@");
        h.insert("bracketleft", "[");
        h.insert("backslash", "\\");
        h.insert("bracketright", "]");
        h.insert("asciicircum", "^");
        h.insert("underscore", "_");
        h.insert("grave", "`");
        h.insert("braceleft", "{");
        h.insert("bar", "|");
        h.insert("braceright", "}");
        h.insert("asciitilde", "~");
        h.insert("bullet", QString::fromUtf8("•"));
        h.insert("endash", QString::fromUtf8("–"));
        h.insert("emdash", QString::fromUtf8("—"));
        h.insert("quoteleft", QString::fromUtf8("‘"));
        h.insert("quoteright", QString::fromUtf8("’"));
        h.insert("quotedblleft", QString::fromUtf8("“"));
        h.insert("quotedblright", QString::fromUtf8("”"));
        h.insert("ellipsis", QString::fromUtf8("…"));
        h.insert("nbspace", " ");
        h.insert("degree", QString::fromUtf8("°"));
        h.insert("plusminus", QString::fromUtf8("±"));
        h.insert("multiply", QString::fromUtf8("×"));
        h.insert("divide", QString::fromUtf8("÷"));
        h.insert("copyright", QString::fromUtf8("©"));
        h.insert("registered", QString::fromUtf8("®"));
        h.insert("trademark", QString::fromUtf8("™"));
        for (char c = 'A'; c <= 'Z'; ++c)
            h.insert(QString(QChar(c)), QString(QChar(c)));
        for (char c = 'a'; c <= 'z'; ++c)
            h.insert(QString(QChar(c)), QString(QChar(c)));
        return h;
    }();
    return map.value(name);
}

struct FontInfo {
    bool twoByte = false;
    bool hasToUni = false;
    bool ucs2 = false;
    bool gbk = false;
    bool bold = false;
    bool italic = false;
    int codeBytes = 1;
    QByteArray baseFont;
    QMap<quint32, QString> toUni;
    QMap<int, QString> diff;
    QTextCodec *codec = nullptr;

    QString decode(const QByteArray &bytes) const
    {
        QString out;
        int i = 0;
        const int len = twoByte ? qBound(1, codeBytes, 4) : 1;
        while (i < bytes.size()) {
            int take = qMin(len, bytes.size() - i);
            quint32 code = 0;
            for (int k = 0; k < take; ++k)
                code = (code << 8) | (quint8)bytes.at(i + k);
            if (hasToUni && toUni.contains(code)) {
                out += toUni.value(code);
            } else if (twoByte) {
                if (ucs2) {
                    out += utf16beToString(bytes.mid(i, take));
                } else if (gbk && codec) {
                    out += codec->toUnicode(bytes.mid(i, take));
                } else if (take == 2) {
                    ushort u = (ushort)code;
                    if (u >= 0x20 && u != 0xFFFD)
                        out.append(QChar(u));
                }
            } else {
                int c = (int)code;
                if (diff.contains(c) && !diff.value(c).isEmpty()) {
                    out += diff.value(c);
                } else if (codec) {
                    out += codec->toUnicode(bytes.mid(i, 1));
                } else {
                    out.append(QChar(ushort(c)));
                }
            }
            i += take;
        }
        return out;
    }
};

QByteArray dictName(const PdfDoc &doc, const Value &dict, const char *key)
{
    Value v = doc.get(dict, key);
    return v.kind == Value::Name ? v.bytes : QByteArray();
}

bool encNameIsIdentity(const Value *fv)
{
    if (!fv || fv->kind != Value::Dict)
        return false;
    QMap<QByteArray, Value>::const_iterator it = fv->dict.constFind("Encoding");
    if (it == fv->dict.constEnd())
        return false;
    const Value *ev = (it.value().kind == Value::Ref) ? nullptr : &it.value();
    if (!ev)
        return false;
    return ev->kind == Value::Name && ev->bytes.contains("Identity");
}

FontInfo parseFont(const PdfDoc &doc, const Value &fontVal)
{
    FontInfo fi;
    const Value *fv = doc.resolveVal(fontVal);
    if (!fv || fv->kind != Value::Dict)
        return fi;
    QByteArray subtype = dictName(doc, *fv, "Subtype");
    fi.twoByte = (subtype == "Type0");
    fi.codeBytes = fi.twoByte ? 2 : 1;
    fi.baseFont = dictName(doc, *fv, "BaseFont");
    const QByteArray bfUpper = fi.baseFont.toUpper();
    fi.bold = bfUpper.contains("BOLD") || bfUpper.contains("BLACK")
              || bfUpper.contains("HEAVY") || bfUpper.contains("SEMIBOLD") || bfUpper.contains("DEMIBOLD");
    fi.italic = bfUpper.contains("ITALIC") || bfUpper.contains("OBLIQUE");

    // ToUnicode CMap
    QMap<QByteArray, Value>::const_iterator tuIt = fv->dict.constFind("ToUnicode");
    if (tuIt != fv->dict.constEnd()) {
        const Obj *so = doc.resolveObj(tuIt.value());
        if (so && so->hasStream) {
            QByteArray cmapBytes = doc.streamData(*so);
            if (!cmapBytes.isEmpty()) {
                CMapData cm = parseCMap(cmapBytes);
                if (!cm.map.isEmpty()) {
                    fi.hasToUni = true;
                    fi.toUni = cm.map;
                    int bestLen = 1, bestCount = -1;
                    for (QMap<int, int>::const_iterator it = cm.codeLenCount.constBegin();
                         it != cm.codeLenCount.constEnd(); ++it) {
                        if (it.value() > bestCount) {
                            bestCount = it.value();
                            bestLen = it.key();
                        }
                    }
                    if (cm.codeSpaceLens.size() == 1)
                        bestLen = *cm.codeSpaceLens.constBegin();
                    else if (fi.twoByte && encNameIsIdentity(fv)) {
                        // Identity-H 编码固定按 2 字节取码，避免 CMap 中 1 字节映射误判
                        bestLen = 2;
                    }
                    fi.codeBytes = qBound(1, bestLen, 4);
                    if (fi.codeBytes > 1)
                        fi.twoByte = true;
                }
            }
        }
    }

    // Encoding
    QMap<QByteArray, Value>::const_iterator encIt = fv->dict.constFind("Encoding");
    QByteArray encName;
    QByteArray baseName;
    if (encIt != fv->dict.constEnd()) {
        const Value *ev = doc.resolveVal(encIt.value());
        if (ev && ev->kind == Value::Name) {
            encName = ev->bytes;
            baseName = ev->bytes;
        } else if (ev && ev->kind == Value::Dict) {
            Value be = doc.get(*ev, "BaseEncoding");
            if (be.kind == Value::Name)
                baseName = be.bytes;
            Value diffV = doc.get(*ev, "Differences");
            if (diffV.kind == Value::Array) {
                int curCode = 0;
                for (const Value &x : diffV.arr) {
                    const Value *rx = doc.resolveVal(x);
                    if (!rx)
                        continue;
                    if (rx->kind == Value::Num) {
                        curCode = (int)rx->num;
                    } else if (rx->kind == Value::Name) {
                        QString u = glyphNameToUnicode(rx->bytes);
                        if (!u.isEmpty())
                            fi.diff.insert(curCode, u);
                        ++curCode;
                    }
                }
            }
        }
    }
    if (fi.twoByte) {
        if (encName.contains("UCS2") || encName.contains("UTF16") || baseName.contains("UCS2"))
            fi.ucs2 = true;
        else if (encName.contains("GBK") || encName.contains("GB-EUC") || encName.contains("GBpc"))
            fi.gbk = true;
        if (!fi.hasToUni && !fi.ucs2 && !fi.gbk) {
            // 根据 CIDSystemInfo/Ordering 推断双字节字符集（常见于无 ToUnicode 的中文 PDF）
            Value df = doc.get(*fv, "DescendantFonts");
            Value firstDf;
            if (df.kind == Value::Array && !df.arr.isEmpty()) {
                const Value *dv = doc.resolveVal(df.arr.at(0));
                if (dv) firstDf = *dv;
            }
            if (firstDf.kind == Value::Dict) {
                Value csi = doc.get(firstDf, "CIDSystemInfo");
                if (csi.kind == Value::Dict) {
                    Value ord = doc.get(csi, "Ordering");
                    if (ord.kind == Value::Str) {
                        const QString o = QString::fromLatin1(ord.bytes).toUpper();
                        if (o.contains("GB")) fi.gbk = true;
                        else if (o.contains("CNS")) fi.codec = QTextCodec::codecForName("Big5");
                        else if (o.contains("JAPAN")) fi.codec = QTextCodec::codecForName("Shift-JIS");
                        else if (o.contains("KOREA")) fi.codec = QTextCodec::codecForName("EUC-KR");
                    }
                }
            }
        }
        if (fi.gbk)
            fi.codec = QTextCodec::codecForName("GB18030");
    } else {
        if (baseName == "MacRomanEncoding") {
            fi.codec = QTextCodec::codecForName("MacRoman");
        } else {
            fi.codec = QTextCodec::codecForName("Windows-1252");
            if (!fi.codec)
                fi.codec = QTextCodec::codecForName("ISO-8859-1");
        }
    }
    return fi;
}

QByteArray utf16ToUtf8(const QString &s)
{
    return s.toUtf8();
}

QString colToHex(const QColor &c)
{
    return c.name(QColor::HexRgb);
}

QString extractImage(const PdfDoc &doc, const Obj &o, bool *isImage)
{
    if (isImage)
        *isImage = false;
    if (!o.hasStream || o.val.kind != Value::Dict)
        return QString();
    QByteArray subtype = dictName(doc, o.val, "Subtype");
    if (subtype != "Image")
        return QString();
    int w = 0, h = 0, bpc = 8;
    Value wv = doc.get(o.val, "Width");
    Value hv = doc.get(o.val, "Height");
    if (wv.kind == Value::Num) w = (int)wv.num;
    if (hv.kind == Value::Num) h = (int)hv.num;
    if (w <= 0 || h <= 0 || w > 20000 || h > 20000)
        return QString();

    // 滤镜列表
    QStringList filters;
    Value fv = doc.get(o.val, "Filter");
    if (fv.kind == Value::Name) {
        filters << QString::fromLatin1(fv.bytes);
    } else if (fv.kind == Value::Array) {
        for (const Value &x : fv.arr) {
            const Value *rx = doc.resolveVal(x);
            if (rx && rx->kind == Value::Name)
                filters << QString::fromLatin1(rx->bytes);
        }
    }
    if (filters.contains(QLatin1String("DCTDecode")) || filters.contains(QLatin1String("DCT"))) {
        // 原始 JPEG 流
        QByteArray jpg;
        if (filters.size() == 1) {
            jpg = o.raw;
        } else {
            jpg = doc.streamData(o);
        }
        if (jpg.size() > 4 && (quint8)jpg.at(0) == 0xFF && (quint8)jpg.at(1) == 0xD8) {
            QString saved = Images::saveImageBytes(jpg, QStringLiteral(".jpg"), QStringLiteral("image/jpeg"));
            if (!saved.isEmpty()) {
                if (isImage) *isImage = true;
                return Images::relPath(saved);
            }
        }
        return QString();
    }
    if (filters.contains(QLatin1String("JPXDecode")))
        return QString();

    QByteArray data = doc.streamData(o);
    if (data.isEmpty())
        return QString();

    // 色彩空间
    int colors = 0;
    bool indexed = false;
    int indexBase = 3;
    QByteArray lookup;
    Value csV = doc.get(o.val, "ColorSpace");
    if (csV.kind == Value::Null)
        csV = doc.get(o.val, "CS");
    QString csName;
    if (csV.kind == Value::Name) {
        csName = QString::fromLatin1(csV.bytes);
    } else if (csV.kind == Value::Array && !csV.arr.isEmpty()) {
        const Value *first = doc.resolveVal(csV.arr.at(0));
        if (first && first->kind == Value::Name) {
            QString a = QString::fromLatin1(first->bytes);
            if (a == "Indexed" || a == "I") {
                indexed = true;
                if (csV.arr.size() >= 4) {
                    const Value *baseV = doc.resolveVal(csV.arr.at(1));
                    if (baseV && baseV->kind == Value::Name)
                        indexBase = (baseV->bytes == "DeviceGray" || baseV->bytes == "CalGray") ? 1 : 3;
                    const Value *lookV = doc.resolveVal(csV.arr.at(3));
                    if (lookV && lookV->kind == Value::Str)
                        lookup = lookV->bytes;
                    else {
                        const Obj *lo = doc.resolveObj(csV.arr.at(3));
                        if (lo && lo->hasStream)
                            lookup = doc.streamData(*lo);
                    }
                }
            } else if (a == "ICCBased" && csV.arr.size() >= 2) {
                const Value *icc = doc.resolveVal(csV.arr.at(1));
                if (icc && icc->kind == Value::Dict) {
                    Value n = doc.get(*icc, "N");
                    if (n.kind == Value::Num)
                        colors = (int)n.num;
                }
            } else if (a == "CalRGB") {
                colors = 3;
            } else if (a == "CalGray") {
                colors = 1;
            }
        }
    }
    if (!indexed && colors == 0) {
        if (csName == "DeviceRGB" || csName == "RGB" || csName == "CalRGB")
            colors = 3;
        else if (csName == "DeviceGray" || csName == "G" || csName == "CalGray")
            colors = 1;
        else if (csName == "DeviceCMYK" || csName == "CMYK")
            colors = 4;
        else if (csName.isEmpty())
            colors = 3;
        else
            colors = 3;
    }
    Value bpcV = doc.get(o.val, "BitsPerComponent");
    if (bpcV.kind == Value::Num)
        bpc = (int)bpcV.num;

    QImage img;
    if (indexed) {
        if (bpc != 8 || lookup.isEmpty())
            return QString();
        int rowLen = w;
        if (data.size() < rowLen * h)
            return QString();
        img = QImage(w, h, QImage::Format_RGB32);
        int nIndex = lookup.size() / qMax(1, indexBase);
        for (int y = 0; y < h; ++y) {
            QRgb *line = reinterpret_cast<QRgb *>(img.scanLine(y));
            for (int x = 0; x < w; ++x) {
                int idx = (quint8)data.at(y * rowLen + x);
                if (idx >= nIndex)
                    idx = 0;
                int r = 0, g = 0, b = 0;
                if (indexBase == 1) {
                    r = g = b = (quint8)lookup.at(idx);
                } else {
                    r = (quint8)lookup.at(idx * 3);
                    g = (quint8)lookup.at(idx * 3 + 1);
                    b = (quint8)lookup.at(idx * 3 + 2);
                }
                line[x] = qRgb(r, g, b);
            }
        }
    } else if (bpc == 8 && colors == 1) {
        if (data.size() < w * h)
            return QString();
        img = QImage(w, h, QImage::Format_Grayscale8);
        for (int y = 0; y < h; ++y)
            memcpy(img.scanLine(y), data.constData() + y * w, w);
    } else if (bpc == 8 && colors == 3) {
        if (data.size() < w * h * 3)
            return QString();
        img = QImage(w, h, QImage::Format_RGB888);
        for (int y = 0; y < h; ++y)
            memcpy(img.scanLine(y), data.constData() + y * w * 3, w * 3);
    } else if (bpc == 8 && colors == 4) {
        if (data.size() < w * h * 4)
            return QString();
        img = QImage(w, h, QImage::Format_RGB32);
        for (int y = 0; y < h; ++y) {
            const uchar *src = reinterpret_cast<const uchar *>(data.constData() + y * w * 4);
            QRgb *line = reinterpret_cast<QRgb *>(img.scanLine(y));
            for (int x = 0; x < w; ++x) {
                int c = src[x * 4], m = src[x * 4 + 1], ye = src[x * 4 + 2], k = src[x * 4 + 3];
                int r = 255 - qMin(255, c + k);
                int g = 255 - qMin(255, m + k);
                int b = 255 - qMin(255, ye + k);
                line[x] = qRgb(r, g, b);
            }
        }
    } else if (bpc == 1 && colors == 1) {
        int rowBytes = (w + 7) / 8;
        if (data.size() < rowBytes * h)
            return QString();
        img = QImage(w, h, QImage::Format_Grayscale8);
        for (int y = 0; y < h; ++y) {
            uchar *dst = img.scanLine(y);
            const uchar *src = reinterpret_cast<const uchar *>(data.constData() + y * rowBytes);
            for (int x = 0; x < w; ++x) {
                int bit = (src[x / 8] >> (7 - (x % 8))) & 1;
                dst[x] = bit ? 255 : 0;
            }
        }
    } else {
        return QString();
    }
    if (img.isNull())
        return QString();
    QString saved = Images::saveQImage(img);
    if (saved.isEmpty())
        return QString();
    if (isImage)
        *isImage = true;
    return Images::relPath(saved);
}

struct PageData {
    QByteArray content;
    Value resources;
    QRectF mediaBox;
};

void appendObjContent(const PdfDoc &doc, const Value &v, QByteArray *out, int depth = 0)
{
    if (depth > 16)
        return;
    if (v.kind == Value::Ref) {
        const Obj *o = doc.resolveObj(v);
        if (!o)
            return;
        if (o->hasStream) {
            *out += doc.streamData(*o);
            *out += "\n";
        } else if (o->val.kind == Value::Array) {
            for (const Value &x : o->val.arr)
                appendObjContent(doc, x, out, depth + 1);
        }
    } else if (v.kind == Value::Array) {
        for (const Value &x : v.arr)
            appendObjContent(doc, x, out, depth + 1);
    } else if (v.kind == Value::Dict) {
        // 少见的直接内容流字典，无法取原始流，忽略
    }
}

void collectPages(const PdfDoc &doc, const Value &nodeVal, const Value &inheritedRes,
                  const QRectF &inheritedBox, QVector<PageData> &pages, int depth)
{
    if (depth > 32)
        return;
    const Value *node = doc.resolveVal(nodeVal);
    if (!node || node->kind != Value::Dict)
        return;
    Value res = inheritedRes;
    if (node->dict.contains("Resources")) {
        Value rv = doc.get(*node, "Resources");
        if (rv.kind == Value::Dict)
            res = rv;
    }
    QRectF box = inheritedBox;
    Value mb = doc.get(*node, "MediaBox");
    if (mb.kind != Value::Array) mb = doc.get(*node, "CropBox");
    if (mb.kind == Value::Array && mb.arr.size() >= 4) {
        double x0 = mb.arr.at(0).num, y0 = mb.arr.at(1).num;
        double x1 = mb.arr.at(2).num, y1 = mb.arr.at(3).num;
        if (x1 > x0 && y1 > y0)
            box = QRectF(x0, y0, x1 - x0, y1 - y0);
    }
    QByteArray type = dictName(doc, *node, "Type");
    if (type == "Pages") {
        Value kids = doc.get(*node, "Kids");
        if (kids.kind == Value::Array) {
            for (const Value &kid : kids.arr)
                collectPages(doc, kid, res, box, pages, depth + 1);
        }
        return;
    }
    if (type == "Page" || node->dict.contains("Contents")) {
        PageData p;
        p.resources = res;
        p.mediaBox = box;
        QMap<QByteArray, Value>::const_iterator cit = node->dict.constFind("Contents");
        if (cit != node->dict.constEnd())
            appendObjContent(doc, cit.value(), &p.content);
        pages.append(p);
    }
}

struct ContentParser {
    struct LineItem {
        double x = 0, y = 0, right = 0;
        double fontSize = 10;
        QString html;
        QString plain;
        QVector<double> charX;
    };
    struct FillRect { double x, y, w, h; QColor color; };
    struct Seg { double x1, y1, x2, y2; QColor color; };
    struct GraphState {
        QTransform ctm;
        QColor fill = Qt::black;
        QColor stroke = Qt::black;
        double fontSize = 10.0;
        QByteArray fontKey;
        FontInfo font;
        bool hasFont = false;
        int renderMode = 0;
        double lineWidth = 0;
    };

    const PdfDoc &doc;
    int imageCount = 0;
    QString html;
    QString plain;
    double pageW = 595.0, pageH = 842.0;

    // 当前页收集
    QVector<LineItem> lines;
    QVector<QPair<double, QString>> pendingImages;
    QVector<FillRect> fills;
    QVector<Seg> strokes;
    QVector<QPointF> path;
    bool pathClosed = false;
    GraphState gs;
    QVector<GraphState> gstack;

    // 当前行状态
    QString currentLine, currentLinePlain;
    QVector<double> currentLineCharX;
    double lineX = 0, lineY = 0, lineRight = 0;
    double lineFontSize = 10.0;
    bool lineHasText = false;
    double lastGlyphX = -1e9;
    QTransform tlm;
    double curLineY = 0;
    bool hasCurLine = false;
    double leading = 0;
    bool pendingNewline = false;
    bool pendingSpace = false;
    int skipMarked = 0;

    explicit ContentParser(const PdfDoc &d) : doc(d) {}

    QPointF mapPt(double x, double y) const { return gs.ctm.map(QPointF(x, y)); }
    QPointF textPos() const { return gs.ctm.map(QPointF(tlm.dx(), tlm.dy())); }
    double absFontScale() const
    {
        double a = qSqrt(qAbs(gs.ctm.determinant()));
        double b = qSqrt(qAbs(tlm.determinant()));
        double s = (a > 0.05 ? a : 1.0) * (b > 0.05 ? b : 1.0);
        return qBound(0.05, s, 20.0);
    }

    double effectiveFontSize() const
    {
        double fs = gs.fontSize * absFontScale();
        if (!qIsFinite(fs) || fs < 3.0)
            fs = 10.0;
        // 异常 CTM / Tm 组合可能算出数百 pt，限幅避免排版无限放大
        return qBound(4.0, fs, 42.0);
    }

    // 把 PDF 页面坐标按固定显示宽度归一化，保证不同幅面 PDF 的标题/正文/图片保持原比例
    double contentScale() const
    {
        return qBound(0.35, 680.0 / qMax(100.0, pageW), 2.2);
    }

    static QColor colorFromNumbers(const QVector<Value> &st, int offset, int count, bool cmyk)
    {
        if (st.size() < offset + count)
            return QColor();
        if (cmyk) {
            return QColor::fromCmykF(
                (float)qBound(0.0, st.at(offset).num, 1.0),
                (float)qBound(0.0, st.at(offset + 1).num, 1.0),
                (float)qBound(0.0, st.at(offset + 2).num, 1.0),
                (float)qBound(0.0, st.at(offset + 3).num, 1.0));
        }
        if (count == 1)
            return QColor::fromRgbF((float)qBound(0.0, st.at(offset).num, 1.0),
                                    (float)qBound(0.0, st.at(offset).num, 1.0),
                                    (float)qBound(0.0, st.at(offset).num, 1.0));
        return QColor::fromRgbF((float)qBound(0.0, st.at(offset).num, 1.0),
                                (float)qBound(0.0, st.at(offset + 1).num, 1.0),
                                (float)qBound(0.0, st.at(offset + 2).num, 1.0));
    }

    QString runStyle(double x, double y, double width, double absFs) const
    {
        const double px = qBound(6.0, absFs * contentScale(), 40.0);
        QString c;
        if (qAbs(px - 13.0) > 0.5)
            c += QStringLiteral("font-size:%1px;").arg(px, 0, 'f', 1);
        if (gs.fill.isValid() && gs.fill.name(QColor::HexRgb) != "#000000")
            c += QStringLiteral("color:") + gs.fill.name(QColor::HexRgb) + ';';
        if (gs.font.bold || gs.renderMode == 2 || gs.renderMode == 3)
            c += QStringLiteral("font-weight:700;");
        if (gs.font.italic || qAbs(tlm.m21()) > 0.05)
            c += QStringLiteral("font-style:italic;");
        for (const FillRect &fr : fills) {
            if (fr.color.isValid() && fr.w > 8 && fr.h > 5
                && fr.color.name(QColor::HexRgb) != "#ffffff"
                && x >= fr.x - 1 && x <= fr.x + fr.w + 1
                && y >= fr.y - 1 && y <= fr.y + fr.h + 1) {
                c += QStringLiteral("background-color:") + fr.color.name(QColor::HexRgb) + ';';
                break;
            }
        }
        for (const Seg &sg : strokes) {
            if (qAbs(sg.y1 - sg.y2) < 0.6 && qAbs(sg.y1 - y) < 2.2
                && qMin(sg.x1, sg.x2) <= x + width * 0.6
                && qMax(sg.x1, sg.x2) >= x + qMin(4.0, width * 0.3)) {
                c += QStringLiteral("text-decoration:underline;");
                break;
            }
        }
        return c;
    }

    void flushLine()
    {
        QString p = currentLinePlain;
        QString h = currentLine;
        QVector<double> cx = currentLineCharX;
        currentLine.clear();
        currentLinePlain.clear();
        currentLineCharX.clear();
        lineHasText = false;
        lastGlyphX = -1e9;
        while (p.endsWith(' ') || p.endsWith('\t')) {
            p.chop(1);
            if (!h.isEmpty()) h.chop(1);
        }
        while (p.startsWith(' ')) {
            p.remove(0, 1);
            int tagEnd = h.indexOf('>');
            if (tagEnd >= 0) h.remove(0, tagEnd + 1);
        }
        if (p.trimmed().isEmpty())
            return;
        if (!lines.isEmpty() && qAbs(lines.last().y - lineY) < 1.5 && lines.last().plain == p.trimmed())
            return; // 忽略 /ActualText 与绘制文本重复
        LineItem li;
        li.x = lineX;
        li.y = lineY;
        li.right = lineRight;
        li.fontSize = lineFontSize;
        li.html = h;
        li.plain = p.trimmed();
        li.charX = cx;
        lines.append(li);
    }

    void notePosition()
    {
        const QPointF pos = textPos();
        const double fs = effectiveFontSize();
        if (!hasCurLine) {
            curLineY = pos.y();
            hasCurLine = true;
            lineX = pos.x();
            lineY = pos.y();
            lineFontSize = fs;
            return;
        }
        if (qAbs(pos.y() - curLineY) > qMax(2.0, fs * 0.45)) {
            pendingNewline = true;
            curLineY = pos.y();
        }
    }

    void addImage(const QString &rel, double yPos, double dispW = 0, double dispH = 0)
    {
        if (rel.isEmpty())
            return;
        flushLine();
        pendingNewline = false;
        pendingSpace = false;
        const double iy = yPos;
        // 按 PDF 绘制矩阵给出受控的像素尺寸，避免原始大图在编辑器里撑到几千像素
        int wPx = 480, hPx = 0;
        if (dispW > 1.0 && dispH > 1.0) {
            const double rawW = dispW * contentScale();
            const double rawH = dispH * contentScale();
            const double fit = qMin(1.0, 620.0 / qMax(rawW, rawH));
            wPx = qBound(16, int(rawW * fit), 620);
            hPx = qBound(16, int(rawH * fit), 900);
        }
        QString tag = QStringLiteral("<img src=\"%1\" width=\"%2\"").arg(rel.toHtmlEscaped()).arg(wPx);
        if (hPx > 0)
            tag += QStringLiteral(" height=\"%1\"").arg(hPx);
        tag += QStringLiteral(" />");
        pendingImages.append(qMakePair(iy, QStringLiteral("<p align=\"center\" style=\"margin:6px 0;\">%1</p>").arg(tag)));
        ++imageCount;
    }

    void appendText(const QString &t)
    {
        if (t.isEmpty())
            return;
        if (pendingNewline) {
            flushLine();
            pendingNewline = false;
            pendingSpace = false;
            hasCurLine = true;
            curLineY = textPos().y();
        }
        const QPointF pos = textPos();
        const double fs = effectiveFontSize();
        if (!lineHasText) {
            lineX = pos.x();
            lineY = pos.y();
            lineRight = pos.x();
            lineFontSize = fs;
        }
        double width = 0;
        for (const QChar &ch : t)
            width += (ch.unicode() > 0x2E80 ? 1.0 : 0.55) * fs;
        if (lineHasText && pos.x() - lineRight > fs * 0.42)
            pendingSpace = true;
        const QString css = runStyle(lineX, lineY, width, fs);
        QString s = t;
        s.replace('\r', ' ');
        int idx;
        while ((idx = s.indexOf('\n')) >= 0) {
            QString part = s.left(idx);
            if (!part.isEmpty()) {
                if (pendingSpace && !currentLinePlain.isEmpty() && !currentLinePlain.endsWith(' ')) {
                    currentLine += ' ';
                    currentLinePlain += ' ';
                    currentLineCharX.append(lineRight + fs * 0.15);
                }
                pendingSpace = false;
                const QString esc = part.toHtmlEscaped();
                currentLine += css.isEmpty() ? esc : QStringLiteral("<span style=\"%1\">%2</span>").arg(css, esc);
                currentLinePlain += part;
                for (int ci = 0; ci < part.size(); ++ci)
                    currentLineCharX.append(lineX + width * (double(ci) / qMax(1, part.size())));
                lineRight = lineX + width;
            }
            flushLine();
            lineHasText = false;
            s = s.mid(idx + 1);
        }
        if (!s.isEmpty()) {
            if (pendingSpace && !currentLinePlain.isEmpty() && !currentLinePlain.endsWith(' ')) {
                currentLine += ' ';
                currentLinePlain += ' ';
                currentLineCharX.append(lineRight + fs * 0.15);
                lineRight += 4;
            }
            pendingSpace = false;
            const QString esc = s.toHtmlEscaped();
            currentLine += css.isEmpty() ? esc : QStringLiteral("<span style=\"%1\">%2</span>").arg(css, esc);
            currentLinePlain += s;
            for (int ci = 0; ci < s.size(); ++ci)
                currentLineCharX.append(pos.x() + width * (double(ci) / qMax(1, s.size())));
            if (pos.x() > lastGlyphX + 0.5)
                lineRight = qMax(lineRight, pos.x() + width);
            else
                lineRight = qMax(lineRight + width, lineX + width);
            lastGlyphX = pos.x();
            lineHasText = true;
        }
    }

    void skipInlineImage(Cursor &c)
    {
        while (c.p < c.n) {
            c.skipWs();
            int st = c.p;
            while (c.p < c.n && !isWs(c.s[c.p]))
                ++c.p;
            QByteArray tok(c.s + st, c.p - st);
            if (tok == "ID") {
                if (c.p < c.n)
                    ++c.p;
                break;
            }
        }
        for (int i = c.p; i + 2 < c.n; ++i) {
            if ((i == 0 || isWs(c.s[i - 1])) && c.s[i] == 'E' && c.s[i + 1] == 'I'
                && (i + 2 >= c.n || isWs(c.s[i + 2]) || isDelim(c.s[i + 2]))) {
                c.p = i + 2;
                return;
            }
        }
        c.p = c.n;
    }

    static QList<double> cluster(const QList<double> &vals, double tol)
    {
        QList<double> out;
        for (double v : vals) {
            bool found = false;
            for (double &u : out) {
                if (qAbs(u - v) <= tol) {
                    u = (u + v) * 0.5;
                    found = true;
                    break;
                }
            }
            if (!found)
                out.append(v);
        }
        std::sort(out.begin(), out.end());
        return out;
    }

    void layoutPage()
    {
        flushLine();
        if (lines.isEmpty())
            return;

        // 1. 由描边直线与细长填充矩形（Qt PDF 常用 re f 画表格线）推断表格网格
        struct HLine { double y, x1, x2; };
        struct VLine { double x, y1, y2; };
        QVector<HLine> hLines;
        QVector<VLine> vLines;
        for (const Seg &sg : strokes) {
            if (qAbs(sg.y1 - sg.y2) < 0.7 && qAbs(sg.x1 - sg.x2) > 6)
                hLines.append(HLine{ sg.y1, qMin(sg.x1, sg.x2), qMax(sg.x1, sg.x2) });
            else if (qAbs(sg.x1 - sg.x2) < 0.7 && qAbs(sg.y1 - sg.y2) > 6)
                vLines.append(VLine{ sg.x1, qMin(sg.y1, sg.y2), qMax(sg.y1, sg.y2) });
        }
        for (const FillRect &fr : fills) {
            if (fr.color.isValid() && fr.color.name(QColor::HexRgb) != "#ffffff") {
                if (fr.h <= 4.0 && fr.w >= 12.0)
                    hLines.append(HLine{ fr.y + fr.h * 0.5, fr.x, fr.x + fr.w });
                else if (fr.w <= 4.0 && fr.h >= 12.0)
                    vLines.append(VLine{ fr.x + fr.w * 0.5, fr.y, fr.y + fr.h });
            }
        }
        // 过滤分隔线等超长线段（明显高于/宽于表格单元格边线）
        QVector<double> hLens, vLens;
        for (const HLine &h : hLines) hLens.append(h.x2 - h.x1);
        for (const VLine &v : vLines) vLens.append(v.y2 - v.y1);
        auto medianOf = [](QVector<double> v) {
            if (v.isEmpty()) return 0.0;
            std::sort(v.begin(), v.end());
            return v.at(v.size() / 2);
        };
        const double hMed = medianOf(hLens), vMed = medianOf(vLens);
        QVector<HLine> goodH;
        QVector<VLine> goodV;
        for (const HLine &h : hLines)
            if (hMed <= 0 || h.x2 - h.x1 <= hMed * 3.0) goodH.append(h);
        for (const VLine &v : vLines)
            if (vMed <= 0 || v.y2 - v.y1 <= vMed * 3.0) goodV.append(v);
        QList<double> hYs, vXs;
        for (const HLine &h : goodH) hYs.append(h.y);
        for (const VLine &v : goodV) vXs.append(v.x);
        QList<double> ys = cluster(hYs, 2.0);
        QList<double> xs = cluster(vXs, 2.0);
        std::sort(ys.begin(), ys.end(), std::greater<double>()); // y 从上到下

        // 只保留与纵线相交的横线、与横线相交的纵线，过滤下划线/分隔线
        auto crossesV = [&](double y) {
            int cnt = 0;
            for (double x : xs) {
                for (const VLine &v : goodV) {
                    if (qAbs(v.x - x) <= 2.2 && y >= v.y1 - 2.2 && y <= v.y2 + 2.2) {
                        ++cnt;
                        break;
                    }
                }
            }
            return cnt >= 2;
        };
        auto crossesH = [&](double x) {
            int cnt = 0;
            for (double y : ys) {
                for (const HLine &h : goodH) {
                    if (qAbs(h.y - y) <= 2.2 && x >= h.x1 - 2.2 && x <= h.x2 + 2.2) {
                        ++cnt;
                        break;
                    }
                }
            }
            return cnt >= 2;
        };
        QList<double> ys2;
        for (double y : ys) if (crossesV(y)) ys2.append(y);
        QList<double> xs2;
        for (double x : xs) if (crossesH(x)) xs2.append(x);
        ys = ys2;
        xs = xs2;
        std::sort(ys.begin(), ys.end(), std::greater<double>());

        bool hasTable = false;
        QVector<QString> tableCells;
        int cols = xs.size() - 1, rows = ys.size() - 1;
        if (xs.size() >= 2 && ys.size() >= 2 && cols >= 2 && rows >= 1
            && cols <= 30 && rows <= 200
            && xs.last() - xs.first() > 40 && ys.first() - ys.last() > 14) {
            bool colOk = true, rowOk = true;
            for (int c = 0; c < cols; ++c)
                if (xs.at(c + 1) - xs.at(c) < 10) colOk = false;
            for (int r = 0; r < rows; ++r)
                if (ys.at(r) - ys.at(r + 1) < 8) rowOk = false;
            hasTable = colOk && rowOk && (rows >= 2 || cols >= 3);
        }

        QVector<bool> inTable(lines.size(), false);
        int firstTableLine = -1;
        if (hasTable) {
            tableCells.fill(QString(), rows * cols);
            QVector<QString> cellTags(rows * cols);
            for (int li = 0; li < lines.size(); ++li) {
                const LineItem &ln = lines.at(li);
                const double cx = (ln.x + ln.right) * 0.5;
                const double cy = ln.y;
                if (cx < xs.first() - 2 || cx > xs.last() + 2 || cy > ys.first() + 3 || cy < ys.last() - 3)
                    continue;
                int col = -1, row = -1;
                for (int c = 0; c < cols; ++c)
                    if (cx >= xs.at(c) - 2 && cx <= xs.at(c + 1) + 2) { col = c; break; }
                for (int r = 0; r < rows; ++r)
                    if (cy <= ys.at(r) + 2 && cy >= ys.at(r + 1) - 2) { row = r; break; }
                if (col >= 0 && row >= 0) {
                    // 按字符绝对横坐标把同一行拆到对应单元格
                    static const QRegularExpression tokRe(QStringLiteral("(<[^>]+>|[^<]+)"));
                    QRegularExpressionMatchIterator sit = tokRe.globalMatch(ln.html);
                    const int totalChars = qMax(1, ln.plain.size());
                    const double lineW = qMax(1.0, ln.right - ln.x);
                    QString openTag;
                    int consumed = 0;
                    bool any = false;
                    while (sit.hasNext()) {
                        const QString tok = sit.next().captured(1);
                        if (tok.startsWith('<')) {
                            if (tok.startsWith(QStringLiteral("</"))) openTag.clear();
                            else openTag = tok;
                            continue;
                        }
                        for (int ci = 0; ci < tok.size();) {
                            int len = 1;
                            if (tok.at(ci) == '&') {
                                int semi = tok.indexOf(';', ci);
                                if (semi > ci && semi - ci <= 8) len = semi - ci + 1;
                            }
                            const QString ch = tok.mid(ci, len);
                            ci += len;
                            double segX;
                            if (!ln.charX.isEmpty()) {
                                int idx = qBound(0, consumed, ln.charX.size() - 1);
                                segX = ln.charX.at(idx);
                            } else {
                                segX = ln.x + lineW * (double(consumed) + 0.5) / totalChars;
                            }
                            ++consumed;
                            int segCol = -1;
                            for (int c = 0; c < cols; ++c)
                                if (segX >= xs.at(c) - 2 && segX <= xs.at(c + 1) + 2) { segCol = c; break; }
                            if (segCol < 0)
                                segCol = qBound(0, col, cols - 1);
                            const int cellIdx = row * cols + segCol;
                            QString &cell = tableCells[cellIdx];
                            QString &lastTag = cellTags[cellIdx];
                            // 合并相邻同样式字符，避免逐字 <span> 导致文本被拆碎
                            if (lastTag != openTag) {
                                if (!lastTag.isEmpty())
                                    cell += QStringLiteral("</span>");
                                if (!openTag.isEmpty())
                                    cell += openTag;
                                lastTag = openTag;
                            }
                            cell += ch;
                            any = true;
                        }
                    }
                    if (!any) {
                        const int cellIdx = row * cols + col;
                        QString &cell = tableCells[cellIdx];
                        QString &lastTag = cellTags[cellIdx];
                        if (!lastTag.isEmpty()) {
                            cell += QStringLiteral("</span>");
                            lastTag.clear();
                        }
                        if (!cell.isEmpty()) cell += QStringLiteral("<br/>");
                        cell += ln.html;
                    }
                    inTable[li] = true;
                    if (firstTableLine < 0) firstTableLine = li;
                }
            }
            for (int i = 0; i < tableCells.size(); ++i) {
                if (!cellTags.at(i).isEmpty())
                    tableCells[i] += QStringLiteral("</span>");
            }
            // 若无任何文本落在网格中，则不认定是表格
            if (firstTableLine < 0)
                hasTable = false;
        }

        QVector<QPair<double, QString>> blocks;
        QVector<QPair<double, QString>> plainBlocks;
        if (hasTable) {
            QString tHtml = QStringLiteral("<table border=\"1\" cellspacing=\"0\" cellpadding=\"4\" "
                                           "style=\"border-collapse:collapse;margin:6px 0 10px 0;\">");
            for (int r = 0; r < rows; ++r) {
                tHtml += QStringLiteral("<tr>");
                for (int c = 0; c < cols; ++c) {
                    const QString &txt = tableCells.at(r * cols + c);
                    const double cx = (xs.at(c) + xs.at(c + 1)) * 0.5;
                    const double cy = (ys.at(r) + ys.at(r + 1)) * 0.5;
                    QString css = QStringLiteral("padding:4px 6px;border:1px solid #b8b8b8;");
                    if (r == 0) css += QStringLiteral("font-weight:700;background-color:#eef2f8;");
                    for (const FillRect &fr : fills) {
                        if (fr.w > 8 && fr.h > 5 && fr.color.isValid()
                            && fr.color.name(QColor::HexRgb) != "#ffffff"
                            && cx >= fr.x && cx <= fr.x + fr.w && cy >= fr.y && cy <= fr.y + fr.h) {
                            css = QStringLiteral("padding:4px 6px;border:1px solid #b8b8b8;background-color:")
                                  + fr.color.name(QColor::HexRgb) + ';';
                            break;
                        }
                    }
                    tHtml += QStringLiteral("<td style=\"%1\">%2</td>").arg(css, txt);
                }
                tHtml += QStringLiteral("</tr>");
            }
            tHtml += QStringLiteral("</table>");
            QStringList rowPlain;
            for (int r = 0; r < rows; ++r) {
                QStringList cellPlain;
                for (int c = 0; c < cols; ++c) {
                    const QString &txt = tableCells.at(r * cols + c);
                    QString pl = txt;
                    pl.replace(QRegularExpression(QStringLiteral("<[^>]+>")), QString());
                    pl = pl.toHtmlEscaped();
                    // 简单还原 HTML 实体
                    pl.replace(QStringLiteral("&amp;"), QStringLiteral("&"));
                    pl.replace(QStringLiteral("&lt;"), QStringLiteral("<"));
                    pl.replace(QStringLiteral("&gt;"), QStringLiteral(">"));
                    cellPlain.append(pl.trimmed());
                }
                rowPlain.append(cellPlain.join(QStringLiteral("\t")));
            }
            blocks.append(qMakePair(ys.first(), tHtml));
            plainBlocks.append(qMakePair(ys.first(), rowPlain.join(QStringLiteral("\n")) + QStringLiteral("\n")));
        }

        // 2. 按 y 从上到下、x 从左到右输出非表格文本
        QVector<int> order;
        for (int i = 0; i < lines.size(); ++i)
            if (!inTable.at(i)) order.append(i);
        std::sort(order.begin(), order.end(), [&](int a, int b) {
            if (qAbs(lines.at(a).y - lines.at(b).y) > 3.0)
                return lines.at(a).y > lines.at(b).y;
            return lines.at(a).x < lines.at(b).x;
        });

        QVector<LineItem> paragraph;
        auto emitParagraph = [&]() {
            if (paragraph.isEmpty())
                return;
            QString htmlTxt, plainTxt;
            double minX = 1e9, maxX = -1e9;
            for (const LineItem &ln : paragraph) {
                if (!htmlTxt.isEmpty()) htmlTxt += QStringLiteral("<br/>");
                bool underlined = false;
                for (const Seg &sg : strokes) {
                    if (qAbs(sg.y1 - sg.y2) < 0.7 && qAbs(sg.y1 - ln.y) < 2.5
                        && qMin(sg.x1, sg.x2) <= ln.right - 2
                        && qMax(sg.x1, sg.x2) >= ln.x + 2) {
                        underlined = true;
                        break;
                    }
                }
                htmlTxt += underlined
                    ? QStringLiteral("<u>%1</u>").arg(ln.html)
                    : ln.html;
                if (!plainTxt.isEmpty()) plainTxt += QStringLiteral("\n");
                plainTxt += ln.plain;
                minX = qMin(minX, ln.x);
                maxX = qMax(maxX, ln.right);
            }
            QString css = QStringLiteral("margin:0 0 6px 0;");
            const double basePx = qBound(6.0, paragraph.first().fontSize * contentScale(), 40.0);
            if (qAbs(basePx - 13.0) > 0.5)
                css += QStringLiteral("font-size:%1px;").arg(basePx, 0, 'f', 1);
            if (minX > pageW * 0.25 && maxX < pageW * 0.78 && minX > 40)
                css += QStringLiteral("text-align:center;");
            else if (minX > pageW * 0.55)
                css += QStringLiteral("text-align:right;");
            for (const FillRect &fr : fills) {
                const double cy = paragraph.first().y;
                if (fr.w > 20 && fr.h > 5 && fr.color.isValid()
                    && fr.color.name(QColor::HexRgb) != "#ffffff"
                    && minX >= fr.x - 2 && cy >= fr.y - 2 && cy <= fr.y + fr.h + 2) {
                    css += QStringLiteral("background-color:") + fr.color.name(QColor::HexRgb) + ';';
                    break;
                }
            }
            blocks.append(qMakePair(paragraph.first().y,
                                    QStringLiteral("<p style=\"%1\">%2</p>").arg(css, htmlTxt)));
            plainBlocks.append(qMakePair(paragraph.first().y, plainTxt + QStringLiteral("\n")));
            paragraph.clear();
        };

        for (int oi = 0; oi < order.size(); ++oi) {
            const LineItem &ln = lines.at(order.at(oi));
            if (!paragraph.isEmpty()) {
                const LineItem &prev = paragraph.last();
                const bool sameLine = qAbs(prev.y - ln.y) <= qMax(3.0, prev.fontSize * 0.4);
                const bool continuous = sameLine && ln.x - prev.right < qMax(12.0, prev.fontSize * 1.4);
                if (!sameLine)
                    emitParagraph();
            }
            paragraph.append(ln);
        }
        emitParagraph();

        for (const auto &img : pendingImages) {
            blocks.append(img);
            plainBlocks.append(qMakePair(img.first, QStringLiteral("［图片］\n")));
        }
        pendingImages.clear();
        std::sort(blocks.begin(), blocks.end(), [](const QPair<double, QString> &a, const QPair<double, QString> &b) {
            return a.first > b.first;
        });
        std::sort(plainBlocks.begin(), plainBlocks.end(), [](const QPair<double, QString> &a, const QPair<double, QString> &b) {
            return a.first > b.first;
        });
        for (const auto &b : blocks) html += b.second;
        for (const auto &b : plainBlocks) plain += b.second;
        lines.clear();
        fills.clear();
        strokes.clear();
        path.clear();
    }

    QMap<QByteArray, FontInfo> buildFonts(const Value &resources) const
    {
        QMap<QByteArray, FontInfo> out;
        if (resources.kind != Value::Dict)
            return out;
        Value fontV = doc.get(resources, "Font");
        if (fontV.kind != Value::Dict)
            return out;
        for (QMap<QByteArray, Value>::const_iterator it = fontV.dict.constBegin();
             it != fontV.dict.constEnd(); ++it) {
            out.insert(it.key(), parseFont(doc, it.value()));
        }
        return out;
    }

    void parseStream(const QByteArray &data, const Value &resources, bool topLevel, int depth = 0)
    {
        if (data.isEmpty() || depth > 6)
            return;
        QMap<QByteArray, FontInfo> fonts = buildFonts(resources);
        const FontInfo *curFont = nullptr;
        if (topLevel) {
            currentLine.clear();
            currentLinePlain.clear();
            currentLineCharX.clear();
            pendingNewline = false;
            pendingSpace = false;
            lineHasText = false;
            tlm = QTransform();
            curLineY = 0;
            hasCurLine = false;
            gs = GraphState();
            gstack.clear();
            leading = 0;
            skipMarked = 0;
            path.clear();
        }
        Cursor c(data);
        QVector<Value> stack;
        QByteArray op;
        while (true) {
            c.skipWs();
            if (c.p >= c.n)
                break;
            char ch = c.s[c.p];
            if (ch == '(' || ch == '<' || ch == '[' || ch == '/' || ch == '+' || ch == '-'
                || ch == '.' || isDigit(ch)) {
                int before = c.p;
                Value v = parseValue(c);
                if (c.p == before) {
                    ++c.p;
                    continue;
                }
                stack.append(v);
                continue;
            }
            op.clear();
            while (c.p < c.n && !isWs(c.s[c.p]) && !isDelim(c.s[c.p])) {
                op.append(c.s[c.p]);
                ++c.p;
            }
            if (op.isEmpty()) {
                ++c.p;
                continue;
            }
            if (op == "BI") {
                skipInlineImage(c);
                stack.clear();
                continue;
            }
            if (op == "BMC" || op == "BDC") {
                if (skipMarked > 0) {
                    ++skipMarked;
                    stack.clear();
                    continue;
                }
                bool skip = false;
                for (int si = 0; si < stack.size(); ++si) {
                    const Value &sv = stack.at(si);
                    if (sv.kind == Value::Name && sv.bytes == "Artifact")
                        skip = true;
                    if (sv.kind == Value::Dict) {
                        QMap<QByteArray, Value>::const_iterator ait = sv.dict.constFind("ActualText");
                        if (ait != sv.dict.constEnd()) {
                            const Value &av = ait.value();
                            if (av.kind == Value::Str) {
                                QString at = decodePdfString(av.bytes, nullptr);
                                if (!at.isEmpty()) {
                                    notePosition();
                                    appendText(at);
                                }
                            }
                            skip = true;
                        }
                    }
                }
                if (skip)
                    skipMarked = 1;
                stack.clear();
                continue;
            }
            if (op == "EMC") {
                if (skipMarked > 0)
                    --skipMarked;
                stack.clear();
                continue;
            }
            if (skipMarked > 0) {
                stack.clear();
                continue;
            }
            // 图形状态
            if (op == "q") {
                gstack.append(gs);
            } else if (op == "Q") {
                if (!gstack.isEmpty()) gs = gstack.takeLast();
            } else if (op == "cm" && stack.size() >= 6) {
                double a = stack.at(stack.size() - 6).num, b = stack.at(stack.size() - 5).num;
                double cc = stack.at(stack.size() - 4).num, d = stack.at(stack.size() - 3).num;
                double e = stack.at(stack.size() - 2).num, f = stack.at(stack.size() - 1).num;
                gs.ctm = QTransform(a, b, cc, d, e, f) * gs.ctm;
            } else if ((op == "rg" || op == "g" || op == "scn") && stack.size() >= (op == "g" ? 1 : 3)) {
                int cnt = op == "g" ? 1 : (stack.size() >= 4 && stack.at(stack.size() - 4).kind == Value::Num
                                           && stack.last().kind == Value::Num ? 4 : 3);
                gs.fill = colorFromNumbers(stack, stack.size() - cnt, cnt, cnt == 4);
            } else if (op == "k" && stack.size() >= 4) {
                gs.fill = colorFromNumbers(stack, stack.size() - 4, 4, true);
            } else if ((op == "RG" || op == "G" || op == "SCN") && stack.size() >= (op == "G" ? 1 : 3)) {
                int cnt = op == "G" ? 1 : (stack.size() >= 4 && stack.at(stack.size() - 4).kind == Value::Num
                                           && stack.last().kind == Value::Num ? 4 : 3);
                gs.stroke = colorFromNumbers(stack, stack.size() - cnt, cnt, cnt == 4);
            } else if (op == "K" && stack.size() >= 4) {
                gs.stroke = colorFromNumbers(stack, stack.size() - 4, 4, true);
            } else if (op == "w" && !stack.isEmpty()) {
                gs.lineWidth = stack.last().num;
            } else if (op == "Tr" && !stack.isEmpty()) {
                gs.renderMode = (int)stack.last().num;
            }
            // 路径构造与绘制
            else if (op == "m" && stack.size() >= 2) {
                path.clear();
                pathClosed = false;
                path.append(mapPt(stack.at(stack.size() - 2).num, stack.last().num));
            } else if (op == "l" && stack.size() >= 2) {
                path.append(mapPt(stack.at(stack.size() - 2).num, stack.last().num));
            } else if (op == "re" && stack.size() >= 4) {
                double x = stack.at(stack.size() - 4).num, y = stack.at(stack.size() - 3).num;
                double w = stack.at(stack.size() - 2).num, h = stack.last().num;
                path.clear();
                pathClosed = true;
                path.append(mapPt(x, y));
                path.append(mapPt(x + w, y));
                path.append(mapPt(x + w, y + h));
                path.append(mapPt(x, y + h));
            } else if (op == "h") {
                pathClosed = true;
            } else if (op == "S" || op == "s" || op == "f" || op == "F" || op == "f*"
                       || op == "B" || op == "B*" || op == "b" || op == "b*" || op == "n") {
                const bool doFill = (op == "f" || op == "F" || op == "f*" || op == "B" || op == "B*" || op == "b" || op == "b*");
                const bool doStroke = (op == "S" || op == "s" || op == "B" || op == "B*" || op == "b" || op == "b*");
                if (doFill && path.size() >= 3) {
                    double minX = 1e9, maxX = -1e9, minY = 1e9, maxY = -1e9;
                    for (const QPointF &pt : path) {
                        minX = qMin(minX, pt.x()); maxX = qMax(maxX, pt.x());
                        minY = qMin(minY, pt.y()); maxY = qMax(maxY, pt.y());
                    }
                    FillRect fr;
                    fr.x = minX; fr.y = minY; fr.w = maxX - minX; fr.h = maxY - minY;
                    fr.color = gs.fill;
                    // 忽略几乎覆盖整页的填充（页面底色 / 水印块），避免污染文字背景与表格线
                    const bool pageBackdrop = fr.w > pageW * 0.9 && fr.h > pageH * 0.6;
                    if (fr.w > 0.05 && fr.h > 0.05 && !pageBackdrop && fills.size() < 4000)
                        fills.append(fr);
                }
                if (doStroke && path.size() >= 2) {
                    int count = path.size() - 1 + (pathClosed ? 1 : 0);
                    for (int k = 0; k < count && strokes.size() < 6000; ++k) {
                        const QPointF &p1 = path.at(k);
                        const QPointF &p2 = path.at((k + 1) % path.size());
                        Seg sg;
                        sg.x1 = p1.x(); sg.y1 = p1.y(); sg.x2 = p2.x(); sg.y2 = p2.y();
                        sg.color = gs.stroke;
                        strokes.append(sg);
                    }
                }
                path.clear();
                pathClosed = false;
            }
            // 文本状态与绘制
            else if (op == "Tf" && stack.size() >= 2) {
                const Value &nameV = stack.at(stack.size() - 2);
                if (nameV.kind == Value::Name) {
                    QMap<QByteArray, FontInfo>::const_iterator fit = fonts.constFind(nameV.bytes);
                    curFont = fit != fonts.constEnd() ? &fit.value() : nullptr;
                    gs.fontKey = nameV.bytes;
                    gs.font = curFont ? *curFont : FontInfo();
                    gs.hasFont = curFont != nullptr;
                }
                if (stack.last().kind == Value::Num && stack.last().num > 0)
                    gs.fontSize = stack.last().num;
            } else if (op == "Tj" || op == "'" || op == "\"") {
                if (op == "'" || op == "\"") {
                    tlm = QTransform(1, 0, 0, 1, 0, -(leading > 0 ? leading : gs.fontSize * 1.2)) * tlm;
                    pendingSpace = false;
                }
                int idx = stack.size() - 1;
                if (idx >= 0 && stack.at(idx).kind == Value::Str) {
                    QByteArray bytes = stack.at(idx).bytes;
                    QString t = gs.hasFont ? gs.font.decode(bytes) : QString::fromLatin1(bytes);
                    notePosition();
                    appendText(t);
                }
            } else if (op == "TJ") {
                if (!stack.isEmpty() && stack.last().kind == Value::Array) {
                    const QVector<Value> &arr = stack.last().arr;
                    for (const Value &item : arr) {
                        if (item.kind == Value::Str) {
                            QString t = gs.hasFont ? gs.font.decode(item.bytes) : QString::fromLatin1(item.bytes);
                            notePosition();
                            appendText(t);
                        } else if (item.kind == Value::Num) {
                            if (item.num <= -140)
                                pendingSpace = true;
                        }
                    }
                }
            } else if (op == "Td" || op == "TD") {
                if (stack.size() >= 2) {
                    double tx = stack.at(stack.size() - 2).num;
                    double ty = stack.at(stack.size() - 1).num;
                    if (op == "TD") leading = -ty;
                    tlm = QTransform(1, 0, 0, 1, tx, ty) * tlm;
                }
            } else if (op == "Tm") {
                if (stack.size() >= 6) {
                    tlm = QTransform(stack.at(stack.size() - 6).num, stack.at(stack.size() - 5).num,
                                     stack.at(stack.size() - 4).num, stack.at(stack.size() - 3).num,
                                     stack.at(stack.size() - 2).num, stack.at(stack.size() - 1).num);
                }
            } else if (op == "T*") {
                tlm = QTransform(1, 0, 0, 1, 0, -(leading > 0 ? leading : gs.fontSize * 1.2)) * tlm;
            } else if (op == "TL") {
                if (!stack.isEmpty() && stack.last().kind == Value::Num)
                    leading = stack.last().num;
            } else if (op == "BT") {
                tlm = QTransform();
            } else if (op == "ET") {
                // 文本对象结束
            } else if (op == "Do") {
                if (!stack.isEmpty() && stack.last().kind == Value::Name && depth < 4) {
                    QByteArray name = stack.last().bytes;
                    Value xo = doc.get(resources, "XObject");
                    if (xo.kind == Value::Dict) {
                        const Value xval = xo.dict.value(name);
                        const Obj *xobj = doc.resolveObj(xval);
                        if (xobj && xobj->hasStream) {
                            QByteArray xt = dictName(doc, xobj->val, "Subtype");
                            if (xt == "Image") {
                                bool isImg = false;
                                QString rel = extractImage(doc, *xobj, &isImg);
                                if (isImg) {
                                    const double dw = qMax(qAbs(gs.ctm.m11()), qAbs(gs.ctm.m21()));
                                    const double dh = qMax(qAbs(gs.ctm.m12()), qAbs(gs.ctm.m22()));
                                    addImage(rel, gs.ctm.map(QPointF(0, 0)).y(), dw, dh);
                                }
                            } else if (xt == "Form") {
                                QByteArray sub = doc.streamData(*xobj);
                                Value subRes = resources;
                                if (xobj->val.kind == Value::Dict) {
                                    Value sr = doc.get(xobj->val, "Resources");
                                    if (sr.kind == Value::Dict)
                                        subRes = sr;
                                }
                                gstack.append(gs);
                                Value matrix = doc.get(xobj->val, "Matrix");
                                if (matrix.kind == Value::Array && matrix.arr.size() == 6) {
                                    const QVector<Value> &m = matrix.arr;
                                    gs.ctm = QTransform(m.at(0).num, m.at(1).num, m.at(2).num,
                                                        m.at(3).num, m.at(4).num, m.at(5).num) * gs.ctm;
                                }
                                parseStream(sub, subRes, false, depth + 1);
                                gs = gstack.takeLast();
                            }
                        }
                    }
                }
            }
            stack.clear();
        }
    }
};

QString pdfTitle(const PdfDoc &doc, const QByteArray &data, bool *garbled)
{
    if (garbled)
        *garbled = false;
    auto titleOf = [&](const Value &dict) -> QString {
        Value tv = doc.get(dict, "Title");
        if (tv.kind != Value::Str)
            return QString();
        if (garbled)
            *garbled = false;
        bool repaired = false;
        const QString t = sanitizePdfTitle(decodePdfString(tv.bytes, &repaired));
        if (garbled && (repaired || t.isEmpty()))
            *garbled = true;
        return t;
    };
    // 优先使用 trailer /Info 指向的文档信息字典，避免误取书签/结构树里的 Title
    int infoId = -1;
    QRegularExpression trRe(QStringLiteral("trailer\\s*<<[\\s\\S]{0,4096}?/Info\\s+(\\d+)\\s+\\d+\\s+R"));
    QRegularExpressionMatch tm = trRe.match(QString::fromLatin1(data));
    if (tm.hasMatch())
        infoId = tm.captured(1).toInt();
    if (infoId >= 0 && doc.objs.contains(infoId)) {
        const Obj &o = doc.objs.value(infoId);
        if (o.val.kind == Value::Dict) {
            QString t = titleOf(o.val);
            if (!t.isEmpty())
                return t;
        }
    }
    for (QMap<int, Obj>::const_iterator it = doc.objs.constBegin(); it != doc.objs.constEnd(); ++it) {
        const Obj &o = it.value();
        if (o.val.kind != Value::Dict || !o.val.dict.contains("Title"))
            continue;
        const bool isInfo = dictName(doc, o.val, "Type") == "Info"
            || o.val.dict.contains("Producer") || o.val.dict.contains("Creator")
            || o.val.dict.contains("CreationDate") || o.val.dict.contains("Author");
        if (!isInfo)
            continue;
        QString t = titleOf(o.val);
        if (!t.isEmpty())
            return t;
    }
    return QString();
}

} // namespace

QByteArray decodeFlate(const QByteArray &in, bool *ok)
{
    return decodeFlateImpl(in, ok);
}

Result extract(const QString &path)
{
    Result res;
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        res.note = QStringLiteral("无法读取 PDF 文件");
        return res;
    }
    QByteArray data = f.readAll();
    if (!data.startsWith("%PDF")) {
        res.note = QStringLiteral("不是有效的 PDF 文件");
        return res;
    }
    PdfDoc doc;
    parseObjects(data, doc.objs);

    // 解压对象流（/Type /ObjStm）
    QVector<int> objStmIds;
    for (QMap<int, Obj>::const_iterator it = doc.objs.constBegin(); it != doc.objs.constEnd(); ++it) {
        const Obj &o = it.value();
        if (o.hasStream && o.val.kind == Value::Dict
            && dictName(doc, o.val, "Type") == "ObjStm")
            objStmIds.append(it.key());
    }
    for (int sid : objStmIds) {
        const Obj base = doc.objs.value(sid);
        QByteArray buf = doc.streamData(base);
        if (buf.isEmpty())
            continue;
        int nObj = 0, first = 0;
        Value nv = doc.get(base.val, "N");
        Value fv = doc.get(base.val, "First");
        if (nv.kind == Value::Num) nObj = (int)nv.num;
        if (fv.kind == Value::Num) first = (int)fv.num;
        if (nObj <= 0 || nObj > 200000 || first <= 0 || first > buf.size())
            continue;
        Cursor hc(buf);
        QVector<QPair<int, int>> pairs;
        for (int i = 0; i < nObj * 2; ++i) {
            hc.skipWs();
            int st = hc.p;
            while (hc.p < hc.n && !isWs(hc.s[hc.p]))
                ++hc.p;
            bool ok = false;
            int v = QByteArray(hc.s + st, hc.p - st).toInt(&ok);
            if (!ok)
                break;
            if (i % 2 == 0)
                pairs.append(qMakePair(v, 0));
            else if (!pairs.isEmpty())
                pairs.last().second = v;
        }
        for (int i = 0; i < pairs.size(); ++i) {
            int onum = pairs.at(i).first;
            int off = pairs.at(i).second;
            if (onum == sid && doc.objs.contains(onum))
                continue;
            if (first + off < 0 || first + off >= buf.size())
                continue;
            Cursor oc(buf, first + off);
            Value v = parseValue(oc);
            if (!v.dict.isEmpty() || v.kind == Value::Dict || v.kind == Value::Array) {
                Obj no;
                no.val = v;
                no.order = base.order;
                if (!doc.objs.contains(onum))
                    doc.objs.insert(onum, no);
            }
        }
    }

    // 收集页面
    QVector<PageData> pages;
    const Value *catalogPages = nullptr;
    Value catalogPagesVal;
    for (QMap<int, Obj>::const_iterator it = doc.objs.constBegin(); it != doc.objs.constEnd(); ++it) {
        const Obj &o = it.value();
        if (o.val.kind == Value::Dict && dictName(doc, o.val, "Type") == "Catalog") {
            QMap<QByteArray, Value>::const_iterator pit = o.val.dict.constFind("Pages");
            if (pit != o.val.dict.constEnd()) {
                catalogPagesVal = pit.value();
                catalogPages = &catalogPagesVal;
                break;
            }
        }
    }
    if (catalogPages)
        collectPages(doc, *catalogPages, Value(), QRectF(), pages, 0);
    if (pages.isEmpty()) {
        for (QMap<int, Obj>::const_iterator it = doc.objs.constBegin(); it != doc.objs.constEnd(); ++it) {
            const Obj &o = it.value();
            if (o.val.kind == Value::Dict && dictName(doc, o.val, "Type") == "Page") {
                PageData p;
                Value rv = doc.get(o.val, "Resources");
                if (rv.kind == Value::Dict)
                    p.resources = rv;
                Value mb = doc.get(o.val, "MediaBox");
                if (mb.kind == Value::Array && mb.arr.size() >= 4)
                    p.mediaBox = QRectF(mb.arr.at(0).num, mb.arr.at(1).num,
                                        mb.arr.at(2).num - mb.arr.at(0).num,
                                        mb.arr.at(3).num - mb.arr.at(1).num);
                QMap<QByteArray, Value>::const_iterator cit = o.val.dict.constFind("Contents");
                if (cit != o.val.dict.constEnd())
                    appendObjContent(doc, cit.value(), &p.content);
                pages.append(p);
            }
        }
    }

    ContentParser cp(doc);
    for (int pi = 0; pi < pages.size(); ++pi) {
        cp.pageW = pages.at(pi).mediaBox.width() > 0 ? pages.at(pi).mediaBox.width() : 595.0;
        cp.pageH = pages.at(pi).mediaBox.height() > 0 ? pages.at(pi).mediaBox.height() : 842.0;
        if (pi > 0) {
            cp.html += QStringLiteral("<p style=\"margin:0 0 8px 0;\"></p>");
            cp.plain += "\n";
        }
        cp.parseStream(pages.at(pi).content, pages.at(pi).resources, true);
        cp.layoutPage();
    }

    res.title = pdfTitle(doc, data, &res.titleGarbled);
    res.ok = !cp.plain.trimmed().isEmpty() || cp.imageCount > 0;
    if (!res.ok) {
        res.note = QStringLiteral("未从 PDF 中提取到文本或图片（可能是扫描件或加密 PDF）");
        return res;
    }
    res.plain = cp.plain.trimmed();
    res.html = QStringLiteral("<div style=\"font-size:13px;\">%1</div>").arg(cp.html);
    return res;
}

} // namespace PdfImport
