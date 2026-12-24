#include "widgets.h"
#include "images.h"

#include <QAction>
#include <QApplication>
#include <QBuffer>
#include <QClipboard>
#include <QContextMenuEvent>
#include <QDir>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QInputMethodEvent>
#include <QKeyEvent>
#include <QImageReader>
#include <QMenu>
#include <QMessageBox>
#include <QMimeData>
#include <QMouseEvent>
#include <QStandardPaths>
#include <QStyle>
#include <QTextImageFormat>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>

QPushButton *makeButton(const QString &text, const QString &objectName,
                        const QString &tip, QWidget *parent)
{
    auto *b = new QPushButton(text, parent);
    if (!objectName.isEmpty())
        b->setObjectName(objectName);
    if (!tip.isEmpty())
        b->setToolTip(tip);
    b->setFocusPolicy(Qt::NoFocus);       // 点击按钮不抢走编辑器焦点，避免光标/选区跳动
    b->setCursor(Qt::PointingHandCursor);
    return b;
}

// ---------------------------------------------------------------- TitleBar

TitleBar::TitleBar(QWidget *window, const QString &title)
    : QWidget(window), m_window(window)
{
    setObjectName("titleBar");
    setAttribute(Qt::WA_StyledBackground, true);   // 自定义 QWidget 子类需显式开启，QSS 渐变才会绘制
    setFixedHeight(34);
    auto *lay = new QHBoxLayout(this);
    lay->setContentsMargins(10, 0, 4, 0);
    lay->setSpacing(4);

    m_label = new QLabel(title, this);
    m_label->setObjectName("titleText");
    lay->addWidget(m_label, 1);

    auto *minBtn = makeButton(QStringLiteral("—"), "winBtn", QStringLiteral("最小化"), this);
    auto *maxBtn = makeButton(QStringLiteral("□"), "winBtn", QStringLiteral("最大化 / 还原"), this);
    auto *closeBtn = makeButton(QStringLiteral("✕"), "winClose", QStringLiteral("关闭"), this);
    lay->addWidget(minBtn);
    lay->addWidget(maxBtn);
    lay->addWidget(closeBtn);
    connect(minBtn, &QPushButton::clicked, this, [this]() { m_window->showMinimized(); });
    connect(maxBtn, &QPushButton::clicked, this, [this]() {
        if (m_window->isMaximized()) m_window->showNormal();
        else m_window->showMaximized();
    });
    connect(closeBtn, &QPushButton::clicked, this, [this]() { m_window->close(); });
}

void TitleBar::setTitle(const QString &text)
{
    if (m_label) m_label->setText(text);
}

void TitleBar::mousePressEvent(QMouseEvent *ev)
{
    if (ev->button() == Qt::LeftButton) {
        m_dragging = true;
        m_dragOffset = ev->globalPos() - m_window->frameGeometry().topLeft();
    }
    QWidget::mousePressEvent(ev);
}

void TitleBar::mouseMoveEvent(QMouseEvent *ev)
{
    if (m_dragging && (ev->buttons() & Qt::LeftButton) && !m_window->isMaximized() && !m_window->isFullScreen()) {
        m_window->move(ev->globalPos() - m_dragOffset);
    }
    QWidget::mouseMoveEvent(ev);
}

void TitleBar::mouseReleaseEvent(QMouseEvent *ev)
{
    m_dragging = false;
    QWidget::mouseReleaseEvent(ev);
}

void TitleBar::mouseDoubleClickEvent(QMouseEvent *ev)
{
    if (ev->button() == Qt::LeftButton) {
        if (m_window->isMaximized()) m_window->showNormal();
        else m_window->showMaximized();
    }
    QWidget::mouseDoubleClickEvent(ev);
}

// ---------------------------------------------------------------- DiaryDocument

DiaryDocument::DiaryDocument(QObject *parent)
    : QTextDocument(parent)
{
}

QVariant DiaryDocument::loadResource(int type, const QUrl &name)
{
    if (type == QTextDocument::ImageResource) {
        QString src = name.toDisplayString();
        if (src.startsWith("file:", Qt::CaseInsensitive) || src.contains('%'))
            src = QUrl::fromPercentEncoding(name.toEncoded());
        // QUrl 对含中文的相对路径可能 % 编码，解码后交给 Images 解析
        QImage img = Images::loadImage(src);
        if (!img.isNull())
            return QVariant(img);
        return QVariant(QImage());
    }
    return QTextDocument::loadResource(type, name);
}

