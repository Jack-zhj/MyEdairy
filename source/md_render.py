# -*- coding: utf-8 -*-
"""日记本 - 轻量 Markdown 渲染器。

纯标准库实现（不依赖 markdown / pygments），保证 PyInstaller 单文件打包后
在任意机器上都能用。输出的是 Qt 富文本能识别的内联样式 HTML。

支持：
  · 标题  # ~ ######（含结尾 # 清理）
  · 粗体 **x** / __x__、斜体 *x* / _x_、删除线 ~~x~~、行内 `code`
  · 围栏代码块 ```lang / ~~~lang（未标语言时自动识别 json/yaml/ini/xml/py/js/sql/shell…）
  · 有序 / 无序列表（两空格缩进可嵌套）、任务列表 - [ ] / - [x]
  · 引用 >、分割线 --- *** ___、表格 | a | b |
  · 链接 [t](url)、图片 ![alt](src)、<https://…> 自动链接

样式颜色由 pal（主题调色板）注入，跟随 10 套界面风格。
"""
import os
import re
import json
import html as _html

FENCE_RE = re.compile(r'^\s{0,3}(`{3,}|~{3,})\s*([\w+#.\-]*)\s*$')
HEAD_RE = re.compile(r'^\s{0,3}(#{1,6})\s+(.*?)\s*#*\s*$')
HR_RE = re.compile(r'^\s{0,3}([-*_])(?:\s*\1){2,}\s*$')
UL_RE = re.compile(r'^(\s*)([-*+])\s+(.*)$')
OL_RE = re.compile(r'^(\s*)(\d{1,3})[.)]\s+(.*)$')
QUOTE_RE = re.compile(r'^\s{0,3}>\s?(.*)$')
TABLE_SEP_RE = re.compile(r'^\s*\|?[\s:\-|]+\|[\s:\-|]*$')
TASK_RE = re.compile(r'^\[([ xX])\]\s*(.*)$')
INDENT_CODE_RE = re.compile(r'^(?: {4}|\t)')


# ---------------------------------------------------------------- 语言识别
# 自动识别只取文档开头一小段：
#   1) 全文正则在 70~100 万字文档上会灾难性回溯（实测 76 万字课程表卡死 5 分钟以上）；
#   2) 代码/配置的语言特征一定出现在开头，截断不影响判断；
#   3) \s 会跨越换行，和 ^...$ 组合时回溯范围暴涨，统一改成水平的 [ \t]。
DETECT_LIMIT = 8192


def _detect_head(code):
    s = (code or "")[:DETECT_LIMIT]
    return s.strip()


def detect_lang(code):
    """猜测代码 / 配置片段的语言（用于代码块左上角的标签）。"""
    s = _detect_head(code)
    if not s:
        return ""
    head = s[:1]
    if head in "{[":
        try:
            json.loads(s)
            return "json"
        except Exception:
            if re.search(r'(?m)^[ \t]*"[^"]+"[ \t]*:', s):
                return "json"
    if s.startswith("<?xml"):
        return "xml"
    if re.match(r'^<(!DOCTYPE|html|head|body|div|table)\b', s, re.I):
        return "html"
    if re.search(r'(?m)^[ \t]*\[[A-Za-z0-9_.\- ]+\][ \t]*$', s):
        return "ini"
    key_lines = re.findall(r'(?m)^[ \t]*[A-Za-z_][\w.\-]*[ \t]*:[ \t]*\S', s)
    if len(key_lines) >= 2 and not re.search(r'[;{}][ \t]*$', s, re.M):
        return "yaml"
    if re.search(r'(?m)^[ \t]*(def|class|import|from|async[ \t]+def)[ \t]+\w', s):
        return "python"
    if re.search(r'(?m)(function[ \t]+\w+[ \t]*\(|=>[ \t]*\{|const[ \t]+\w+[ \t]*=|let[ \t]+\w+[ \t]*=)', s):
        return "javascript"
    if re.search(r'(?m)^[ \t]*(#include[ \t]*<|int[ \t]+main[ \t]*\(|printf[ \t]*\()', s):
        return "c"
    if re.search(r'(?im)^[ \t]*(select|insert|update|delete|create[ \t]+table)[ \t]+', s):
        return "sql"
    if re.search(r'(?m)^[ \t]*(sudo|apt|apt-get|yum|npm|pip|git|cd|ls|grep|systemctl|docker)[ \t]', s):
        return "shell"
    if re.search(r'(?m)^[ \t]*(public|private|protected)[ \t]+\w+.*\(', s):
        return "java"
    if re.search(r'(?m)^[ \t]*(package|func)[ \t]+\w', s):
        return "go"
    if re.search(r'(?m)^[ \t]*(<\?php|use[ \t]+\w+;)', s):
        return "php"
    return ""


