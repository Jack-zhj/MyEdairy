#include "theme.h"

#include <QColor>
#include <algorithm>
#include <QRegularExpression>

namespace {

struct Base {
    const char *key;
    const char *label;
    const char *bg, *root, *panel, *text, *accent;
    const char *titleA, *titleB, *navA, *navB;
};

const Base kThemes[] = {
    {"classic", "经典蓝（eDiary）", "#dbe7f2", "#f5f9fd", "#ffffff", "#1b3a52", "#316ac5", "#4f93c4", "#2b6c98", "#3b88b4", "#22648c"},
    {"midnight", "雾霭蓝", "#e6e9f6", "#f7f8fd", "#ffffff", "#303a55", "#5a6fb8", "#9aa7dd", "#6574b4", "#8b98ce", "#5d6da8"},
    {"ink", "薄荷绿", "#ddf0e7", "#f5fbf8", "#ffffff", "#23403a", "#279570", "#4dbc97", "#2b9c78", "#3eb18c", "#248d6f"},
    {"sunrise", "奶霜白", "#f4eee4", "#fcfaf5", "#fffefb", "#46403a", "#a8834f", "#d3b795", "#ab8d68", "#c1a37e", "#9b8060"},
    {"bamboo", "竹青绿", "#e4eddc", "#f8fbf3", "#ffffff", "#2f3f2c", "#57894f", "#8fbc83", "#5f8a53", "#74a369", "#527c48"},
    {"lilac", "藕荷紫", "#eae4f4", "#faf8fe", "#ffffff", "#3c3350", "#7a5ea8", "#b39ad9", "#8268ab", "#9a7fbb", "#775f97"},
    {"rose", "樱花粉", "#f8e6ea", "#fdf8f9", "#ffffff", "#4a2f33", "#c05c76", "#e7a6b7", "#bd6279", "#d1849a", "#b05a70"},
    {"graphite", "云雾灰", "#e9ebef", "#f7f8fa", "#ffffff", "#2f353c", "#5b7183", "#a3b3c1", "#6d8292", "#8b9cae", "#617585"},
    {"teal", "海盐青", "#dceef2", "#f5fbfc", "#ffffff", "#1e3a3f", "#2f8f9d", "#74c4d0", "#348a96", "#4ea7b4", "#2c7d8a"},
    {"coffee", "杏暖橙", "#f9e8d6", "#fdf8f1", "#fffefb", "#4a3a2b", "#cc7f37", "#f0bc88", "#c98644", "#dfa166", "#b87f45"},
};

QString mixColor(const QString &c1, const QString &c2, double t)
{
    QColor a(c1), b(c2);
    auto mixCh = [&](int x, int y) {
        double v = x + (y - x) * t;
        int iv = (int)(v < 0 ? v - 0.5 : v + 0.5);
        return qBound(0, iv, 255);
    };
    QColor out(mixCh(a.red(), b.red()), mixCh(a.green(), b.green()), mixCh(a.blue(), b.blue()));
    return out.name(QColor::HexRgb);
}

const char *kStyleTemplate = R"QSS(
/* ================= 主题化 QSS（颜色由占位符注入） ================= */
QWidget{font-family:'Microsoft YaHei UI','Microsoft YaHei',sans-serif;font-size:13px;font-weight:400;color:$text;}
QMainWindow{background:$app;}
QDialog{background:$root;}
QMessageBox{background:$panel;}
QMessageBox QLabel{color:$text;}
QPushButton{background:$panel;color:$text;border:1px solid $btnLine;border-radius:6px;
    padding:5px 14px;font-weight:500;}
QPushButton:hover{background:$hover;border-color:$focus;}
QPushButton:pressed{background:$selBg;}
QPushButton:disabled{color:$disabled;background:$soft;border-color:$lineSoft;}
QLineEdit{background:$panel;color:$text;border:1px solid $line;border-radius:6px;
    padding:6px 10px;selection-background-color:$accent;selection-color:$on;}
QLineEdit:focus{border-color:$focus;}
QTextEdit{background:$panel;color:$text;selection-background-color:$accent;selection-color:$on;}
QComboBox{background:$panel;color:$text;border:1px solid $line;border-radius:6px;padding:4px 10px;}
QComboBox:hover{border-color:$focus;}
QComboBox::drop-down{border:none;width:20px;}
QComboBox QAbstractItemView{background:$panel;color:$text;border:1px solid $line;
    selection-background-color:$accent;selection-color:$on;outline:none;}
QAbstractItemView{background:$panel;color:$text;selection-background-color:$accent;
    selection-color:$on;}
QTabWidget::pane{border:1px solid $line;background:$panel;border-radius:6px;}
QTabBar::tab{background:transparent;color:$sub;border:none;border-bottom:2px solid transparent;
    padding:7px 16px;margin-right:2px;}
QTabBar::tab:selected{color:$link;border-bottom-color:$accent;font-weight:600;}
QToolTip{background:$panel;color:$text;border:1px solid $line;padding:4px 8px;border-radius:4px;}
QLineEdit#renameInput{font-size:13px;padding:7px 10px;background:$panel;color:$text;
    border:1px solid $line;border-radius:6px;
    selection-background-color:$accent;selection-color:$on;}