// ---------------------------------------------------------------- RichTextEdit

RichTextEdit::RichTextEdit(QWidget *parent)
    : QTextEdit(parent)
{
    setObjectName("content");
    setFrameShape(QFrame::NoFrame);
    setAcceptDrops(true);
    setDocument(new DiaryDocument(this));
    setUndoRedoEnabled(true);
    // 输入法组合期间不落盘、不重建任何内容；组合结束后由主窗口的防抖定时器保存
}

void RichTextEdit::inputMethodEvent(QInputMethodEvent *e)
{
    m_composing = !e->preeditString().isEmpty();
    QTextEdit::inputMethodEvent(e);
}

void RichTextEdit::keyPressEvent(QKeyEvent *e)
{
    if (e->matches(QKeySequence::Save)) {
        emit saveRequested();
        e->accept();
        return;
    }
    QTextEdit::keyPressEvent(e);
}

bool RichTextEdit::canInsertFromMimeData(const QMimeData *source) const
{
    if (!source) return false;
    if (source->hasImage()) return true;
    if (source->hasUrls()) {
        for (const QUrl &u : source->urls()) {
            if (u.isLocalFile() && Images::isImageFile(u.toLocalFile()))
                return true;
        }
    }
    return QTextEdit::canInsertFromMimeData(source);
}

void RichTextEdit::insertFromMimeData(const QMimeData *source)
{
    if (!source)
        return;
    if (source->hasImage() && !source->hasHtml()) {
        QImage img = qvariant_cast<QImage>(source->imageData());
        if (!img.isNull()) {
            insertImageData(img);
            return;
        }
    }
    if (source->hasUrls()) {
        bool any = false;
        for (const QUrl &u : source->urls()) {
            if (!u.isLocalFile())
                continue;
            QString path = u.toLocalFile();
            if (Images::isImageFile(path)) {
                insertImageFile(path);
                any = true;
            }
        }
        if (any)
            return;
    }
    QTextEdit::insertFromMimeData(source);
}

void RichTextEdit::insertImageData(const QImage &img, bool newParagraph)
{
    if (img.isNull())
        return;
    QString saved = Images::saveQImage(img);
    if (saved.isEmpty())
        return;
    insertImageSaved(saved, newParagraph);
}

void RichTextEdit::insertImageFile(const QString &path, bool newParagraph)
{
    QString saved = Images::importFile(path);
    if (saved.isEmpty())
        return;
    insertImageSaved(saved, newParagraph);
}

void RichTextEdit::insertImageSaved(const QString &absPath, bool newParagraph)
{
    QImageReader rd(absPath);
    const QSize sz = rd.size();
    if (!sz.isValid() || sz.isEmpty())
        return;
    int w = sz.width(), h = sz.height();
    if (w > Images::kMaxInsertWidth) {
        h = h * Images::kMaxInsertWidth / w;
        w = Images::kMaxInsertWidth;
    }
    QTextCursor cur = textCursor();
    if (newParagraph) {
        cur.movePosition(QTextCursor::EndOfBlock);
        cur.insertBlock();
    }
    QString rel = Images::relPath(absPath);
    cur.insertHtml(QString("<img src=\"%1\" width=\"%2\" height=\"%3\" />").arg(rel.toHtmlEscaped()).arg(w).arg(h));
    setTextCursor(cur);
    document()->markContentsDirty(cur.position(), 1);
    emit textChanged();
}

// 找到 pos 附近的图片字符（图片在文档中占一个 U+FFFC 对象字符）
static bool findImageAt(QTextDocument *doc, int hintPos, QTextImageFormat *outFmt, int *outCharPos)
{
    if (!doc)
        return false;
    for (int cp = hintPos; cp <= hintPos + 1; ++cp) {
        if (cp <= 0 || cp > doc->characterCount())
            continue;
        if (doc->characterAt(cp - 1) != QChar::ObjectReplacementCharacter)
            continue;
        QTextCursor c(doc);
        c.setPosition(cp);
        QTextCharFormat cf = c.charFormat();
        if (cf.isImageFormat()) {
            if (outFmt) *outFmt = cf.toImageFormat();
            if (outCharPos) *outCharPos = cp - 1;
            return true;
        }
    }
    return false;
}

