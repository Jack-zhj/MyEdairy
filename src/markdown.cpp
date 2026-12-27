#include "markdown.h"
#include "images.h"

#include <QColor>
#include <QDir>
#include <QJsonDocument>
#include <QJsonParseError>
#include <algorithm>
#include <QRegularExpression>
#include <QUrl>
#include <functional>

namespace Markdown {

namespace {

const int kDetectLimit = 8192;

QString mixColor(const QString &a, const QString &b, double t)
{
    QColor ca(a), cb(b);
    auto ch = [&](int x, int y) {
        double v = x + (y - x) * t;
        return qBound(0, (int)(v + 0.5), 255);
    };
    QColor o(ch(ca.red(), cb.red()), ch(ca.green(), cb.green()), ch(ca.blue(), cb.blue()));
    return o.name(QColor::HexRgb);
}

QString esc(const QString &s)
{
    return s.toHtmlEscaped();
}

QString reReplace(const QString &s, const QRegularExpression &re,
                  const std::function<QString(const QRegularExpressionMatch &)> &fn)
{
    QString out;
    int last = 0;
    QRegularExpressionMatchIterator it = re.globalMatch(s);
    while (it.hasNext()) {
        QRegularExpressionMatch m = it.next();
        out += s.mid(last, m.capturedStart() - last);
        out += fn(m);
        last = m.capturedEnd();
    }
    out += s.mid(last);
    return out;
}

struct Skin {
    QString text = QStringLiteral("#2b2b2b");
    QString panel = QStringLiteral("#ffffff");
    QString sub = QStringLiteral("#777777");
    QString accent = QStringLiteral("#316ac5");
    QString line = QStringLiteral("#e2e2e2");
    QString codeBg, codeBorder, quoteBg, headBg, tableHead, inlineBg;
    QString mono = QStringLiteral("Consolas,'Courier New','Microsoft YaHei',monospace");