QLineEdit#renameInput:focus{border-color:$focus;}
QPushButton#primary{background:$accent;color:$on;border:1px solid $accent;border-radius:6px;
    padding:6px 18px;font-weight:600;}
QPushButton#primary:hover{background:$link;border-color:$link;}
QInputDialog{background:$panel;}
QInputDialog QLabel{color:$text;}
QScrollArea{background:transparent;border:none;}
QScrollArea > QWidget > QWidget{background:transparent;}
#root{background:$root;border:1px solid $rootLine;}

/* 自绘标题栏 */
#titleBar{background:qlineargradient(x1:0,y1:0,x2:1,y2:0,stop:0 $titleA,stop:1 $titleB);}
#titleText{color:$titleFg;font-size:12px;font-weight:600;}
QPushButton#winBtn{border:none;background:transparent;color:$winFg;font-size:14px;padding:0px;
    min-width:34px;max-width:34px;min-height:24px;border-radius:4px;}
QPushButton#winBtn:hover{background:rgba(255,255,255,0.20);color:$titleFg;}
QPushButton#winClose{border:none;background:transparent;color:$winFg;font-size:12px;padding:0px;
    min-width:34px;max-width:34px;min-height:24px;border-radius:4px;}
QPushButton#winClose:hover{background:#c0392b;color:#ffffff;}

/* 菜单栏 */
#menuBar{background:$bar;border-bottom:1px solid $lineSoft;}
QPushButton#menuBtn{border:none;background:transparent;color:$strong;font-size:12px;
    padding:4px 11px;border-radius:5px;}
QPushButton#menuBtn:hover{background:$hoverSoft;}
QPushButton#menuBtn:pressed{background:$selBg;}
QPushButton#menuBtn::menu-indicator{image:none;width:0;}
#menuHint{font-size:11px;color:$sub;}
QMenu{background:$panel;border:1px solid $btnLine;padding:5px 0;border-radius:6px;}
QMenu::item{padding:6px 26px 6px 22px;color:$strong;border-radius:4px;}
QMenu::item:selected{background:$accent;color:$on;}
QMenu::item:disabled{color:$disabled;}
QMenu::separator{height:1px;background:$lineSoft;margin:5px 10px;}

/* 左侧图标导航 */
#iconBar{background:qlineargradient(x1:0,y1:0,x2:0,y2:1,stop:0 $navA,stop:1 $navB);}
QPushButton#navItem{border:none;background:transparent;color:$navFg;font-size:11px;
    padding:6px 0;border-radius:10px;}
QPushButton#navItem:hover{background:rgba(255,255,255,0.14);color:$titleFg;}
QPushButton#navItem:checked{background:rgba(255,255,255,0.24);color:$titleFg;font-weight:600;}

/* 左侧面板与可拖拽分隔条 */
#sidebar{background:$soft;border-right:1px solid $line2;}
QSplitter#sideSplitter{background:transparent;}
QSplitter#sideSplitter::handle{background:$lineSoft;width:5px;margin:10px 0;border-radius:2px;}
QSplitter#sideSplitter::handle:hover{background:$focus;}
QPushButton#sideToggle{border:1px solid transparent;background:transparent;color:$link;font-size:14px;
    min-width:22px;max-width:22px;min-height:20px;max-height:20px;border-radius:4px;padding:0;}