void RichTextEdit::contextMenuEvent(QContextMenuEvent *e)
{
    QTextImageFormat imgFmt;
    int imgPos = -1;
    QTextCursor tc = cursorForPosition(e->pos());
    if (!isReadOnly())
        setTextCursor(tc);
    if (!isReadOnly() && findImageAt(document(), tc.position(), &imgFmt, &imgPos)) {
        const QString src = imgFmt.name();
        QMenu menu(this);
        QAction *aOrig = menu.addAction(QStringLiteral("原始大小"));
        QAction *aFit = menu.addAction(QStringLiteral("适应窗口宽度"));
        menu.addSeparator();
        QAction *aCopy = menu.addAction(QStringLiteral("复制图片"));
        QAction *aSave = menu.addAction(QStringLiteral("图片另存为…"));
        menu.addSeparator();
        QAction *aPaste = menu.addAction(QStringLiteral("粘贴"));
        menu.addSeparator();
        QAction *aDel = menu.addAction(QStringLiteral("删除这张图片"));
        QAction *chosen = menu.exec(e->globalPos());
        if (!chosen)
            return;
        auto imgCursor = [&]() {
            QTextCursor c(document());
            c.setPosition(imgPos);
            c.setPosition(imgPos + 1, QTextCursor::KeepAnchor);
            return c;
        };
        if (chosen == aOrig || chosen == aFit) {
            QImage im = Images::loadImage(src);
            int w = im.isNull() ? int(imgFmt.width()) : im.width();
            int h = im.isNull() ? int(imgFmt.height()) : im.height();
            if (chosen == aFit && w > 0) {
                int maxW = qMax(220, qMin(Images::kMaxInsertWidth, viewport()->width() - 56));
                if (w > maxW) {
                    h = qMax(1, h * maxW / w);
                    w = maxW;
                }
            }
            QTextImageFormat nf;
            nf.setName(src);
            if (w > 0) {
                nf.setWidth(w);
                nf.setHeight(h);
            }
            QTextCursor c = imgCursor();
            c.setCharFormat(nf);
            setTextCursor(c);
            document()->markContentsDirty(c.position(), 1);
            emit textChanged();
        } else if (chosen == aCopy) {
            QImage im = Images::loadImage(src);
            if (!im.isNull())
                QApplication::clipboard()->setImage(im);
        } else if (chosen == aSave) {
            QImage im = Images::loadImage(src);
            if (im.isNull())
                return;
            QString dir = QStandardPaths::writableLocation(QStandardPaths::PicturesLocation);
            QString def = QDir(dir).filePath(QFileInfo(src).fileName());
            QString path = QFileDialog::getSaveFileName(this, QStringLiteral("图片另存为"), def,
                                                        QStringLiteral("PNG 图片 (*.png);;JPEG 图片 (*.jpg);;所有文件 (*.*)"));
            if (path.isEmpty())
                return;
            if (QFileInfo(path).suffix().isEmpty())
                path += QStringLiteral(".png");
            if (!im.save(path)) {
                QMessageBox::information(this, QStringLiteral("保存失败"), QStringLiteral("无法保存图片到该位置。"));
            }
        } else if (chosen == aPaste) {
            paste();
        } else if (chosen == aDel) {
            QTextCursor c = imgCursor();
            c.removeSelectedText();
        }
        return;
    }
    QMenu *menu = createStandardContextMenu();
    if (!isReadOnly()) {
        menu->addSeparator();
        QAction *aTbl = menu->addAction(QStringLiteral("表格属性（宽高 / 边框磅值）…"));
        QAction *aMd = menu->addAction(QStringLiteral("一键 MD 代码修饰"));
        QAction *chosen = menu->exec(e->globalPos());
        delete menu;
        if (chosen == aTbl)
            emit tablePropertiesRequested();
        else if (chosen == aMd)
            emit mdCodeDecorationRequested();
    } else {
        menu->exec(e->globalPos());
        delete menu;
    }
}

// ---------------------------------------------------------------- CalendarPanel