def looks_like_code(text):
    """整段文本是否像代码 / 配置（用于「自动识别」提示与预览方式选择）。"""
    s = _detect_head(text)
    if len(s) < 12:
        return False
    lang = detect_lang(s)
    if lang in ("json", "xml", "html", "ini"):
        return True
    if lang == "yaml" and len(re.findall(r'(?m)^[ \t]*[A-Za-z_][\w.\-]*[ \t]*:[ \t]*\S', s)) >= 3:
        return True
    if lang in ("python", "javascript", "c", "sql", "shell", "java", "go", "php"):
        return True
    return False


def markdown_score(text):
    """给文本的「Markdown 特征」打分，用于自动识别。"""
    s = text or ""
    if len(s.strip()) < 3:
        return 0, False
    score, strong = 0, False
    lines = s.split("\n")[:300]
    for ln in lines:
        # 单行过长时同样只取开头：下面的正则都是行内特征，截断不影响判断
        ln = ln[:1000]
        if FENCE_RE.match(ln):
            strong, score = True, score + 3
        elif HEAD_RE.match(ln):
            strong, score = True, score + 2
        elif HR_RE.match(ln):
            score += 1
        elif ln.strip().startswith("|") and ln.count("|") >= 3:
            strong, score = True, score + 2
        elif UL_RE.match(ln) or OL_RE.match(ln):
            score += 1
        elif QUOTE_RE.match(ln):
            score += 1
        elif re.search(r'\*\*[^*\n]+\*\*', ln) or re.search(r'`[^`\n]+`', ln):
            score += 1
        elif re.match(r'^\s*\[[^\]]+\]\([^)]+\)', ln):
            score += 1
    return score, strong


def looks_like_markdown(text):
    """自动识别：有明确 Markdown 结构（围栏/标题/表格）或特征分足够高。"""
    score, strong = markdown_score(text)
    return strong and score >= 2 or score >= 4


# ---------------------------------------------------------------- 渲染
def _mix(a, b, t):
    """按比例混合两个 #rrggbb 颜色（与主程序同算法，避免循环引用）。"""
    try:
        a = a.lstrip("#"); b = b.lstrip("#")
        ca = [int(a[i:i + 2], 16) for i in (0, 2, 4)]
        cb = [int(b[i:i + 2], 16) for i in (0, 2, 4)]
        return "#%02x%02x%02x" % tuple(
            int(round(ca[i] + (cb[i] - ca[i]) * t)) for i in range(3))
    except Exception:
        return a if isinstance(a, str) and a.startswith("#") else "#888888"


class _Skin(object):
    """把主题调色板折算成渲染用的颜色。"""

    def __init__(self, pal=None):
        pal = pal or {}
        self.text = pal.get("text", "#2b2b2b")
        self.panel = pal.get("panel", "#ffffff")
        self.sub = pal.get("sub", "#777777")
        self.accent = pal.get("accent", "#316ac5")
        self.line = pal.get("line", "#e2e2e2")
        self.code_bg = _mix(self.panel, self.text, 0.09)
        self.code_border = _mix(self.panel, self.text, 0.16)
        self.quote_bg = _mix(self.panel, self.accent, 0.07)
        self.head_bg = _mix(self.panel, self.accent, 0.10)
        self.table_head = _mix(self.panel, self.accent, 0.09)
        self.inline_bg = _mix(self.panel, self.text, 0.09)
        self.mono = "Consolas,'Courier New','Microsoft YaHei',monospace"


