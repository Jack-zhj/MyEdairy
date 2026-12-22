import io
import os

base = os.path.dirname(os.path.abspath(__file__))
root = os.path.dirname(base)


def read(p):
    return open(p, encoding='utf-8').read()


def replace_section(src, start_marker, new_body):
    i = src.index(start_marker)
    j = src.index(')QSS";', i) + len(')QSS";')
    body = new_body.rstrip('\n')
    return src[:i] + start_marker + '\n' + body + '\n)QSS";' + src[j:]


p = os.path.join(root, 'src', 'theme.cpp')
s = read(p)

s = replace_section(s, 'const char *kStyleTemplate = R"QSS(', read(os.path.join(base, 'new_style.qss')))
s = replace_section(s, 'const char *kMsgBoxStyle = R"QSS(', read(os.path.join(base, 'new_msgbox.qss')))
s = replace_section(s, 'const char *kCalendarStyle = R"QSS(', read(os.path.join(base, 'new_cal.qss')))

# replace scaleFonts() function
i = s.index('// 与 Python scale_fonts 一致')
j = s.index('const Base *findBase(const QString &key)')
new_scale = '''// 以 13px 为基准，按比例缩放全部 font-size，保留模板中的字号层次
QString scaleFontSizes(const QString &css, int basePx)
{
    const double factor = qBound(11, basePx, 20) / 13.0;
    QString out;
    out.reserve(css.size() + 64);
    static const QRegularExpression re(QStringLiteral("font-size:(\\\\d+)px"));
    int last = 0;
    QRegularExpressionMatchIterator it = re.globalMatch(css);
    while (it.hasNext()) {
        QRegularExpressionMatch m = it.next();
        int n = qRound(m.captured(1).toInt() * factor);
        n = qBound(9, n, 44);
        out += css.mid(last, m.capturedStart() - last);
        out += QStringLiteral("font-size:%1px").arg(n);
        last = m.capturedEnd();
    }
    out += css.mid(last);
    return out;
}

'''
s = s[:i] + new_scale + s[j:]

# replace buildStyle
i = s.index('QString buildStyle(const QString &key)')
j = s.index('} // namespace Theme')
new_build = '''QString buildStyle(const QString &key, int baseFontPx)
{
    QHash<QString, QString> pal = palette(key);
    QString css = QString::fromUtf8(kStyleTemplate);
    // 长键优先，避免前缀误替换
    QStringList keys = pal.keys();
    std::sort(keys.begin(), keys.end(), [](const QString &a, const QString &b) {
        return a.size() > b.size();
    });
    for (const QString &k : keys)
        css.replace("$" + k, pal.value(k));
    css += QString::fromUtf8(kMsgBoxStyle);
    css += QString::fromUtf8(kCalendarStyle);
    return scaleFontSizes(css, baseFontPx);
}

'''
s = s[:i] + new_build + s[j:]
open(p, 'w', encoding='utf-8', newline='\n').write(s)

# theme.h signature
hp = os.path.join(root, 'src', 'theme.h')
h = read(hp)
h = h.replace('QString buildStyle(const QString &key);',
              'QString buildStyle(const QString &key, int baseFontPx = 13);')
open(hp, 'w', encoding='utf-8', newline='\n').write(h)
print('theme patched')