CalendarPanel::CalendarPanel(QWidget *parent)
    : QWidget(parent)
{
    setObjectName("calPanel");
    setAttribute(Qt::WA_StyledBackground, true);
    auto *v = new QVBoxLayout(this);
    v->setContentsMargins(6, 6, 6, 6);
    v->setSpacing(4);

    auto *head = new QWidget(this);
    head->setObjectName("calHead");
    auto *hl = new QHBoxLayout(head);
    hl->setContentsMargins(0, 0, 0, 0);
    hl->setSpacing(3);
    m_prev = makeButton(QStringLiteral("‹"), "nav", QStringLiteral("上一月"), head);
    m_next = makeButton(QStringLiteral("›"), "nav", QStringLiteral("下一月"), head);
    m_label = new QLabel(head);
    m_label->setObjectName("calLabel");
    m_label->setAlignment(Qt::AlignCenter);
    m_today = makeButton(QStringLiteral("今天"), "calToday", QStringLiteral("回到今天"), head);
    hl->addWidget(m_prev);
    hl->addWidget(m_label, 1);
    hl->addWidget(m_today);
    hl->addWidget(m_next);
    v->addWidget(head);

    m_gridHost = new QWidget(this);
    m_grid = new QGridLayout(m_gridHost);
    m_grid->setContentsMargins(0, 0, 0, 0);
    m_grid->setHorizontalSpacing(1);
    m_grid->setVerticalSpacing(1);
    v->addWidget(m_gridHost);

    m_selected = QDate::currentDate();
    m_viewMonth = QDate(m_selected.year(), m_selected.month(), 1);

    connect(m_prev, &QPushButton::clicked, this, [this]() {
        m_viewMonth = m_viewMonth.addMonths(-1);
        rebuild();
    });
    connect(m_next, &QPushButton::clicked, this, [this]() {
        m_viewMonth = m_viewMonth.addMonths(1);
        rebuild();
    });
    connect(m_today, &QPushButton::clicked, this, [this]() {
        QDate t = QDate::currentDate();
        m_selected = t;
        m_viewMonth = QDate(t.year(), t.month(), 1);
        rebuild();
        emit dateClicked(t);
    });
    rebuild();
}

void CalendarPanel::setSelectedDate(const QDate &date)
{
    if (!date.isValid())
        return;
    m_selected = date;
    if (date.year() != m_viewMonth.year() || date.month() != m_viewMonth.month())
        m_viewMonth = QDate(date.year(), date.month(), 1);
    rebuild();
}

void CalendarPanel::setMarkedDates(const QSet<QString> &diaryDates)
{
    m_marked = diaryDates;
    rebuild();
}

void CalendarPanel::rebuild()
{
    // 清空旧按钮
    while (QLayoutItem *it = m_grid->takeAt(0)) {
        if (it->widget()) {
            it->widget()->hide();
            it->widget()->deleteLater();
        }
        delete it;
    }
    m_label->setText(QStringLiteral("%1年%2月").arg(m_viewMonth.year()).arg(m_viewMonth.month()));

    static const char *wdText[] = {"一", "二", "三", "四", "五", "六", "日"};
    for (int c = 0; c < 7; ++c) {
        auto *wd = new QLabel(QString::fromUtf8(wdText[c]), m_gridHost);
        wd->setObjectName("wd");
        wd->setAlignment(Qt::AlignCenter);
        m_grid->addWidget(wd, 0, c);
    }
    // 周一为一周起点
    int firstDow = m_viewMonth.dayOfWeek();      // 1=周一 ... 7=周日
    QDate start = m_viewMonth.addDays(-(firstDow - 1));
    const QDate today = QDate::currentDate();
    for (int i = 0; i < 42; ++i) {
        QDate d = start.addDays(i);
        bool inMonth = (d.month() == m_viewMonth.month() && d.year() == m_viewMonth.year());
        QString text = QString::number(d.day());
        auto *b = new QPushButton(text, m_gridHost);
        b->setObjectName(inMonth ? "day" : "dayOther");
        b->setFocusPolicy(Qt::NoFocus);
        b->setCursor(Qt::PointingHandCursor);
        b->setFixedHeight(22);
        b->setFlat(true);
        b->setProperty("today", inMonth && d == today);
        b->setProperty("selected", d == m_selected);
        b->setProperty("marked", inMonth && m_marked.contains(d.toString("yyyy-MM-dd")));
        const QDate clicked = d;
        connect(b, &QPushButton::clicked, this, [this, clicked]() {
            m_selected = clicked;
            if (clicked.year() != m_viewMonth.year() || clicked.month() != m_viewMonth.month())
                m_viewMonth = QDate(clicked.year(), clicked.month(), 1);
            rebuild();
            emit dateClicked(clicked);
        });
        m_grid->addWidget(b, 1 + i / 7, i % 7);
    }
    m_grid->setRowStretch(7, 1);
}
