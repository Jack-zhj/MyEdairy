#ifndef NOTEPAD_WIDGETS_H
#define NOTEPAD_WIDGETS_H

#include <QDate>
#include <QImage>
#include <QLabel>
#include <QPushButton>
#include <QSet>
#include <QStyledItemDelegate>
#include <QTextDocument>
#include <QTextEdit>
#include <QTreeWidget>
#include <QVector>
#include <QWidget>

class QDragEnterEvent;
class QDragMoveEvent;
class QDropEvent;
class QPainter;

class QGridLayout;
class QContextMenuEvent;
class QMimeData;

// 自绘标题栏：拖动移动窗口、双击最大化、最小化/最大化/关闭按钮
class TitleBar : public QWidget {
    Q_OBJECT
public:
    explicit TitleBar(QWidget *window, const QString &title = QString());
    void setTitle(const QString &text);
protected:
    void mousePressEvent(QMouseEvent *ev) override;
    void mouseMoveEvent(QMouseEvent *ev) override;
    void mouseReleaseEvent(QMouseEvent *ev) override;
    void mouseDoubleClickEvent(QMouseEvent *ev) override;
private:
    QWidget *m_window;
    QLabel *m_label;
    QPoint m_dragOffset;
    bool m_dragging = false;
};

// 文档：把正文里的相对路径 "图片/xxx.png" 解析为图片资源
class DiaryDocument : public QTextDocument {
    Q_OBJECT
public:
    explicit DiaryDocument(QObject *parent = nullptr);
protected:
    QVariant loadResource(int type, const QUrl &name) override;
};

// 富文本编辑器：
//   · 粘贴/拖入图片自动落盘到 图片/ 并插入相对路径（不再重建控件，输入不跳光标）
//   · 中文输入法组合期间不触发保存
class RichTextEdit : public QTextEdit {
    Q_OBJECT
public:
    explicit RichTextEdit(QWidget *parent = nullptr);
    bool isComposing() const { return m_composing; }
    void insertImageFile(const QString &path, bool newParagraph = false);
    void insertImageData(const QImage &img, bool newParagraph = false);
    void insertImageSaved(const QString &absPath, bool newParagraph = false);
signals:
    void saveRequested();
    void tablePropertiesRequested();
    void mdCodeDecorationRequested();
protected:
    void insertFromMimeData(const QMimeData *source) override;
    bool canInsertFromMimeData(const QMimeData *source) const override;
    void inputMethodEvent(QInputMethodEvent *e) override;
    void keyPressEvent(QKeyEvent *e) override;
    void contextMenuEvent(QContextMenuEvent *e) override;
private:
    bool m_composing = false;
};

// 日期盘：eDiary 风格的紧凑日历，带今天标记与已写日记标记
class CalendarPanel : public QWidget {
    Q_OBJECT
public:
    explicit CalendarPanel(QWidget *parent = nullptr);
    QDate selectedDate() const { return m_selected; }
    void setSelectedDate(const QDate &date);
    void setMarkedDates(const QSet<QString> &diaryDates);
signals:
    void dateClicked(const QDate &date);
private:
    void rebuild();
    void refreshDayProperties();   // 同月切日期/改标记时只刷新属性，不重建按钮
    QDate m_viewMonth;          // 当月 1 号
    QDate m_selected;
    QSet<QString> m_marked;
    QLabel *m_label = nullptr;
    QPushButton *m_prev = nullptr;
    QPushButton *m_next = nullptr;
    QPushButton *m_today = nullptr;
    QWidget *m_gridHost = nullptr;
    QGridLayout *m_grid = nullptr;
    QVector<QPushButton *> m_dayButtons;   // 42 个日期按钮缓存，避免每次重建
    QVector<QDate> m_dayDates;
};

// 支持左键自由拖拽移动目录/文件（含多选）的树控件
class NodeTreeWidget : public QTreeWidget {
    Q_OBJECT
public:
    explicit NodeTreeWidget(QWidget *parent = nullptr);
    void setDragPrefix(const QString &prefix) { m_dragPrefix = prefix; }
    void clearDropTarget() { m_dropTarget = nullptr; }
    static QStringList parseDraggedIds(const QMimeData *mime, const QString &prefix);
signals:
    void nodesDropped(const QStringList &nodeIds, const QString &targetId);
protected:
    void startDrag(Qt::DropActions supportedActions) override;
    void dragEnterEvent(QDragEnterEvent *e) override;
    void dragMoveEvent(QDragMoveEvent *e) override;
    void dragLeaveEvent(QDragLeaveEvent *e) override;
    void dropEvent(QDropEvent *e) override;
    void paintEvent(QPaintEvent *e) override;
private:
    QString m_dragPrefix = QStringLiteral("d");
    QTreeWidgetItem *m_dropTarget = nullptr;
};

// 检索关键字高亮绘制：命中词条以暖色底纹 + 醒目文字标出
class KeywordHighlightDelegate : public QStyledItemDelegate {
    Q_OBJECT
public:
    explicit KeywordHighlightDelegate(QObject *parent = nullptr);
    void setKeyword(const QString &kw) { m_keyword = kw; }
    QString keyword() const { return m_keyword; }
    void paint(QPainter *painter, const QStyleOptionViewItem &option,
               const QModelIndex &index) const override;
private:
    QString m_keyword;
};

QPushButton *makeButton(const QString &text, const QString &objectName,
                        const QString &tip = QString(), QWidget *parent = nullptr);

#endif // NOTEPAD_WIDGETS_H