    explicit Skin(const QHash<QString, QString> &pal)
    {
        if (!pal.isEmpty()) {
            text = pal.value("text", text);
            panel = pal.value("panel", panel);
            sub = pal.value("sub", sub);
            accent = pal.value("accent", accent);
            line = pal.value("line", line);
        }
        codeBg = mixColor(panel, text, 0.09);
        codeBorder = mixColor(panel, text, 0.16);
        quoteBg = mixColor(panel, accent, 0.07);
        headBg = mixColor(panel, accent, 0.10);
        tableHead = mixColor(panel, accent, 0.09);
        inlineBg = mixColor(panel, text, 0.09);
    }
};

const QRegularExpression &fenceRe()
{
    static const QRegularExpression re(QStringLiteral("^\\s{0,3}(`{3,}|~{3,})\\s*([\\w+#.\\-]*)\\s*$"));
    return re;
}
const QRegularExpression &headRe()
{
    static const QRegularExpression re(QStringLiteral("^\\s{0,3}(#{1,6})\\s+(.*?)\\s*#*\\s*$"));
    return re;
}
const QRegularExpression &hrRe()
{
    static const QRegularExpression re(QStringLiteral("^\\s{0,3}([-*_])(?:\\s*\\1){2,}\\s*$"));
    return re;
}
const QRegularExpression &ulRe()
{
    static const QRegularExpression re(QStringLiteral("^(\\s*)([-*+])\\s+(.*)$"));
    return re;
}
const QRegularExpression &olRe()
{
    static const QRegularExpression re(QStringLiteral("^(\\s*)(\\d{1,3})[.)]\\s+(.*)$"));
    return re;
}
const QRegularExpression &quoteRe()
{
    static const QRegularExpression re(QStringLiteral("^\\s{0,3}>\\s?(.*)$"));
    return re;
}
const QRegularExpression &tableSepRe()
{
    static const QRegularExpression re(QStringLiteral("^\\s*\\|?[\\s:\\-|]+\\|[\\s:\\-|]*$"));
    return re;
}
const QRegularExpression &taskRe()
{
    static const QRegularExpression re(QStringLiteral("^\\[([ xX])\\]\\s*(.*)$"));
    return re;
}
const QRegularExpression &indentCodeRe()
{
    static const QRegularExpression re(QStringLiteral("^(?: {4}|\\t)"));
    return re;
}

QString detectHead(const QString &code)
{
    return code.left(kDetectLimit).trimmed();
}

QString codeBlock(const QString &code, const QString &lang, const Skin &sk)
{
    QString label = lang.trimmed();
    if (label.isEmpty())
        label = detectLang(code);
    QString head;
    if (!label.isEmpty()) {
        head = QString("<p style=\"margin:0 0 3px 0;color:%1;font-size:8.5pt;\">%2</p>")
                   .arg(sk.sub, esc(label.toUpper()));
    }
    QString body = QString("<pre style=\"margin:0;font-family:%1;font-size:9.5pt;color:%2;\">%3</pre>")
                       .arg(sk.mono, sk.text, esc(code));
    return QString("<table width=\"100%\" border=\"1\" bordercolor=\"%1\" cellspacing=\"0\" "
                   "cellpadding=\"9\" bgcolor=\"%2\"><tr><td>%3%4</td></tr></table>"
                   "<p style=\"margin:0 0 8px 0;font-size:6pt;\"></p>")
        .arg(sk.codeBorder, sk.codeBg, head, body);
}

QString localUrl(const QString &src)
{
    if (src.startsWith("http://") || src.startsWith("https://") || src.startsWith("data:"))
        return src;
    QString p = Images::resolvePath(src);
    if (!p.isEmpty())
        return QStringLiteral("file:///") + QDir::fromNativeSeparators(p);
    return QString();
}

QString inlineText(const QString &src, const Skin &sk)
{
    QString s = esc(src);
    QStringList stash;
    // 行内代码先占位，避免内部的 * _ 被误当强调
    static const QRegularExpression inlineCode(QStringLiteral("`([^`\\n]+)`"));
    s = reReplace(s, inlineCode, [&](const QRegularExpressionMatch &m) {
        stash.append(m.captured(1));
        return QString(QChar(0)) + QString::number(stash.size() - 1) + QString(QChar(0));
    });
    // 图片
    static const QRegularExpression imgRe(
        QStringLiteral("!\\[([^\\]]*)\\]\\(([^)\\s]+)(?:\\s+&quot;[^&]*&quot;)?\\)"));
    s = reReplace(s, imgRe, [&](const QRegularExpressionMatch &m) {
        QString alt = m.captured(1), srcSel = m.captured(2);
        QString url = localUrl(srcSel);
        if (!url.isEmpty())
            return QString("<img src=\"%1\" alt=\"%2\">").arg(esc(url), alt);
        return QString("<span style=\"color:%1;\">［图片：%2］</span>").arg(sk.sub, alt.isEmpty() ? srcSel : alt);
    });
    // 链接
    static const QRegularExpression linkRe(
        QStringLiteral("\\[([^\\]]+)\\]\\(([^)\\s]+)(?:\\s+&quot;[^&]*&quot;)?\\)"));
    s = reReplace(s, linkRe, [&](const QRegularExpressionMatch &m) {
        return QString("<a href=\"%1\">%2</a>").arg(m.captured(2), m.captured(1));
    });
    // <https://…>
    static const QRegularExpression autoLink(QStringLiteral("&lt;(https?://[^\\s&]+)&gt;"));
    s = reReplace(s, autoLink, [&](const QRegularExpressionMatch &m) {
        return QString("<a href=\"%1\">%1</a>").arg(m.captured(1));
    });
    // 强调
    static const QRegularExpression bold1(QStringLiteral("\\*\\*([^*\\n]+)\\*\\*"));
    static const QRegularExpression bold2(QStringLiteral("__([^_\\n]+)__"));
    static const QRegularExpression ital1(QStringLiteral("(?<!\\*)\\*([^*\\n]+)\\*(?!\\*)"));
    static const QRegularExpression ital2(QStringLiteral("(?<![\\w_])_([^_\\n]+)_(?![\\w_])"));
    static const QRegularExpression strike(QStringLiteral("~~([^~\\n]+)~~"));
    s = reReplace(s, bold1, [](const QRegularExpressionMatch &m) { return "<b>" + m.captured(1) + "</b>"; });
    s = reReplace(s, bold2, [](const QRegularExpressionMatch &m) { return "<b>" + m.captured(1) + "</b>"; });
    s = reReplace(s, ital1, [](const QRegularExpressionMatch &m) { return "<i>" + m.captured(1) + "</i>"; });
    s = reReplace(s, ital2, [](const QRegularExpressionMatch &m) { return "<i>" + m.captured(1) + "</i>"; });
    s = reReplace(s, strike, [](const QRegularExpressionMatch &m) { return "<s>" + m.captured(1) + "</s>"; });
    // 复原行内代码
    for (int i = 0; i < stash.size(); ++i) {
        QString token = QString(QChar(0)) + QString::number(i) + QString(QChar(0));
        s.replace(token, QString("<span style=\"font-family:%1;background-color:%2;\">%3</span>")
                              .arg(sk.mono, sk.inlineBg, esc(stash.at(i))));
    }
    return s;
}

QString tableHtml(const QVector<QStringList> &rows, const Skin &sk)
{
    if (rows.isEmpty())
        return QString();
    int ncol = 0;
    for (const QStringList &r : rows)
        ncol = qMax(ncol, r.size());
    QString out = QString("<table width=\"100%\" border=\"1\" cellspacing=\"0\" cellpadding=\"6\" "
                          "bordercolor=\"%1\">").arg(sk.codeBorder);
    for (int idx = 0; idx < rows.size(); ++idx) {
        QStringList cells = rows.at(idx);
        while (cells.size() < ncol)
            cells.append(QString());
        QString bg = idx == 0 ? QString(" bgcolor=\"%1\"").arg(sk.tableHead) : QString();
        out += QString("<tr%1>").arg(bg);
        for (const QString &c : cells) {
            QString style = idx == 0 ? QStringLiteral(" style=\"font-weight:600;\"") : QString();
            out += QString("<td%1>%2</td>").arg(style, inlineText(c.trimmed(), sk));
        }
        out += "</tr>";
    }
    out += "</table>";
    return out;
}

QStringList splitRow(const QString &line)
{
    QString s = line.trimmed();
    if (s.startsWith('|')) s = s.mid(1);
    if (s.endsWith('|')) s = s.left(s.size() - 1);
    QStringList cells = s.split('|');
    return cells;
}

struct ListItem {
    int indent;
    bool ol;
    QString num;
    QString body;
};

QString listBlock(const QStringList &lines, const Skin &sk)
{
    QVector<ListItem> items;
    QVector<int> indents;
    for (const QString &line : lines) {
        QRegularExpressionMatch mu = ulRe().match(line);
        QRegularExpressionMatch mo = olRe().match(line);
        QRegularExpressionMatch m = mu.hasMatch() ? mu : mo;
        if (!m.hasMatch())
            continue;
        int indent = m.captured(1).replace("\t", "  ").size();
        QString body = m.captured(3);
        QString num = mo.hasMatch() ? mo.captured(2) : QString();
        QRegularExpressionMatch task = taskRe().match(body);
        if (task.hasMatch()) {
            body = (task.captured(1).toLower() == "x" ? QStringLiteral("☑ ") : QStringLiteral("☐ "))
                   + task.captured(2);
        }
        ListItem it;
        it.indent = indent;
        it.ol = mo.hasMatch();
        it.num = num;
        it.body = body;
        items.append(it);
        if (!indents.contains(indent))
            indents.append(indent);
    }
    if (items.isEmpty())
        return QString();
    std::sort(indents.begin(), indents.end());
    QString out;
    for (const ListItem &it : items) {
        int level = indents.indexOf(it.indent);
        int pad = 6 + level * 20;
        QString mark;
        if (it.ol) {
            mark = (it.num.isEmpty() ? QStringLiteral("1") : it.num) + ".";
        } else {
            static const char *bullets[] = {"•", "◦", "▪"};
            mark = QString::fromUtf8(bullets[qMin(level, 2)]);
        }
        out += QString("<p style=\"margin:2px 0 2px %1px;font-size:12.5pt;line-height:150%%;\">"
                       "<span style=\"color:%2;\">%3</span>　%4</p>")
                   .arg(pad).arg(sk.accent, mark, inlineText(it.body, sk));
    }
    return out;
}

} // namespace

QString detectLang(const QString &code)
{
    QString s = detectHead(code);
    if (s.isEmpty())
        return QString();
    QChar head = s.at(0);
    auto has = [&](const QString &pat, QRegularExpression::PatternOptions opts = QRegularExpression::NoPatternOption) {
        return s.contains(QRegularExpression(pat, opts));
    };
    if (head == '{' || head == '[') {
        QJsonParseError pe;
        QJsonDocument doc = QJsonDocument::fromJson(s.toUtf8(), &pe);
        if (pe.error == QJsonParseError::NoError && !doc.isNull())
            return QStringLiteral("json");
        if (has(QStringLiteral("(?m)^[ \\t]*\"[^\"]+\"[ \\t]*:"), QRegularExpression::MultilineOption))
            return QStringLiteral("json");
    }
    if (s.startsWith("<?xml"))
        return QStringLiteral("xml");
    if (has(QStringLiteral("^<(!DOCTYPE|html|head|body|div|table)\\b"), QRegularExpression::CaseInsensitiveOption))
        return QStringLiteral("html");
    if (has(QStringLiteral("(?m)^[ \\t]*\\[[A-Za-z0-9_.\\- ]+\\][ \\t]*$"), QRegularExpression::MultilineOption))
        return QStringLiteral("ini");
    int keyLines = 0;
    {
        QRegularExpression re(QStringLiteral("(?m)^[ \\t]*[A-Za-z_][\\w.\\-]*[ \\t]*:[ \\t]*\\S"), QRegularExpression::MultilineOption);
        QRegularExpressionMatchIterator it = re.globalMatch(s);
        while (it.hasNext()) { it.next(); ++keyLines; }
    }
    if (keyLines >= 2 && !has(QStringLiteral("[;{}][ \\t]*$"), QRegularExpression::MultilineOption))
        return QStringLiteral("yaml");
    if (has(QStringLiteral("(?m)^[ \\t]*(def|class|import|from|async[ \\t]+def)[ \\t]+\\w"), QRegularExpression::MultilineOption))
        return QStringLiteral("python");
    if (has(QStringLiteral("(?m)(function[ \\t]+\\w+[ \\t]*\\(|=>[ \\t]*\\{|const[ \\t]+\\w+[ \\t]*=|let[ \\t]+\\w+[ \\t]*=)"), QRegularExpression::MultilineOption))
        return QStringLiteral("javascript");
    if (has(QStringLiteral("(?m)^[ \\t]*(#include[ \\t]*<|int[ \\t]+main[ \\t]*\\(|printf[ \\t]*\\()"), QRegularExpression::MultilineOption))
        return QStringLiteral("c");
    if (has(QStringLiteral("(?im)^[ \\t]*(select|insert|update|delete|create[ \\t]+table)[ \\t]+"), QRegularExpression::MultilineOption | QRegularExpression::CaseInsensitiveOption))
        return QStringLiteral("sql");
    if (has(QStringLiteral("(?m)^[ \\t]*(sudo|apt|apt-get|yum|npm|pip|git|cd|ls|grep|systemctl|docker)[ \\t]"), QRegularExpression::MultilineOption))
        return QStringLiteral("shell");
    if (has(QStringLiteral("(?m)^[ \\t]*(public|private|protected)[ \\t]+\\w+.*\\("), QRegularExpression::MultilineOption))
        return QStringLiteral("java");
    if (has(QStringLiteral("(?m)^[ \\t]*(package|func)[ \\t]+\\w"), QRegularExpression::MultilineOption))
        return QStringLiteral("go");
    if (has(QStringLiteral("(?m)^[ \\t]*(<\\?php|use[ \\t]+\\w+;)"), QRegularExpression::MultilineOption))
        return QStringLiteral("php");
    return QString();
}

bool looksLikeCode(const QString &text)
{
    QString s = detectHead(text);
    if (s.size() < 12)
        return false;
    QString lang = detectLang(s);
    if (lang == "json" || lang == "xml" || lang == "html" || lang == "ini")
        return true;
    if (lang == "yaml") {
        QRegularExpression re(QStringLiteral("(?m)^[ \\t]*[A-Za-z_][\\w.\\-]*[ \\t]*:[ \\t]*\\S"), QRegularExpression::MultilineOption);
        int cnt = 0;
        QRegularExpressionMatchIterator it = re.globalMatch(s);
        while (it.hasNext()) { it.next(); ++cnt; }
        if (cnt >= 3)
            return true;
    }
    return lang == "python" || lang == "javascript" || lang == "c" || lang == "sql"
           || lang == "shell" || lang == "java" || lang == "go" || lang == "php";
}

bool looksLikeMarkdown(const QString &text)
{
    // 只检查前 300 行：原实现先对整串 trimmed() 再 split('\n')，数 MB 正文打开时
    // 会产生大字符串拷贝与上万个分片，是打开大文档卡顿的来源之一。
    int start = 0;
    const int total = text.size();
    while (start < total && text.at(start).isSpace())
        ++start;
    if (total - start < 3)
        return false;
    int endPos = total;
    int lineBreaks = 0;
    for (int i = start; i < total; ++i) {
        if (text.at(i) == QLatin1Char('\n') && ++lineBreaks >= 300) {
            endPos = i;
            break;
        }
    }
    const QString s = text.mid(start, endPos - start);
    if (s.trimmed().size() < 3)
        return false;
    int score = 0;
    bool strong = false;
    QStringList lines = s.split('\n');
    static const QRegularExpression mdLink(QStringLiteral("^\\s*\\[[^\\]]+\\]\\([^)]+\\)"));
    static const QRegularExpression boldRe(QStringLiteral("\\*\\*[^*\\n]+\\*\\*"));
    static const QRegularExpression codeRe(QStringLiteral("`[^`\\n]+`"));
    for (QString ln : lines) {
        ln = ln.left(1000);
        if (fenceRe().match(ln).hasMatch()) { strong = true; score += 3; }
        else if (headRe().match(ln).hasMatch()) { strong = true; score += 2; }
        else if (hrRe().match(ln).hasMatch()) { score += 1; }
        else if (ln.trimmed().startsWith('|') && ln.count('|') >= 3) { strong = true; score += 2; }
        else if (ulRe().match(ln).hasMatch() || olRe().match(ln).hasMatch()) { score += 1; }
        else if (quoteRe().match(ln).hasMatch()) { score += 1; }
        else if (ln.contains(boldRe) || ln.contains(codeRe)) { score += 1; }
        else if (mdLink.match(ln).hasMatch()) { score += 1; }
    }
    return (strong && score >= 2) || score >= 4;
}

QString renderMarkdown(const QString &src, const QHash<QString, QString> &pal)
{
    Skin sk(pal);
    QString text = src;
    text.replace("\r\n", "\n");
    text.replace("\r", "\n");
    QStringList lines = text.split('\n');
    QStringList out;
    int i = 0, n = lines.size();
    while (i < n) {
        int loopStart = i;
        QString line = lines.at(i);
        if (line.trimmed().isEmpty()) { ++i; continue; }

        // 围栏代码块
        QRegularExpressionMatch fm = fenceRe().match(line);
        if (fm.hasMatch()) {
            QChar fenceChar = fm.captured(1).at(0);
            QString lang = fm.captured(2);
            QStringList buf;
            ++i;
            QRegularExpression closeRe(QString("^\\s{0,3}%1{3,}\\s*$")
                                           .arg(QRegularExpression::escape(QString(fenceChar))));
            while (i < n && !closeRe.match(lines.at(i)).hasMatch()) {
                buf.append(lines.at(i));
                ++i;
            }
            ++i;
            out.append(codeBlock(buf.join("\n"), lang, sk));
            continue;
        }
        // 缩进代码块（前面必须是空行）
        if (indentCodeRe().match(line).hasMatch()
            && (i == 0 || lines.at(i - 1).trimmed().isEmpty())) {
            QStringList buf;
            while (i < n && (indentCodeRe().match(lines.at(i)).hasMatch()
                             || lines.at(i).trimmed().isEmpty())) {
                QString cur = lines.at(i);
                if (cur.startsWith("    "))
                    cur = cur.mid(4);
                else {
                    int k = 0;
                    while (k < cur.size() && (cur.at(k) == '\t' || cur.at(k) == ' ')) ++k;
                    cur = cur.mid(k);
                }
                buf.append(cur);
                ++i;
            }
            while (!buf.isEmpty() && buf.last().trimmed().isEmpty())
                buf.removeLast();
            out.append(codeBlock(buf.join("\n"), QString(), sk));
            continue;
        }
        // 标题
        QRegularExpressionMatch hm = headRe().match(line);
        if (hm.hasMatch()) {
            int level = hm.captured(1).size();
            static const char *sizes[] = {"21pt", "18pt", "15.5pt", "13.5pt", "12.5pt", "12pt"};
            QString size = sizes[qBound(1, level, 6) - 1];
            QString top = level <= 2 ? QStringLiteral("14px") : QStringLiteral("10px");
            out.append(QString("<p style=\"margin:%1 0 6px 0;font-size:%2;font-weight:700;"
                               "color:%3;\">%4</p>")
                           .arg(top, size, sk.text, inlineText(hm.captured(2), sk)));
            ++i;
            continue;
        }
        // 分割线
        if (hrRe().match(line).hasMatch()) {
            out.append(QStringLiteral("<hr style=\"margin:12px 0;\">"));
            ++i;
            continue;
        }
        // 表格
        if (line.trimmed().startsWith('|') && line.count('|') >= 2 && i + 1 < n
            && tableSepRe().match(lines.at(i + 1)).hasMatch() && lines.at(i + 1).contains('-')) {
            QVector<QStringList> rows;
            rows.append(splitRow(line));
            i += 2;
            while (i < n && lines.at(i).trimmed().startsWith('|')) {
                rows.append(splitRow(lines.at(i)));
                ++i;
            }
            out.append(tableHtml(rows, sk));
            continue;
        }
        // 引用
        if (quoteRe().match(line).hasMatch()) {
            QStringList buf;
            while (i < n) {
                QRegularExpressionMatch qm = quoteRe().match(lines.at(i));
                if (!qm.hasMatch()) break;
                buf.append(qm.captured(1));
                ++i;
            }
            QStringList innerParts;
            for (const QString &x : buf)
                innerParts.append(inlineText(x, sk));
            QString inner = innerParts.join("<br>");
            out.append(QString("<table width=\"100%\" cellspacing=\"0\" cellpadding=\"0\" "
                               "bgcolor=\"%1\"><tr><td width=\"4\" bgcolor=\"%2\"></td>"
                               "<td style=\"padding:7px 11px;color:%3;\">%4</td></tr></table>"
                               "<p style=\"margin:0 0 8px 0;font-size:6pt;\"></p>")
                           .arg(sk.quoteBg, sk.accent, sk.sub, inner));
            continue;
        }
        // 列表
        if (ulRe().match(line).hasMatch() || olRe().match(line).hasMatch()) {
            QStringList buf;
            while (i < n && (ulRe().match(lines.at(i)).hasMatch() || olRe().match(lines.at(i)).hasMatch())) {
                buf.append(lines.at(i));
                ++i;
            }
            out.append(listBlock(buf, sk));
            continue;
        }
        // 段落
        QStringList buf;
        while (i < n && !lines.at(i).trimmed().isEmpty()) {
            QString cur = lines.at(i);
            if (fenceRe().match(cur).hasMatch() || headRe().match(cur).hasMatch()
                || hrRe().match(cur).hasMatch() || ulRe().match(cur).hasMatch()
                || olRe().match(cur).hasMatch() || quoteRe().match(cur).hasMatch()
                || cur.trimmed().startsWith('|'))
                break;
            buf.append(cur.trimmed());
            ++i;
        }
        if (buf.isEmpty() && i < n) {
            // 兜底：结构分支都不认的行（例如只有一根竖线的伪表格）强制消费，防死循环
            buf.append(lines.at(i).trimmed());
            ++i;
        }
        if (!buf.isEmpty()) {
            out.append(QString("<p style=\"margin:0 0 8px 0;font-size:12.5pt;line-height:160%;\">%1</p>")
                           .arg(inlineText(buf.join("<br>"), sk)));
        }
        if (i <= loopStart)
            i = loopStart + 1;
    }
    QString body = out.isEmpty()
                       ? QString("<p style=\"color:%1;\">（空白文档）</p>").arg(sk.sub)
                       : out.join(QString());
    return QString("<div style=\"font-size:12.5pt;color:%1;\">%2</div>").arg(sk.text, body);
}

QString renderCode(const QString &text, const QHash<QString, QString> &pal, const QString &lang)
{
    Skin sk(pal);
    return QString("<div style=\"color:%1;\">%2</div>").arg(sk.text, codeBlock(text, lang, sk));
}

} // namespace Markdown