QPushButton#sideToggle:hover{background:$hover;border-color:$focus;}
QTreeWidget#dirPickerTree{background:$panel;border:1px solid $line2;border-radius:6px;color:$text;padding:4px;}
QTreeWidget#dirPickerTree::item{padding:4px 2px;border-radius:4px;}
QTreeWidget#dirPickerTree::item:selected{background:$accent;color:$on;}
QTreeWidget#dirPickerTree::item:disabled{color:$disabled;}
#calLabel{font-size:12px;font-weight:600;color:$strong;}
QPushButton#nav{border:1px solid $line;background:$panel;color:$link;font-size:12px;padding:0px;
    border-radius:5px;min-width:22px;max-width:22px;min-height:20px;max-height:20px;}
QPushButton#nav:hover{background:$hover;border-color:$focus;}
QLabel#wd{background:transparent;border:none;color:$sub2;font-size:9px;
    qproperty-alignment:AlignCenter;padding:1px 0;}
#calHead{background:transparent;}
#calPanel{background:$panel;border:1px solid $line2;border-radius:8px;}
QPushButton#calToday{border:1px solid $line;background:$panel;color:$link;font-size:11px;
    border-radius:5px;min-width:30px;max-height:20px;padding:0 5px;}
QPushButton#calToday:hover{background:$hover;border-color:$focus;}
QPushButton#day{border:1px solid transparent;background:transparent;color:$text;font-size:11px;border-radius:4px;}
QPushButton#day:hover{background:$hoverSoft;}
QPushButton#day[today="true"]{color:$today;font-weight:700;border:1px solid $today;}
QPushButton#day[marked="true"][selected="false"]{color:$danger;font-weight:700;}
QPushButton#day[selected="true"]{background:$accent;color:$on;font-weight:700;border:1px solid $accent;}
QPushButton#dayOther{border:none;background:transparent;color:$disabled;font-size:10px;border-radius:4px;}
QPushButton#dayOther:hover{background:$hoverSoft;color:$sub;}
#listHead{font-size:11px;color:$sub2;font-weight:600;}
QLineEdit#search{padding:6px 10px;border:1px solid $line;border-radius:6px;background:$panel;
    color:$text;}
QLineEdit#search:focus{border-color:$focus;}

/* 树形目录 */
QTreeWidget#diaryTree,QTreeWidget#docTree{background:$panel;border:1px solid $line2;
    border-radius:8px;color:$text;padding:3px;}
QTreeWidget#diaryTree::item,QTreeWidget#docTree::item{padding:4px 2px;border-radius:4px;}
QTreeWidget#diaryTree::item:selected,QTreeWidget#docTree::item:selected{background:$accent;color:$on;}
QTreeWidget#diaryTree::item:hover,QTreeWidget#docTree::item:hover{background:$hoverSoft;}

/* 编辑器工具栏与控件 */
#editorToolbar{background:transparent;border:none;}
#dateTitle{font-size:15px;font-weight:600;color:$strong;}
#dateWeek{font-size:12px;color:$sub;}
#saveState{font-size:11px;color:$sub;}
QPushButton#tool{border:1px solid $line;background:$panel;border-radius:6px;
    padding:5px 12px;color:$link;font-size:12px;}
QPushButton#tool:hover{background:$hover;border-color:$focus;}
QPushButton#toolDanger{border:1px solid $line;background:$panel;border-radius:6px;
    padding:5px 12px;color:$link;font-size:12px;}
QPushButton#toolDanger:hover{background:$dangerBg;border-color:$dangerLine;color:$danger;}
QPushButton#iconBtn{border:1px solid transparent;background:transparent;color:$sub2;
    font-size:13px;min-width:28px;max-width:28px;min-height:24px;border-radius:6px;}
QPushButton#iconBtn:hover{background:$hover;color:$link;}
QPushButton#modeBtn{border:1px solid $line;background:$panel;border-radius:6px;
    color:$link;font-size:12px;padding:5px 13px;font-weight:500;}