def _esc(s):
    return _html.escape(s, quote=False)


def _code_block(code, lang, sk):
    lang = (lang or "").strip()
    label = lang or detect_lang(code)
    head = ""
    if label:
        head = ('<p style="margin:0 0 3px 0;color:%s;font-size:8.5pt;">%s</p>'
                % (sk.sub, _esc(label.upper())))
    body = ('<pre style="margin:0;font-family:%s;font-size:9.5pt;color:%s;">%s</pre>'
            % (sk.mono, sk.text, _esc(code)))
    return ('<table width="100%%" border="1" bordercolor="%s" cellspacing="0" '
            'cellpadding="9" bgcolor="%s"><tr><td>%s%s</td></tr></table>'
            '<p style="margin:0 0 8px 0;font-size:6pt;"></p>'
            % (sk.code_border, sk.code_bg, head, body))


def _inline(s, sk):
    s = _esc(s)
    # 行内代码先占位，避免内部的 * _ 被误当强调
    stash = []

    def _grab(m):
        stash.append(m.group(1))
        return "\x00%d\x00" % (len(stash) - 1)

    s = re.sub(r'`([^`\n]+)`', _grab, s)
    # 图片
    def _img(m):
        alt, src = m.group(1), m.group(2)
        url = _local_url(src)
        if url:
            return '<img src="%s" alt="%s">' % (url, alt)
        return '<span style="color:%s;">［图片：%s］</span>' % (sk.sub, alt or src)

    s = re.sub(r'!\[([^\]]*)\]\(([^)\s]+)(?:\s+&quot;[^&]*&quot;)?\)', _img, s)
    # 链接
    s = re.sub(r'\[([^\]]+)\]\(([^)\s]+)(?:\s+&quot;[^&]*&quot;)?\)',
               lambda m: '<a href="%s">%s</a>' % (m.group(2), m.group(1)), s)
    # <https://…>
    s = re.sub(r'&lt;(https?://[^\s&]+)&gt;',
               lambda m: '<a href="%s">%s</a>' % (m.group(1), m.group(1)), s)
    # 强调
    s = re.sub(r'\*\*([^*\n]+)\*\*', r'<b>\1</b>', s)
    s = re.sub(r'__([^_\n]+)__', r'<b>\1</b>', s)
    s = re.sub(r'(?<!\*)\*([^*\n]+)\*(?!\*)', r'<i>\1</i>', s)
    s = re.sub(r'(?<![\w_])_([^_\n]+)_(?![\w_])', r'<i>\1</i>', s)
    s = re.sub(r'~~([^~\n]+)~~', r'<s>\1</s>', s)
    # 复原行内代码
    for i, code in enumerate(stash):
        s = s.replace("\x00%d\x00" % i,
                      '<span style="font-family:%s;background-color:%s;">%s</span>'
                      % (sk.mono, sk.inline_bg, _esc(code)))
    return s


def _local_url(src):
    """把 Markdown 里的图片/链接地址解析成 Qt 能加载的 URL。

    正文里的图片存的是相对路径（图片/xxx.png），必须按数据目录解析，
    否则预览时找不到文件，只能显示一个空白框。
    """
    if src.startswith(("http://", "https://", "data:")):
        return src
    try:
        import image_support
        p = image_support.resolve_path(src)
        if p:
            return "file:///" + p.replace("\\", "/")
    except Exception:
        pass
    try:
        if os.path.exists(src):
            return "file:///" + os.path.abspath(src).replace("\\", "/")
    except Exception:
        pass
    return ""