QPushButton#modeBtn:checked{background:$selBg;border-color:$focus;color:$strong;font-weight:600;}
QPushButton#modeBtn:hover{border-color:$focus;background:$hover;}
#fieldLabel{font-size:11px;color:$sub2;}
#fmtBar{background:$soft;border:1px solid $lineSoft;border-radius:8px;}
QPushButton#fmtBtnBold,QPushButton#fmtBtnItalic,QPushButton#fmtBtnUnderline,
QPushButton#fmtColor,QPushButton#fmtBg,QPushButton#fmtBrush,QPushButton#fmtClear,
QPushButton#fmtMd,QPushButton#fmtCode,QPushButton#fmtImg,QPushButton#fmtTable,
QPushButton#fmtTableProps,QPushButton#fmtMdCode{
    border:1px solid transparent;background:transparent;color:$text;border-radius:5px;
    min-width:26px;min-height:24px;font-size:12px;padding:1px 5px;}
QPushButton#fmtBtnBold{font-weight:700;font-size:13px;}
QPushButton#fmtBtnItalic{font-style:italic;font-size:13px;}
QPushButton#fmtBtnUnderline{text-decoration:underline;font-size:13px;}
QPushButton#fmtColor{color:$danger;font-weight:700;font-size:14px;}
QPushButton#fmtBg{color:$link;font-size:14px;}
QPushButton#fmtBrush{font-size:13px;}
QPushButton#fmtClear{font-size:11px;color:$text;}
QPushButton#fmtMd{font-size:11px;font-weight:600;padding:1px 8px;}
QPushButton#fmtCode{font-size:11px;color:$text;padding:1px 8px;}
QPushButton#fmtImg{font-size:11px;color:$link;padding:1px 8px;}
QPushButton#fmtTable{font-size:11px;color:$link;padding:1px 8px;}
QPushButton#fmtTableProps{font-size:11px;color:$link;padding:1px 8px;}
QPushButton#fmtMdCode{font-size:11px;color:$link;padding:1px 8px;}
QPushButton#fmtBtnBold:hover,QPushButton#fmtBtnItalic:hover,QPushButton#fmtBtnUnderline:hover,
QPushButton#fmtColor:hover,QPushButton#fmtBg:hover,QPushButton#fmtBrush:hover,QPushButton#fmtClear:hover,
QPushButton#fmtMd:hover,QPushButton#fmtCode:hover,QPushButton#fmtImg:hover,
QPushButton#fmtTable:hover,QPushButton#fmtTableProps:hover,QPushButton#fmtMdCode:hover{background:$hoverSoft;}
QPushButton#fmtBtnBold:disabled,QPushButton#fmtBtnItalic:disabled,QPushButton#fmtBtnUnderline:disabled,
QPushButton#fmtColor:disabled,QPushButton#fmtBg:disabled,QPushButton#fmtBrush:disabled,QPushButton#fmtClear:disabled,
QPushButton#fmtMd:disabled,QPushButton#fmtCode:disabled,QPushButton#fmtImg:disabled,QPushButton#fmtTable:disabled,
QPushButton#fmtTableProps:disabled,QPushButton#fmtMdCode:disabled{
    color:$sub;background:transparent;}
QPushButton#fmtBtnBold:checked,QPushButton#fmtBtnItalic:checked,
QPushButton#fmtBtnUnderline:checked,QPushButton#fmtBrush:checked,
QPushButton#fmtMd:checked{background:$accent;color:$on;border-color:$accent;}
QComboBox#fmtCombo{border:1px solid $line;border-radius:5px;background:$panel;color:$text;
    padding:2px 6px;min-width:50px;}
QLineEdit#title{border:none;border-bottom:1px solid $line2;background:transparent;
    font-size:20px;font-weight:600;padding:2px 0 8px;color:$strong;}
QLineEdit#title:focus{border-bottom-color:$focus;}
QLineEdit#tags{border:none;border-bottom:1px dashed $line2;background:transparent;
    font-size:12px;padding:4px 0;color:$text;}
QLineEdit#tags:focus{border-bottom-color:$focus;}
QTextEdit#content{border:none;background:transparent;font-size:14px;
    color:$text;selection-background-color:$accent;selection-color:$on;}
#footer{font-size:11px;color:$sub;}
#hint{font-size:11px;color:$sub;}
#emptyTip{font-size:12px;color:$sub;qproperty-alignment:AlignCenter;}
QScrollBar:vertical{width:10px;background:transparent;margin:2px;}
QScrollBar::handle:vertical{background:$line2;border-radius:4px;min-height:28px;}
QScrollBar::handle:vertical:hover{background:$line;}
QScrollBar::add-line:vertical,QScrollBar::sub-line:vertical{height:0;}
QScrollBar:horizontal{height:10px;background:transparent;margin:2px;}
QScrollBar::handle:horizontal{background:$line2;border-radius:4px;min-width:28px;}
QScrollBar::add-line:horizontal,QScrollBar::sub-line:horizontal{width:0;}