def _table(rows, sk):
    if not rows:
        return ""
    ncol = max(len(r) for r in rows)
    out = ['<table width="100%%" border="1" cellspacing="0" cellpadding="6" '
           'bordercolor="%s">' % sk.code_border]
    for idx, row in enumerate(rows):
        cells = row + [""] * (ncol - len(row))
        bg = ' bgcolor="%s"' % sk.table_head if idx == 0 else ""
        out.append("<tr%s>" % bg)
        for c in cells:
            style = ' style="font-weight:600;"' if idx == 0 else ""
            out.append('<td%s>%s</td>' % (style, _inline(c.strip(), sk)))
        out.append("</tr>")
    out.append("</table>")
    return "".join(out)


def _split_row(line):
    s = line.strip()
    if s.startswith("|"):
        s = s[1:]
    if s.endswith("|"):
        s = s[:-1]
    return [c for c in s.split("|")]


def _list_block(lines, sk):
    """把一段连续列表行渲染成缩进段落。

    不用 <ul>/<ol>：Qt 富文本对「嵌套列表后继续同级项」的缩进处理不稳定，
    后面的同级项会跟着缩进。这里改为手动画项目符号 + 左外边距，缩进永远可控。
    """
    items = []
    for line in lines:
        m_ul = UL_RE.match(line)
        m_ol = OL_RE.match(line)
        m = m_ul or m_ol
        if not m:
            continue
        indent = len(m.group(1).replace("\t", "  "))
        body = m.group(3)
        num = m.group(2) if m_ol else ""
        task = TASK_RE.match(body)
        if task:
            body = ("☑ " if task.group(1).lower() == "x" else "☐ ") + task.group(2)
        items.append({"indent": indent, "ol": bool(m_ol), "num": num, "body": body})
    if not items:
        return ""
    level_of = sorted({it["indent"] for it in items})
    out = []
    for it in items:
        level = level_of.index(it["indent"])
        pad = 6 + level * 20
        if it["ol"]:
            mark = "%s." % (it["num"] or "1")
        else:
            mark = ("•", "◦", "▪")[min(level, 2)]
        out.append('<p style="margin:2px 0 2px %dpx;font-size:12.5pt;line-height:150%%;">'
                   '<span style="color:%s;">%s</span>　%s</p>'
                   % (pad, sk.accent, mark, _inline(it["body"], sk)))
    return "".join(out)


def render_markdown(src, pal=None):
    """Markdown 文本 → Qt 富文本 HTML。"""
    sk = _Skin(pal)
    text = (src or "").replace("\r\n", "\n").replace("\r", "\n")
    lines = text.split("\n")
    out = []
    i, n = 0, len(lines)
    while i < n:
        _loop_start = i          # 死循环保险：任何分支都不得让 i 原地不动
        line = lines[i]
        # 空行
        if not line.strip():
            i += 1
            continue
        # 围栏代码块
        m = FENCE_RE.match(line)
        if m:
            fence_char, lang = m.group(1)[0], m.group(2)
            buf = []
            i += 1
            close_re = re.compile(r'^\s{0,3}%s{3,}\s*$' % re.escape(fence_char))
            while i < n and not close_re.match(lines[i]):
                buf.append(lines[i])
                i += 1
            i += 1
            out.append(_code_block("\n".join(buf), lang, sk))
            continue
        # 四空格 / 制表符缩进代码块（前面必须是空行，避免误吃列表续行）
        if INDENT_CODE_RE.match(line) and (i == 0 or not lines[i - 1].strip()):
            buf = []
            while i < n and (INDENT_CODE_RE.match(lines[i]) or not lines[i].strip()):
                cur_line = lines[i]
                if cur_line.startswith("    "):
                    cur_line = cur_line[4:]
                else:
                    cur_line = cur_line.lstrip("\t")
                buf.append(cur_line)
                i += 1
            while buf and not buf[-1].strip():
                buf.pop()
            out.append(_code_block("\n".join(buf), "", sk))
            continue
        # 标题
        m = HEAD_RE.match(line)
        if m:
            level = len(m.group(1))
            size = {1: "21pt", 2: "18pt", 3: "15.5pt", 4: "13.5pt",
                    5: "12.5pt", 6: "12pt"}[level]
            top = "14px" if level <= 2 else "10px"
            out.append('<p style="margin:%s 0 6px 0;font-size:%s;font-weight:700;'
                       'color:%s;">%s</p>'
                       % (top, size, sk.text, _inline(m.group(2), sk)))
            i += 1
            continue
        # 分割线
        if HR_RE.match(line):
            out.append('<hr style="margin:12px 0;">')
            i += 1
            continue
        # 表格
        if line.strip().startswith("|") and line.count("|") >= 2 and i + 1 < n \
                and TABLE_SEP_RE.match(lines[i + 1]) and "-" in lines[i + 1]:
            rows = [_split_row(line)]
            i += 2
            while i < n and lines[i].strip().startswith("|"):
                rows.append(_split_row(lines[i]))
                i += 1
            out.append(_table(rows, sk))
            continue
        # 引用
        if QUOTE_RE.match(line):
            buf = []
            while i < n and QUOTE_RE.match(lines[i]):
                buf.append(QUOTE_RE.match(lines[i]).group(1))
                i += 1
            inner = "<br>".join(_inline(x, sk) for x in buf)
            out.append('<table width="100%%" cellspacing="0" cellpadding="0" '
                       'bgcolor="%s"><tr><td width="4" bgcolor="%s"></td>'
                       '<td style="padding:7px 11px;color:%s;">%s</td></tr></table>'
                       '<p style="margin:0 0 8px 0;font-size:6pt;"></p>'
                       % (sk.quote_bg, sk.accent, sk.sub, inner))
            continue
        # 列表
        if UL_RE.match(line) or OL_RE.match(line):
            buf = []
            while i < n and (UL_RE.match(lines[i]) or OL_RE.match(lines[i])):
                buf.append(lines[i])
                i += 1
            out.append(_list_block(buf, sk))
            continue
        # 段落（连续非空行合并，行内换行用 <br>）
        buf = []
        while i < n and lines[i].strip() and not (
                FENCE_RE.match(lines[i]) or HEAD_RE.match(lines[i])
                or HR_RE.match(lines[i]) or UL_RE.match(lines[i])
                or OL_RE.match(lines[i]) or QUOTE_RE.match(lines[i])
                or lines[i].strip().startswith("|")):
            buf.append(lines[i].strip())
            i += 1
        if not buf and i < n:
            # 兜底：当前行无法被上面任何一个结构分支消费时（最典型的是
            # 「| 只有一根竖线」这类不构成合法表格的行：表格分支要求下一行
            # 是 --- 分隔行，而段落循环又排除了以 | 开头的行），必须强制
            # 消费这一行并推进 i，否则会陷入无限循环，预览/打印直接卡死。
            buf = [lines[i].strip()]
            i += 1
        if buf:
            out.append('<p style="margin:0 0 8px 0;font-size:12.5pt;line-height:160%%;">%s</p>'
                       % _inline("<br>".join(buf), sk))
        # 死循环保险：若本轮 i 没有前进（理论上不该发生），强制推进一行，
        # 保证 render_markdown 对任何输入都在有限时间内返回。
        if i <= _loop_start:
            i = _loop_start + 1
    body = "".join(out) if out else ('<p style="color:%s;">（空白文档）</p>' % sk.sub)
    return ('<div style="font-size:12.5pt;color:%s;">%s</div>' % (sk.text, body))


def render_code(text, pal=None, lang=""):
    """把整段代码 / 配置渲染为带底色的代码块（自动识别语言）。"""
    sk = _Skin(pal)
    return ('<div style="color:%s;">%s</div>'
            % (sk.text, _code_block(text or "", lang, sk)))