/* 对话框 / 弹窗通用 */
QLabel#dlgTitle{font-size:15px;font-weight:600;color:$strong;}
QLabel#dlgHint{font-size:11px;color:$sub;}
QLineEdit#pwInput{border:1px solid $line;border-radius:6px;background:$panel;color:$text;
    padding:8px 10px;font-size:13px;}
QLineEdit#pwInput:focus{border-color:$focus;}
QPushButton#dlgPrimary{background:$accent;color:$on;border:none;border-radius:6px;
    padding:8px 22px;font-size:13px;font-weight:600;}
QPushButton#dlgPrimary:hover{background:$focus;}
QPushButton#dlgPrimary:disabled{background:$line2;color:$disabled;}
QPushButton#dlgGhost{background:$panel;border:1px solid $btnLine;border-radius:6px;
    color:$link;padding:8px 22px;font-size:13px;}
QPushButton#dlgGhost:hover{background:$hover;border-color:$focus;}
QPushButton#pwEye{border:none;background:transparent;color:$sub;font-size:13px;padding:0 4px;}
QPushButton#pwEye:hover{color:$link;}
QCheckBox{color:$text;}
QProgressBar{border:1px solid $line;border-radius:5px;background:$panel;text-align:center;
    color:$text;height:12px;}
QProgressBar::chunk{background:$accent;border-radius:4px;}
#moduleNav{background:$bar;border-radius:6px;padding:2px;}
QPushButton#moduleBtn{border:none;background:transparent;color:$sub2;border-radius:5px;
    padding:6px 12px;font-size:12px;text-align:left;}
QPushButton#moduleBtn:checked{background:$panel;color:$link;font-weight:600;}
QPushButton#moduleBtn:hover{color:$link;}
QPushButton#miniTool{border:1px solid $line;background:$panel;border-radius:5px;
    color:$link;font-size:11px;padding:3px 8px;font-weight:500;}
QPushButton#miniTool:hover{background:$hover;border-color:$focus;}

/* 首页 / 搜索 / 设置 */
#overview{background:$root;}
#editorBody{background:$panel;border:1px solid $line2;border-radius:10px;}
#ovTitle{font-size:20px;font-weight:600;color:$strong;}
#ovDate{font-size:12px;color:$sub;}
#ovCard{background:$ovCard;border:1px solid $line;border-radius:10px;}
#ovNum{font-size:24px;font-weight:700;color:$link;}
#ovCap{font-size:11px;color:$sub;}
QPushButton#ovPrimary{background:$ovPrimary;border:none;border-radius:7px;color:$on;
    padding:8px 18px;font-size:13px;font-weight:600;}
QPushButton#ovPrimary:hover{background:$focus;}
QPushButton#ovGhost{background:$panel;border:1px solid $line;border-radius:7px;
    color:$link;padding:8px 18px;font-size:13px;font-weight:500;}
QPushButton#ovGhost:hover{background:$hover;border-color:$focus;}
#ovSub{font-size:13px;font-weight:600;color:$strong;}
QPushButton#link{border:none;background:transparent;color:$link;font-size:12px;
    padding:3px 8px;border-radius:5px;font-weight:500;}
QPushButton#link:hover{background:$hover;color:$accent;}
QListWidget{background:$panel;border:1px solid $line2;color:$text;border-radius:8px;}
QListWidget#ovRecent{border:1px solid $line2;background:$panel;border-radius:8px;padding:2px;}
QListWidget#ovRecent::item{padding:8px 8px;border-bottom:1px solid $ovRecentLine;color:$text;}
QListWidget#ovRecent::item:hover{background:$hover;}
QListWidget#ovRecent::item:selected{background:$accent;color:$on;}
)QSS";

const char *kMsgBoxStyle = R"QSS(
QMessageBox{font-family:'Microsoft YaHei UI','Microsoft YaHei';font-size:13px;}
QMessageBox QLabel{font-family:'Microsoft YaHei UI','Microsoft YaHei';font-size:13px;font-weight:400;}
QMessageBox QPushButton{font-family:'Microsoft YaHei UI','Microsoft YaHei';font-size:13px;
    min-width:78px;min-height:24px;padding:5px 14px;}
)QSS";

const char *kCalendarStyle = R"QSS(
QLabel#calLabel{font-size:12px;}
QPushButton#calToday{font-size:11px;min-height:18px;max-height:22px;padding:0 5px;}
QPushButton#nav{font-size:12px;min-height:18px;max-height:22px;}
QLabel#wd{font-size:9px;padding:1px 0;}
QPushButton#day,QPushButton#dayOther{font-size:11px;padding:0px;border-radius:4px;}
QPushButton#dayBlank{border:none;background:transparent;}
)QSS";

// 以 13px 为基准，按比例缩放全部 font-size，保留模板中的字号层次
QString scaleFontSizes(const QString &css, int basePx)
{
    const double factor = qBound(11, basePx, 20) / 13.0;
    QString out;
    out.reserve(css.size() + 64);
    static const QRegularExpression re(QStringLiteral("font-size:(\\d+)px"));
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

const Base *findBase(const QString &key)
{
    for (const Base &b : kThemes) {
        if (key == QLatin1String(b.key))
            return &b;
    }
    return nullptr;
}

} // namespace

namespace Theme {

QList<QPair<QString, QString>> list()
{
    QList<QPair<QString, QString>> out;
    for (const Base &b : kThemes)
        out.append(qMakePair(QString::fromUtf8(b.key), QString::fromUtf8(b.label)));
    return out;
}

bool exists(const QString &key)
{
    return findBase(key) != nullptr;
}

QString label(const QString &key)
{
    const Base *b = findBase(key);
    return b ? QString::fromUtf8(b->label) : QString::fromUtf8(kThemes[0].label);
}

QHash<QString, QString> palette(const QString &key)
{
    const Base *b = findBase(key);
    if (!b) b = &kThemes[0];
    const QString bg = b->bg, root = b->root, panel = b->panel, text = b->text,
                  accent = b->accent, titleA = b->titleA, titleB = b->titleB,
                  navA = b->navA, navB = b->navB;
    const QString danger = QStringLiteral("#c0392b");
    const QString today = QStringLiteral("#c02020");

    QHash<QString, QString> p;
    p["app"] = bg; p["root"] = root; p["panel"] = panel; p["text"] = text; p["accent"] = accent;
    p["titleA"] = titleA; p["titleB"] = titleB; p["navA"] = navA; p["navB"] = navB;
    p["rootLine"] = mixColor(root, text, 0.30);
    p["strong"] = mixColor(text, "#000000", 0.18);
    p["sub"] = mixColor(text, panel, 0.34);
    p["sub2"] = mixColor(text, panel, 0.22);
    p["line"] = mixColor(panel, text, 0.22);
    p["line2"] = mixColor(panel, text, 0.14);
    p["lineSoft"] = mixColor(panel, text, 0.09);
    p["focus"] = mixColor(accent, "#ffffff", 0.18);
    p["link"] = mixColor(accent, "#000000", 0.22);
    p["hover"] = mixColor(panel, accent, 0.09);
    p["hoverSoft"] = mixColor(panel, accent, 0.16);
    p["selBg"] = mixColor(panel, accent, 0.22);
    p["bar"] = mixColor(panel, accent, 0.06);
    p["soft"] = mixColor(panel, accent, 0.04);
    p["toolbar"] = mixColor(panel, accent, 0.03);
    p["btnLine"] = mixColor(panel, text, 0.32);
    p["disabled"] = mixColor(text, panel, 0.40);
    p["scrollBg"] = mixColor(panel, accent, 0.05);
    p["ovCard"] = mixColor(panel, accent, 0.05);
    p["ovPrimary"] = mixColor(accent, "#000000", 0.12);
    p["ovRecentLine"] = mixColor(panel, accent, 0.07);
    p["danger"] = danger;
    p["dangerBg"] = mixColor(panel, danger, 0.10);
    p["dangerLine"] = mixColor(panel, danger, 0.45);
    p["today"] = today;
    p["on"] = "#ffffff";
    p["titleFg"] = "#ffffff";
    p["winFg"] = mixColor("#ffffff", titleB, 0.12);
    p["navFg"] = mixColor("#ffffff", navB, 0.14);
    return p;
}

QString buildStyle(const QString &key, int baseFontPx)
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

} // namespace Theme
