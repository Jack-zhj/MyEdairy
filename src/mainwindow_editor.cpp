// 编辑器、树形目录、日历联动、格式工具栏
#include "mainwindow.h"
#include "htmlstore.h"
#include "images.h"
#include "markdown.h"
#include "theme.h"
#include "treemodel.h"
#include "widgets.h"

#include <QAction>
#include <QBuffer>
#include <QColorDialog>
#include <QComboBox>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFont>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPushButton>
#include <QRegularExpression>
#include <QTextBlock>
#include <QTextCharFormat>
#include <QTextCursor>
#include <QTextDocument>
#include <QTimer>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QTextEdit>
#include <QTextTable>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <functional>

namespace {

// 与 Python 版 _is_md_doc 一致：手动标记 > .md 后缀 > 内容自动识别
bool isMdData(const QJsonObject &data)
{
    QJsonValue v = data.value("md");
    if (v.isBool())
        return v.toBool();
    QString ext = data.value("ext").toString().toLower();
    if (ext == ".md" || ext == ".markdown" || ext == ".mdown" || ext == ".mkd")
        return true;
    // 已明确来自 PDF / DOCX / HTML / 图片等格式的文件，不按正文内容猜测为 Markdown，
    // 否则含 #、- 等字符时会被切为 Markdown 源码模式，导致格式工具栏整体置灰
    if (!ext.isEmpty())
        return false;
    return Markdown::looksLikeMarkdown(data.value("content").toString());
}

bool isCodeData(const QJsonObject &data)
{
    return !isMdData(data) && Markdown::looksLikeCode(data.value("content").toString());
}

} // namespace

TreeStore *MainWindow::storeFor(bool diary) const
{
    return diary ? m_diary : m_doc;
}

const TreeStore *MainWindow::activeStore() const
{
    return m_editNodeIsDiary ? m_diary : m_doc;
}

TreeNode *MainWindow::currentNode() const
{
    if (m_editNodeId.isEmpty())
        return nullptr;
    TreeStore *st = storeFor(m_editNodeIsDiary);
    return st ? st->get(m_editNodeId) : nullptr;
}

// ============================================================ 树

void MainWindow::rebuildTree(bool diary)
{
    QTreeWidget *tw = diary ? m_diaryTree : m_docTree;
    if (!tw)
        return;
    TreeStore *store = storeFor(diary);
    QLineEdit *filterEdit = diary ? m_diaryFilter : m_docFilter;
    const QString filter = filterEdit ? filterEdit->text().trimmed() : QString();
    const QString selectedId = diary ? m_currentDiaryId : m_currentDocId;

    tw->blockSignals(true);
    tw->clear();

    std::function<QList<QTreeWidgetItem *>(const QString &, bool)> build =
        [&](const QString &pid, bool forceShow) -> QList<QTreeWidgetItem *> {
        QList<QTreeWidgetItem *> out;
        const QVector<TreeNode *> kids = store->children(pid);
        for (TreeNode *n : kids) {
            auto *item = new QTreeWidgetItem();
            QString prefix;
            if (n->kind == QLatin1String("folder")) prefix = QStringLiteral("📁 ");
            else if (n->kind == QLatin1String("diary")) prefix = QStringLiteral("📅 ");
            else prefix = QStringLiteral("📄 ");
            item->setText(0, prefix + n->name);
            item->setData(0, Qt::UserRole, n->id);
            item->setData(0, Qt::UserRole + 1, n->kind);
            item->setToolTip(0, n->name);
            // 日记/文档节点下也可以挂子层：有子节点时显示原生展开三角
            item->setChildIndicatorPolicy(QTreeWidgetItem::DontShowIndicatorWhenChildless);

            QList<QTreeWidgetItem *> kidsItems = build(n->id, false);
            for (QTreeWidgetItem *k : kidsItems)
                item->addChild(k);

            bool selfMatch = filter.isEmpty() || n->name.contains(filter, Qt::CaseInsensitive);
            if (!selfMatch) {
                // 内容匹配（文档 / 日记正文）或子节点匹配时显示
                if (n->data.value("content").toString().contains(filter, Qt::CaseInsensitive))
                    selfMatch = true;
                else if (!kidsItems.isEmpty())
                    selfMatch = true;
            }
            if (!forceShow && filter.isEmpty())
                selfMatch = true;
            if (!selfMatch) {
                delete item;
                continue;
            }
            out.append(item);
        }
        return out;
    };
    const QList<QTreeWidgetItem *> top = build(store->root, true);
    for (QTreeWidgetItem *it : top)
        tw->addTopLevelItem(it);
    tw->expandAll();
    tw->blockSignals(false);
    if (!selectedId.isEmpty())
        selectTreeNode(diary, selectedId);
    Q_UNUSED(selectedId);
}

void MainWindow::selectTreeNode(bool diary, const QString &nodeId)
{
    QTreeWidget *tw = diary ? m_diaryTree : m_docTree;
    if (!tw || nodeId.isEmpty())
        return;
    for (int i = 0; i < tw->topLevelItemCount(); ++i) {
        std::function<QTreeWidgetItem *(QTreeWidgetItem *)> walk = [&](QTreeWidgetItem *it) -> QTreeWidgetItem * {
            if (it->data(0, Qt::UserRole).toString() == nodeId)
                return it;
            for (int j = 0; j < it->childCount(); ++j) {
                if (auto *r = walk(it->child(j)))
                    return r;
            }
            return nullptr;
        };
        if (auto *found = walk(tw->topLevelItem(i))) {
            tw->blockSignals(true);
            tw->setCurrentItem(found);
            tw->scrollToItem(found);
            tw->blockSignals(false);
            return;
        }
    }
}

void MainWindow::onTreeClicked(bool diary, QTreeWidgetItem *item)
{
    if (!item)
        return;
    QString kind = item->data(0, Qt::UserRole + 1).toString();
    QString id = item->data(0, Qt::UserRole).toString();
    if (id.isEmpty())
        return;
    if (kind == QLatin1String("folder")) {
        item->setExpanded(!item->isExpanded());
        return;
    }
    openNodeById(diary, id);
}

void MainWindow::openNodeById(bool diary, const QString &nodeId)
{
    TreeNode *node = storeFor(diary)->get(nodeId);
    if (!node || node->kind == QLatin1String("folder"))
        return;
    if (diary)
        m_currentDiaryId = nodeId;
    else
        m_currentDocId = nodeId;
    m_module = diary ? QStringLiteral("diary") : QStringLiteral("doc");
    updateNavButtons();
    // 重复点击当前正在编辑的条目时直接复用已加载文档，避免大文档整页重建造成点击卡顿
    if (m_editingNode && !m_previewing && !m_loading && m_editNodeId == nodeId && m_editNodeIsDiary == diary) {
        selectTreeNode(diary, nodeId);
        if (m_editor) m_editor->setFocus();
        return;
    }
    openNode(diary, node);
    selectTreeNode(diary, nodeId);
}

void MainWindow::createChildNode(bool diary, const QString &parentId, const QString &kind)
{
    TreeStore *store = storeFor(diary);
    const QString label = kind == QLatin1String("folder") ? QStringLiteral("文件夹名称：")
                          : (kind == QLatin1String("diary") ? QStringLiteral("日记名称（建议日期）：")
                                                            : QStringLiteral("文档名称："));
    const QString title = kind == QLatin1String("folder") ? QStringLiteral("新建文件夹")
                          : (kind == QLatin1String("diary") ? QStringLiteral("新建日记") : QStringLiteral("新建文档"));
    QString defName;
    if (kind == QLatin1String("diary"))
        defName = QDate::currentDate().toString("yyyy-MM-dd");
    bool ok = false;
    QString name = QInputDialog::getText(this, title, label, QLineEdit::Normal, defName, &ok);
    name = name.trimmed();
    if (!ok || name.isEmpty())
        return;
    QString pid = parentId.isEmpty() ? store->root : parentId;
    QJsonObject data;
    if (kind == QLatin1String("doc")) {
        data.insert("title", name);
        data.insert("content", QString());
        data.insert("content_html", QString());
        data.insert("readonly", false);
    } else if (kind == QLatin1String("diary")) {
        data.insert("date", name);
        data.insert("title", QString());
        data.insert("content", QString());
        data.insert("content_html", QString());
        data.insert("tags", QString());
        data.insert("mood", QString());
    }
    TreeNode *n = store->add(name, kind, pid, data);
    store->save();
    rebuildTree(diary);
    if (kind != QLatin1String("folder")) {
        if (diary) m_currentDiaryId = n->id;
        else m_currentDocId = n->id;
        openNodeById(diary, n->id);
    } else {
        selectTreeNode(diary, n->id);
    }
    if (diary)
        refreshCalendarMarks();
    if (m_vaultTimer && !m_vaultTimer->isActive())
        m_vaultTimer->start();
}

void MainWindow::newDiaryForDate(const QDate &date, bool openIt)
{
    if (!m_diary || !date.isValid())
        return;
    const QString ds = date.toString("yyyy-MM-dd");
    TreeNode *found = nullptr;
    for (TreeNode &n : m_diary->nodes) {
        if (n.kind == QLatin1String("diary") && n.name == ds) {
            found = &n;
            break;
        }
    }
    if (!found) {
        QJsonObject data;
        data.insert("date", ds);
        data.insert("title", QString());
        data.insert("content", QString());
        data.insert("content_html", QString());
        data.insert("tags", QString());
        data.insert("mood", QString());
        data.insert("updatedAt", 0);
        found = m_diary->add(ds, QStringLiteral("diary"), m_diary->root, data);
        m_diary->save();
        refreshCalendarMarks();
        refreshStats();
    }
    if (!openIt)
        return;
    if (m_calendar)
        m_calendar->setSelectedDate(date);
    m_currentDiaryId = found->id;
    if (m_module != QLatin1String("diary"))
        goModule(QStringLiteral("diary"));
    else {
        rebuildTree(true);
        openNodeById(true, found->id);
    }
}

void MainWindow::newDiaryAction()
{
    newDiaryForDate(QDate::currentDate(), true);
}

void MainWindow::newDocAction(bool folder)
{
    // 新建父目录：当前树选中的任意节点（文件夹 / 文档）下，否则根
    QString parentId = m_doc->root;
    if (m_docTree) {
        if (QTreeWidgetItem *cur = m_docTree->currentItem()) {
            QString cid = cur->data(0, Qt::UserRole).toString();
            if (!cid.isEmpty() && m_doc->get(cid))
                parentId = cid;
        }
    }
    createChildNode(false, parentId, folder ? QStringLiteral("folder") : QStringLiteral("doc"));
}

void MainWindow::renameNode(bool diary, const QString &nodeId)
{
    TreeStore *store = storeFor(diary);
    TreeNode *n = store->get(nodeId);
    if (!n)
        return;
    bool ok = false;
    QString name = QInputDialog::getText(this, QStringLiteral("重命名"), QStringLiteral("新名称："),
                                         QLineEdit::Normal, n->name, &ok);
    name = name.trimmed();
    if (!ok || name.isEmpty() || name == n->name)
        return;
    store->rename(nodeId, name);
    if (diary) {
        QJsonObject d = n->data;
        if (d.contains("date")) {
            d["date"] = name;
            store->setData(nodeId, d);
        }
    } else {
        QJsonObject d = n->data;
        if (d.contains("title"))
            d["title"] = name;
        store->setData(nodeId, d);
    }
    store->save();
    rebuildTree(diary);
    if (diary)
        refreshCalendarMarks();
    if (m_editNodeId == nodeId && m_editNodeIsDiary == diary) {
        if (m_titleEdit && !diary) {
            m_loading = true;
            m_titleEdit->setText(name);
            m_loading = false;
        }
        updateEditorHeader();
    }
    if (m_vaultTimer && !m_vaultTimer->isActive())
        m_vaultTimer->start();
}

void MainWindow::deleteNode(bool diary, const QString &nodeId)
{
    TreeStore *store = storeFor(diary);
    TreeNode *n = store->get(nodeId);
    if (!n || n->id == store->root)
        return;
    QString warn = QStringLiteral("确定删除「%1」吗？").arg(n->name);
    if (n->kind == QLatin1String("folder"))
        warn += QStringLiteral("\n文件夹内的全部内容也会一并删除，且不可恢复。");
    if (!confirm(QStringLiteral("删除确认"), warn))
        return;
    const QStringList ids = store->remove(nodeId);
    store->save();
    if (ids.contains(m_editNodeId) && m_editNodeIsDiary == diary) {
        m_editNodeId.clear();
        m_editingNode = false;
        clearEditor();
    }
    if (diary) {
        if (ids.contains(m_currentDiaryId)) m_currentDiaryId.clear();
    } else {
        if (ids.contains(m_currentDocId)) m_currentDocId.clear();
    }
    rebuildTree(diary);
    if (diary)
        refreshCalendarMarks();
    refreshStats();
    if (m_vaultTimer && !m_vaultTimer->isActive())
        m_vaultTimer->start();
}

void MainWindow::moveNodeDialog(bool diary, const QString &nodeId)
{
    TreeStore *store = storeFor(diary);
    TreeNode *n = store->get(nodeId);
    if (!n || n->id == store->root)
        return;
    // 列出合法目标：根 + 所有文件夹（排除自身及子孙）
    QVector<QPair<QString, QString>> targets;
    targets.append(qMakePair(store->root, store->get(store->root)->name + QStringLiteral("（根目录）")));
    QVector<TreeNode *> all = store->allDescendants(store->root);
    std::sort(all.begin(), all.end(), [](TreeNode *a, TreeNode *b) {
        return a->name.toLower() < b->name.toLower();
    });
    for (TreeNode *f : all) {
        if (f->kind != QLatin1String("folder"))
            continue;
        if (f->id == nodeId || store->isDescendant(f->id, nodeId))
            continue;
        targets.append(qMakePair(f->id, store->pathOf(f->id).join(QStringLiteral(" / "))));
    }
    QStringList names;
    for (const auto &t : targets)
        names.append(t.second);
    bool ok = false;
    QString chosen = QInputDialog::getItem(this, QStringLiteral("移动到…"), QStringLiteral("选择目标目录："),
                                           names, 0, false, &ok);
    if (!ok)
        return;
    int idx = names.indexOf(chosen);
    if (idx < 0)
        return;
    QString targetId = targets.at(idx).first;
    if (!store->move(nodeId, targetId)) {
        message(QStringLiteral("提示"), QStringLiteral("不能移动到该目录（可能已在其中或构成循环）。"));
        return;
    }
    store->save();
    rebuildTree(diary);
    if (m_vaultTimer && !m_vaultTimer->isActive())
        m_vaultTimer->start();
}

void MainWindow::exportNodeDialog(bool diary, const QString &nodeId)
{
    TreeNode *n = storeFor(diary)->get(nodeId);
    if (!n || n->kind == QLatin1String("folder"))
        return;
    QString stem = n->name;
    for (QChar &c : stem) {
        if (c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>')
            c = '_';
    }
    QStringList filters;
    if (diary) {
        filters << QStringLiteral("纯文本 (*.txt)")
                << QStringLiteral("PDF 文档 (*.pdf)")
                << QStringLiteral("Word 文档 (*.docx)")
                << QStringLiteral("HTML 网页 (*.html)")
                << QStringLiteral("Markdown (*.md)")
                << QStringLiteral("RTF 富文本 (*.rtf)")
                << QStringLiteral("OpenDocument 文本 (*.odt)");
    } else {
        filters << QStringLiteral("Word 文档 (*.docx)")
                << QStringLiteral("PDF 文档 (*.pdf)")
                << QStringLiteral("HTML 网页 (*.html)")
                << QStringLiteral("Markdown (*.md)")
                << QStringLiteral("纯文本 (*.txt)")
                << QStringLiteral("RTF 富文本 (*.rtf)")
                << QStringLiteral("OpenDocument 文本 (*.odt)");
    }
    const QString defaultExt = diary ? QStringLiteral(".txt") : QStringLiteral(".docx");
    QString selectedFilter;
    // 只在这里选择一次保存路径；exportNodeToFile 接收该路径，不再弹第二次对话框
    QString path = QFileDialog::getSaveFileName(this, QStringLiteral("导出「%1」").arg(n->name),
                                                QDir(QDir::homePath()).filePath(stem + defaultExt),
                                                filters.join(QStringLiteral(";;")), &selectedFilter);
    if (path.isEmpty())
        return;
    const QStringList known = QStringList() << "txt" << "html" << "htm" << "md" << "markdown"
                                            << "docx" << "pdf" << "rtf" << "odt";
    QString suffix = QFileInfo(path).suffix().toLower();
    if (!known.contains(suffix)) {
        QString ext = defaultExt;
        QRegularExpression rx(QStringLiteral("\\*\\.([A-Za-z0-9]+)"));
        QRegularExpressionMatch m = rx.match(selectedFilter);
        if (m.hasMatch())
            ext = QStringLiteral(".") + m.captured(1).toLower();
        if (path.endsWith('.'))
            path += ext.mid(1);
        else
            path += ext;
        suffix = QFileInfo(path).suffix().toLower();
    }
    QString fmt = QStringLiteral("txt");
    if (suffix == "pdf") fmt = "pdf";
    else if (suffix == "docx") fmt = "docx";
    else if (suffix == "html" || suffix == "htm") fmt = "html";
    else if (suffix == "md" || suffix == "markdown") fmt = "md";
    else if (suffix == "rtf") fmt = "rtf";
    else if (suffix == "odt") fmt = "odt";
    else fmt = "txt";
    exportNodeToFile(diary, nodeId, fmt, path);
}

QMenu *MainWindow::buildTreeMenu(bool diary, const QPoint &pos)
{
    QTreeWidget *tw = diary ? m_diaryTree : m_docTree;
    if (!tw)
        return nullptr;
    if (m_editingNode && !m_previewing)
        flushSave();

    QTreeWidgetItem *item = tw->itemAt(pos);
    if (item)
        tw->setCurrentItem(item);
    const QString id = item ? item->data(0, Qt::UserRole).toString() : QString();
    const QString kind = item ? item->data(0, Qt::UserRole + 1).toString() : QString();
    const QString parentForNew = id.isEmpty() ? (diary ? m_diary->root : m_doc->root) : id;
    const QString childKind = diary ? QStringLiteral("diary") : QStringLiteral("doc");

    auto *menu = new QMenu(this);
    if (!item) {
        // 空白区域：在根层新建并导入
        if (diary)
            menu->addAction(QStringLiteral("新建日记"), [this]() { newDiaryForDate(QDate::currentDate(), true); });
        else
            menu->addAction(QStringLiteral("新建文档"), [this, parentForNew]() {
                createChildNode(false, parentForNew, QStringLiteral("doc"));
            });
        menu->addAction(QStringLiteral("新建子层（文件夹）"), [this, diary, parentForNew]() {
            createChildNode(diary, parentForNew, QStringLiteral("folder"));
        });
        menu->addSeparator();
        menu->addAction(QStringLiteral("导入文件…"), [this, diary]() { importFilesDialog(diary, QString()); });
        menu->addAction(QStringLiteral("导入文件夹…"), [this, diary]() { importFolderDialog(diary, QString()); });
        menu->addSeparator();
        menu->addAction(QStringLiteral("展开全部"), [tw]() { tw->expandAll(); });
        menu->addAction(QStringLiteral("折叠全部"), [tw]() { tw->collapseAll(); });
    } else {
        const bool isFolder = (kind == QLatin1String("folder"));
        const bool hasChildren = item->childCount() > 0;
        // 任意节点（日记、文档、文件夹）都可以新建子层与子条目
        menu->addAction(isFolder ? QStringLiteral("在此层新建%1").arg(diary ? QStringLiteral("日记") : QStringLiteral("文档"))
                                : QStringLiteral("在此项下新建%1").arg(diary ? QStringLiteral("日记") : QStringLiteral("文档")),
                       [this, diary, parentForNew, childKind]() {
                           createChildNode(diary, parentForNew, childKind);
                       });
        menu->addAction(isFolder ? QStringLiteral("新建子文件夹") : QStringLiteral("新建子层（文件夹）"),
                       [this, diary, parentForNew]() {
                           createChildNode(diary, parentForNew, QStringLiteral("folder"));
                       });
        menu->addSeparator();
        if (isFolder) {
            menu->addAction(QStringLiteral("导入文件到此层…"), [this, diary, id]() {
                importFilesDialog(diary, id);
            });
            menu->addAction(QStringLiteral("导入文件夹到此层…"), [this, diary, id]() {
                importFolderDialog(diary, id);
            });
            menu->addAction(QStringLiteral("导出此层…"), [this, diary, id]() {
                exportFolderDialog(diary, id);
            });
        } else {
            menu->addAction(QStringLiteral("打开"), [this, diary, id]() { openNodeById(diary, id); });
            menu->addSeparator();
            menu->addAction(QStringLiteral("导入文件到子层…"), [this, diary, id]() {
                importFilesDialog(diary, id);
            });
            menu->addAction(QStringLiteral("导入文件夹到子层…"), [this, diary, id]() {
                importFolderDialog(diary, id);
            });
            menu->addAction(QStringLiteral("导出…"), [this, diary, id]() { exportNodeDialog(diary, id); });
            if (hasChildren)
                menu->addAction(QStringLiteral("导出此层及子层…"), [this, diary, id]() {
                    exportFolderDialog(diary, id);
                });
        }
        menu->addSeparator();
        menu->addAction(QStringLiteral("重命名"), [this, diary, id]() { renameNode(diary, id); });
        menu->addAction(QStringLiteral("移动到…"), [this, diary, id]() { moveNodeDialog(diary, id); });
        menu->addSeparator();
        menu->addAction(QStringLiteral("删除"), [this, diary, id]() { deleteNode(diary, id); });
    }
    return menu;
}

void MainWindow::showTreeMenu(bool diary, const QPoint &pos)
{
    QTreeWidget *tw = diary ? m_diaryTree : m_docTree;
    if (!tw)
        return;
    QMenu *menu = buildTreeMenu(diary, pos);
    menu->exec(tw->viewport()->mapToGlobal(pos));
    delete menu;
}

// ============================================================ 编辑器

QWidget *MainWindow::buildFormatBar(QWidget *parent)
{
    auto *bar = new QWidget(parent);
    bar->setObjectName("fmtBar");
    auto *l = new QHBoxLayout(bar);
    l->setContentsMargins(6, 3, 6, 3);
    l->setSpacing(2);

    m_boldBtn = makeButton(QStringLiteral("B"), "fmtBtnBold", QStringLiteral("粗体（Ctrl+B）"), bar);
    m_boldBtn->setCheckable(true);
    m_italicBtn = makeButton(QStringLiteral("I"), "fmtBtnItalic", QStringLiteral("斜体"), bar);
    m_italicBtn->setCheckable(true);
    m_underlineBtn = makeButton(QStringLiteral("U"), "fmtBtnUnderline", QStringLiteral("下划线（Ctrl+U）"), bar);
    m_underlineBtn->setCheckable(true);

    auto *colorBtn = makeButton(QStringLiteral("A"), "fmtColor", QStringLiteral("文字颜色"), bar);
    auto *bgBtn = makeButton(QStringLiteral("▌"), "fmtBg", QStringLiteral("文字背景色"), bar);
    auto *clearBtn = makeButton(QStringLiteral("清除格式"), "fmtClear", QStringLiteral("清除所选文字格式"), bar);
    m_brushBtn = makeButton(QStringLiteral("🖌 格式刷"), "fmtBrush",
                            QStringLiteral("格式刷（Ctrl+Shift+C）：拾取当前格式后选中文字即可应用；双击可连续刷，Esc 退出"), bar);
    m_brushBtn->setCheckable(true);
    auto *imgBtn = makeButton(QStringLiteral("图片"), "fmtImg", QStringLiteral("插入图片"), bar);
    auto *tableBtn = makeButton(QStringLiteral("表格"), "fmtTable", QStringLiteral("插入表格"), bar);
    auto *codeBtn = makeButton(QStringLiteral("代码块"), "fmtCode", QStringLiteral("插入代码块"), bar);
    m_mdBtn = makeButton(QStringLiteral("MD"), "fmtMd", QStringLiteral("插入 Markdown 模板"), bar);

    m_sizeCombo = new QComboBox(bar);
    m_sizeCombo->setObjectName("fmtCombo");
    m_sizeCombo->setFocusPolicy(Qt::NoFocus);
    for (int px : {11, 12, 13, 14, 16, 18, 22, 26}) {
        m_sizeCombo->addItem(QStringLiteral("%1 px").arg(px), px);
    }
    m_sizeCombo->setToolTip(QStringLiteral("所选文字的字号"));
    m_sizeCombo->setCurrentIndex(3);

    l->addWidget(m_boldBtn);
    l->addWidget(m_italicBtn);
    l->addWidget(m_underlineBtn);
    l->addWidget(colorBtn);
    l->addWidget(bgBtn);
    l->addWidget(clearBtn);
    l->addWidget(m_brushBtn);
    l->addWidget(m_sizeCombo);
    l->addStretch(1);
    l->addWidget(imgBtn);
    l->addWidget(tableBtn);
    l->addWidget(codeBtn);
    l->addWidget(m_mdBtn);

    connect(m_boldBtn, &QPushButton::clicked, this, [this]() { formatBold(); });
    connect(m_italicBtn, &QPushButton::clicked, this, [this]() { formatItalic(); });
    connect(m_underlineBtn, &QPushButton::clicked, this, [this]() { formatUnderline(); });
    connect(colorBtn, &QPushButton::clicked, this, [this]() { chooseTextColor(); });
    connect(bgBtn, &QPushButton::clicked, this, [this]() { chooseBgColor(); });
    connect(clearBtn, &QPushButton::clicked, this, [this]() { clearFormat(); });
    connect(m_brushBtn, &QPushButton::clicked, this, [this]() {
        static qint64 lastClick = 0;
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        const bool doubleClick = (now - lastClick) < 350;
        lastClick = now;
        toggleFormatBrush(doubleClick);
    });
    connect(imgBtn, &QPushButton::clicked, this, [this]() { insertImageDialog(); });
    connect(tableBtn, &QPushButton::clicked, this, [this]() { insertTableDialog(); });
    connect(codeBtn, &QPushButton::clicked, this, [this]() { insertCodeBlockAction(); });
    connect(m_mdBtn, &QPushButton::clicked, this, [this]() { insertMarkdownTemplate(); });
    connect(m_sizeCombo, QOverload<int>::of(&QComboBox::activated), this, [this](int idx) {
        applyFontSizeToSelection(m_sizeCombo->itemData(idx).toInt());
    });
    return bar;
}

void MainWindow::updateFormatButtons()
{
    if (!m_editor)
        return;
    if (m_mdMode) {
        QTextCursor cur = m_editor->textCursor();
        const int s = cur.selectionStart();
        const int e = cur.selectionEnd();
        QString probe;
        if (e > s) {
            // 大选区只检查两端有限片段，避免拖选时每一帧都复制/扫描整段选区
            const int take = 120;
            if (e - s <= take * 2) {
                probe = cur.selectedText();
            } else {
                QTextCursor a = cur;
                a.setPosition(s);
                a.setPosition(s + take, QTextCursor::KeepAnchor);
                QTextCursor b = cur;
                b.setPosition(e - take);
                b.setPosition(e, QTextCursor::KeepAnchor);
                probe = a.selectedText() + b.selectedText();
            }
        } else {
            QTextCursor w = cur;
            w.select(QTextCursor::WordUnderCursor);
            probe = w.selectedText();
            if (probe.isEmpty())
                probe = cur.block().text();
        }
        static const QRegularExpression italicRe(QStringLiteral("(^|[^\\*])\\*[^*\\s]"));
        if (m_boldBtn) m_boldBtn->setChecked(probe.contains(QStringLiteral("**")));
        if (m_italicBtn) m_italicBtn->setChecked(italicRe.match(probe).hasMatch() || probe.startsWith('*'));
        if (m_underlineBtn)
            m_underlineBtn->setChecked(probe.contains(QStringLiteral("<u>"), Qt::CaseInsensitive)
                                       || probe.contains(QStringLiteral("<u "), Qt::CaseInsensitive));
        return;
    }
    QTextCharFormat f = m_editor->currentCharFormat();
    if (m_boldBtn) m_boldBtn->setChecked(f.fontWeight() >= QFont::Bold);
    if (m_italicBtn) m_italicBtn->setChecked(f.fontItalic());
    if (m_underlineBtn) m_underlineBtn->setChecked(f.fontUnderline());
}

void MainWindow::updateEditorHeader()
{
    if (!m_dateTitle)
        return;
    if (m_prevDayBtn) m_prevDayBtn->setVisible(m_editNodeIsDiary);
    if (m_nextDayBtn) m_nextDayBtn->setVisible(m_editNodeIsDiary);
    TreeNode *node = currentNode();
    if (m_exportBtn)
        m_exportBtn->setVisible(node != nullptr);
    if (!node) {
        m_dateTitle->setText(m_editNodeIsDiary ? QStringLiteral("日记") : QStringLiteral("文档"));
        m_dateWeek->clear();
        return;
    }
    if (m_editNodeIsDiary) {
        QDate d = QDate::fromString(node->name, "yyyy-MM-dd");
        if (d.isValid()) {
            static const char *wd[] = {"星期一", "星期二", "星期三", "星期四", "星期五", "星期六", "星期日"};
            m_dateTitle->setText(QStringLiteral("%1年%2月%3日").arg(d.year()).arg(d.month()).arg(d.day()));
            m_dateWeek->setText(QString::fromUtf8(wd[qBound(0, d.dayOfWeek() - 1, 6)]));
        } else {
            m_dateTitle->setText(node->name);
            m_dateWeek->clear();
        }
    } else {
        m_dateTitle->setText(node->name);
        QString ext = node->data.value("ext").toString();
        m_dateWeek->setText(ext.isEmpty() ? QStringLiteral("文档") : ext);
    }
}

void MainWindow::clearEditor()
{
    m_loading = true;
    m_editingNode = false;
    m_dirty = false;
    cancelFormatBrush();
    m_editNodeId.clear();
    m_previewing = false;
    m_mdMode = false;
    if (m_editor) {
        m_editor->clear();
        m_editor->setReadOnly(true);
    }
    if (m_titleEdit) { m_titleEdit->clear(); m_titleEdit->setReadOnly(true); }
    if (m_moodCombo) { m_moodCombo->setCurrentIndex(0); m_moodCombo->setEnabled(false); }
    if (m_tagsEdit) { m_tagsEdit->clear(); m_tagsEdit->setEnabled(false); }
    if (m_previewBtn) { m_previewBtn->setChecked(false); m_previewBtn->setText(QStringLiteral("预览")); }
    if (m_fmtBar) m_fmtBar->setEnabled(false);
    if (m_saveState) m_saveState->clear();
    if (m_exportBtn) m_exportBtn->setVisible(false);
    if (m_dateTitle) m_dateTitle->setText(QStringLiteral("未选择内容"));
    if (m_dateWeek) m_dateWeek->clear();
    if (m_wordCount) m_wordCount->setText(QStringLiteral("0 字"));
    m_loading = false;
}

void MainWindow::openNode(bool diary, TreeNode *node)
{
    if (!node || !m_editor)
        return;
    // 切节点前先把手头未保存的修改落盘（避免输入后立刻点另一条丢内容）
    if (m_dirty && m_editingNode && !m_previewing && !m_loading && m_editNodeId != node->id)
        saveCurrentNode();

    m_loading = true;
    m_dirty = false;
    cancelFormatBrush();
    m_previewing = false;
    m_editNodeId = node->id;
    m_editNodeIsDiary = diary;
    m_editingNode = true;
    if (diary) m_currentDiaryId = node->id; else m_currentDocId = node->id;
    if (m_previewBtn) { m_previewBtn->setChecked(false); m_previewBtn->setText(QStringLiteral("预览")); }

    const QJsonObject data = node->data;
    m_mdMode = diary ? false : isMdData(data);

    if (m_titleEdit) {
        m_titleEdit->setReadOnly(false);
        m_titleEdit->setEnabled(true);
        m_titleEdit->setText(data.value("title").toString());
        m_titleEdit->setPlaceholderText(diary ? QStringLiteral("给这一篇起个标题（可选）")
                                              : QStringLiteral("文档标题（可选）"));
    }
    if (diary) {
        m_metaRow->show();
        m_moodCombo->setEnabled(true);
        m_tagsEdit->setEnabled(true);
        m_tagsEdit->setReadOnly(false);
        QString mood = data.value("mood").toString();
        int mi = m_moodCombo->findText(mood);
        m_moodCombo->setCurrentIndex(mi >= 0 ? mi : 0);
        m_tagsEdit->setText(data.value("tags").toString());
    } else {
        m_metaRow->hide();
    }
    if (m_fmtBar)
        m_fmtBar->setEnabled(!m_previewing);

    m_editor->setReadOnly(false);
    if (m_mdMode) {
        m_editor->setPlainText(data.value("content").toString());
        m_editor->setPlaceholderText(QStringLiteral("支持 Markdown：# 标题、- 列表、**加粗**、`代码`、```代码块```"));
    } else {
        QString html = data.value("content_html").toString();
        if (HtmlStore::isPacked(html))
            html = HtmlStore::unpack(html);
        if (html.trimmed().isEmpty()) {
            QString plain = data.value("content").toString();
            if (!plain.isEmpty()) {
                QStringList parts = plain.split('\n');
                QString h;
                for (const QString &p : parts)
                    h += QStringLiteral("<p>%1</p>").arg(p.toHtmlEscaped());
                html = h;
            }
        }
        if (html.isEmpty())
            m_editor->clear();
        else
            m_editor->setHtml(html);
        m_editor->setPlaceholderText(diary ? QStringLiteral("写下今天发生的事…") : QStringLiteral("开始写文档…"));
    }
    QTextCursor start = m_editor->textCursor();
    start.movePosition(QTextCursor::Start);
    m_editor->setTextCursor(start);
    m_editor->document()->setModified(false);
    m_loading = false;

    updateEditorHeader();
    updateWordCount();
    updateFormatButtons();
    if (m_saveState)
        m_saveState->clear();
    if (diary && m_calendar) {
        QDate d = QDate::fromString(node->name, "yyyy-MM-dd");
        if (d.isValid())
            m_calendar->setSelectedDate(d);
    }
    m_editor->setFocus();
}

void MainWindow::setEditorReadonly(bool readonly, bool preview)
{
    if (!m_editor)
        return;
    if (readonly)
        cancelFormatBrush();
    m_editor->setReadOnly(readonly);
    if (m_titleEdit) m_titleEdit->setReadOnly(readonly);
    if (m_moodCombo) m_moodCombo->setEnabled(!readonly);
    if (m_tagsEdit) m_tagsEdit->setReadOnly(readonly);
    if (m_fmtBar) m_fmtBar->setEnabled(!readonly);
    if (m_previewBtn) {
        m_previewBtn->setChecked(preview);
        m_previewBtn->setText(preview ? QStringLiteral("编辑") : QStringLiteral("预览"));
    }
}

void MainWindow::togglePreview()
{
    if (!m_editor || !m_editingNode)
        return;
    if (m_previewing) {
        leaveMarkdownPreview();
        return;
    }
    // 进入预览前把当前内容写入节点，保证预览渲染的是最新文本
    if (m_saveTimer) m_saveTimer->stop();
    m_previewing = true;
    saveCurrentNodeForPreview();

    QJsonObject data;
    if (TreeNode *n = currentNode())
        data = n->data;
    setEditorReadonly(true, true);
    QHash<QString, QString> pal = Theme::palette(m_themeKey);
    if (m_mdMode) {
        QString html = Markdown::renderMarkdown(m_editor->toPlainText(), pal);
        m_editor->setHtml(html);
        if (m_saveState) m_saveState->setText(QStringLiteral("Markdown 预览（只读）"));
    } else if (isCodeData(data)) {
        QString html = Markdown::renderCode(m_editor->toPlainText(), pal);
        m_editor->setHtml(html);
        if (m_saveState) m_saveState->setText(QStringLiteral("代码视图（只读）"));
    } else {
        if (m_saveState) m_saveState->setText(QStringLiteral("只读预览"));
    }
    m_editor->moveCursor(QTextCursor::Start);
}

void MainWindow::saveCurrentNodeForPreview()
{
    // m_previewing 已置 true 时 saveCurrentNode 会跳过；这里直接写入不依赖预览标志
    if (!m_editingNode || m_loading)
        return;
    bool old = m_previewing;
    m_previewing = false;
    saveCurrentNode();
    m_previewing = old;
}

void MainWindow::leaveMarkdownPreview()
{
    TreeNode *n = currentNode();
    m_previewing = false;
    if (!n) {
        setEditorReadonly(false, false);
        return;
    }
    m_loading = true;   // 防止把预览生成的 HTML 写回节点
    openNode(m_editNodeIsDiary, n);
}

void MainWindow::enterMarkdownPreview()
{
    if (!m_previewing)
        togglePreview();
}

void MainWindow::applyCharFormat(const QTextCharFormat &fmt)
{
    if (!m_editor || m_previewing || m_mdMode)
        return;
    QTextCursor cur = m_editor->textCursor();
    if (cur.hasSelection())
        cur.mergeCharFormat(fmt);
    m_editor->mergeCurrentCharFormat(fmt);
    m_editor->setFocus();
    onEditorModified();
    updateFormatButtons();
}

bool MainWindow::applyMarkdownInline(const QString &prefix, const QString &suffix)
{
    if (!m_editor || m_previewing || !m_mdMode)
        return false;
    QTextCursor cur = m_editor->textCursor();
    if (cur.hasSelection()) {
        QString sel = cur.selectedText();
        if (sel.size() >= prefix.size() + suffix.size() && sel.startsWith(prefix) && sel.endsWith(suffix))
            sel = sel.mid(prefix.size(), sel.size() - prefix.size() - suffix.size());
        else
            sel = prefix + sel + suffix;
        cur.insertText(sel);
        m_editor->setTextCursor(cur);
        m_editor->setFocus();
        onEditorModified();
        return true;
    }
    cur.insertText(prefix + suffix);
    cur.movePosition(QTextCursor::Left, QTextCursor::MoveAnchor, suffix.size());
    m_editor->setTextCursor(cur);
    m_editor->setFocus();
    onEditorModified();
    return true;
}

void MainWindow::formatBold()
{
    if (!m_editor || m_previewing)
        return;
    if (m_mdMode) {
        applyMarkdownInline(QStringLiteral("**"), QStringLiteral("**"));
        return;
    }
    QTextCharFormat f = m_editor->currentCharFormat();
    bool isBold = f.fontWeight() >= QFont::Bold;
    QTextCharFormat fmt;
    fmt.setFontWeight(isBold ? QFont::Normal : QFont::Bold);
    applyCharFormat(fmt);
}

void MainWindow::formatItalic()
{
    if (!m_editor || m_previewing)
        return;
    if (m_mdMode) {
        applyMarkdownInline(QStringLiteral("*"), QStringLiteral("*"));
        return;
    }
    QTextCharFormat f = m_editor->currentCharFormat();
    QTextCharFormat fmt;
    fmt.setFontItalic(!f.fontItalic());
    applyCharFormat(fmt);
}

void MainWindow::formatUnderline()
{
    if (!m_editor || m_previewing)
        return;
    if (m_mdMode) {
        applyMarkdownInline(QStringLiteral("<u>"), QStringLiteral("</u>"));
        return;
    }
    QTextCharFormat f = m_editor->currentCharFormat();
    QTextCharFormat fmt;
    fmt.setFontUnderline(!f.fontUnderline());
    applyCharFormat(fmt);
}

void MainWindow::chooseTextColor()
{
    if (!m_editor || m_previewing)
        return;
    QColor cur = QColor(m_editor->textColor());
    QColor c = QColorDialog::getColor(cur.isValid() ? cur : Qt::black, this, QStringLiteral("选择文字颜色"));
    if (!c.isValid())
        return;
    if (m_mdMode) {
        applyMarkdownInline(QStringLiteral("<span style=\"color:%1\">").arg(c.name()), QStringLiteral("</span>"));
        return;
    }
    QTextCharFormat fmt;
    fmt.setForeground(c);
    applyCharFormat(fmt);
}

void MainWindow::chooseBgColor()
{
    if (!m_editor || m_previewing)
        return;
    QColor c = QColorDialog::getColor(QColor(QStringLiteral("#fff59d")), this, QStringLiteral("选择文字背景色"));
    if (!c.isValid())
        return;
    if (m_mdMode) {
        applyMarkdownInline(QStringLiteral("<span style=\"background-color:%1\">").arg(c.name()), QStringLiteral("</span>"));
        return;
    }
    QTextCharFormat fmt;
    fmt.setBackground(c);
    applyCharFormat(fmt);
}

void MainWindow::clearFormat()
{
    if (!m_editor || m_previewing)
        return;
    if (m_mdMode) {
        QTextCursor cur = m_editor->textCursor();
        if (cur.hasSelection()) {
            QString sel = cur.selectedText();
            sel.remove(QRegularExpression(QStringLiteral("<span[^>]*>|</span>|<u>|</u>")));
            sel.remove(QRegularExpression(QStringLiteral("\\*\\*|(?<![\\*\\w])\\*(?![\\*\\s])")));
            cur.insertText(sel);
            m_editor->setTextCursor(cur);
            m_editor->setFocus();
            onEditorModified();
        }
        return;
    }
    QTextCursor cur = m_editor->textCursor();
    if (cur.hasSelection()) {
        cur.setCharFormat(QTextCharFormat());
        m_editor->setTextCursor(cur);
    }
    m_editor->mergeCurrentCharFormat(QTextCharFormat());
    m_editor->setFocus();
    onEditorModified();
    updateFormatButtons();
}

void MainWindow::applyFontSizeToSelection(int px)
{
    if (!m_editor || m_previewing || px <= 0)
        return;
    if (m_mdMode) {
        applyMarkdownInline(QStringLiteral("<span style=\"font-size:%1px\">").arg(px), QStringLiteral("</span>"));
        return;
    }
    QTextCharFormat fmt;
    fmt.setFontPointSize(px * 0.75);   // px → pt
    applyCharFormat(fmt);
}

void MainWindow::insertAtCursor(const QString &plain, const QString &html)
{
    if (!m_editor || m_editor->isReadOnly())
        return;
    QTextCursor cur = m_editor->textCursor();
    if (!html.isEmpty())
        cur.insertHtml(html);
    else
        cur.insertText(plain);
    m_editor->setTextCursor(cur);
    m_editor->setFocus();
    onEditorModified();
}

void MainWindow::insertImageDialog()
{
    if (!m_editor || m_previewing)
        return;
    QStringList files = QFileDialog::getOpenFileNames(
        this, QStringLiteral("插入图片"), QDir::homePath(),
        QStringLiteral("图片文件 (*.png *.jpg *.jpeg *.gif *.bmp *.webp *.tif *.tiff *.ico);;所有文件 (*.*)"));
    if (files.isEmpty())
        return;
    for (const QString &f : files) {
        if (m_mdMode) {
            QString saved = Images::importFile(f);
            if (saved.isEmpty())
                continue;
            insertAtCursor(QString("![%1](%2)").arg(QFileInfo(f).completeBaseName(), Images::relPath(saved)));
        } else {
            m_editor->insertImageFile(f);
        }
    }
    onEditorModified();
}

void MainWindow::insertTableDialog()
{
    if (!m_editor || m_previewing)
        return;
    if (m_mdMode) {
        insertAtCursor(QStringLiteral("| 列1 | 列2 | 列3 |\n| --- | --- | --- |\n|  |  |  |\n"));
        return;
    }
    bool ok = false;
    int rows = QInputDialog::getInt(this, QStringLiteral("插入表格"), QStringLiteral("行数（含表头）："), 3, 2, 30, 1, &ok);
    if (!ok)
        return;
    int cols = QInputDialog::getInt(this, QStringLiteral("插入表格"), QStringLiteral("列数："), 3, 1, 12, 1, &ok);
    if (!ok)
        return;
    QString html = QStringLiteral("<table border=\"1\" cellspacing=\"0\" cellpadding=\"6\" width=\"100%\" "
                                  "style=\"border-collapse:collapse;\">");
    for (int r = 0; r < rows; ++r) {
        html += QStringLiteral("<tr>");
        for (int c = 0; c < cols; ++c) {
            if (r == 0)
                html += QStringLiteral("<td style=\"background-color:#eef2f8;font-weight:600;\"><p><br></p></td>");
            else
                html += QStringLiteral("<td><p><br></p></td>");
        }
        html += QStringLiteral("</tr>");
    }
    html += QStringLiteral("</table><p><br></p>");
    insertAtCursor(QString(), html);
}

void MainWindow::insertCodeBlockAction()
{
    if (!m_editor || m_previewing)
        return;
    if (m_mdMode) {
        insertAtCursor(QStringLiteral("```\n（在此输入代码）\n```\n"));
        return;
    }
    QString html = QStringLiteral(
        "<table width=\"100%\" border=\"1\" cellspacing=\"0\" cellpadding=\"9\" "
        "bordercolor=\"#d5d5d5\" bgcolor=\"#f4f4f4\"><tr><td>"
        "<pre style=\"margin:0;font-family:Consolas,'Courier New',monospace;font-size:10pt;\">（在此输入代码）</pre>"
        "</td></tr></table><p><br></p>");
    insertAtCursor(QString(), html);
}

void MainWindow::insertMarkdownTemplate()
{
    if (!m_editor || m_previewing)
        return;
    const QString tpl = QStringLiteral(
        "# 标题\n\n"
        "正文段落，支持 **粗体**、*斜体*、`行内代码`。\n\n"
        "- 列表项一\n- 列表项二\n\n"
        "> 引用文字\n\n"
        "| 列1 | 列2 |\n| --- | --- |\n| 内容 | 内容 |\n\n"
        "```\n代码或配置\n```\n");
    insertAtCursor(tpl);
}

// ============================================================ 格式刷

// 在 Markdown 源码行内，判断 col 位置是否处于成对行内标记内部，并返回前缀/后缀
static bool mdFindWrapping(const QString &line, int col, QString *pre, QString *suf)
{
    col = qBound(0, col, line.size());
    // <span style="...">...</span>
    {
        int s = line.lastIndexOf(QStringLiteral("<span"), col);
        if (s >= 0) {
            int gt = line.indexOf('>', s);
            if (gt >= 0 && gt < col) {
                int c = line.indexOf(QStringLiteral("</span>"), col);
                if (c >= col) {
                    *pre = line.mid(s, gt - s + 1);
                    *suf = QStringLiteral("</span>");
                    return true;
                }
            }
        }
    }
    // <u>...</u>
    {
        int s = line.lastIndexOf(QStringLiteral("<u>"), qMax(0, col - 1));
        if (s >= 0 && s + 3 <= col) {
            int c = line.indexOf(QStringLiteral("</u>"), col);
            if (c >= col) {
                *pre = QStringLiteral("<u>");
                *suf = QStringLiteral("</u>");
                return true;
            }
        }
    }
    // **...**
    {
        int s = line.lastIndexOf(QStringLiteral("**"), qMax(0, col - 1));
        if (s >= 0 && s + 2 <= col) {
            int c = line.indexOf(QStringLiteral("**"), qMax(col, s + 2));
            if (c >= col) {
                *pre = QStringLiteral("**");
                *suf = QStringLiteral("**");
                return true;
            }
        }
    }
    // *...*（排除 **）
    {
        for (int s = col - 1; s >= 0; --s) {
            if (line.at(s) != '*')
                continue;
            if ((s > 0 && line.at(s - 1) == '*') || (s + 1 < line.size() && line.at(s + 1) == '*'))
                continue;
            int c = -1;
            for (int i = col; i < line.size(); ++i) {
                if (line.at(i) != '*')
                    continue;
                if ((i + 1 < line.size() && line.at(i + 1) == '*') || (i > 0 && line.at(i - 1) == '*'))
                    continue;
                c = i;
                break;
            }
            if (c >= col) {
                *pre = QStringLiteral("*");
                *suf = QStringLiteral("*");
                return true;
            }
            break;
        }
    }
    return false;
}

void MainWindow::toggleFormatBrush(bool sticky)
{
    if (!m_editor || m_previewing)
        return;
    if (m_brushActive && !sticky) {
        cancelFormatBrush();
        return;
    }
    if (m_brushActive && sticky) {
        m_brushSticky = true;
        showTransientHint(QStringLiteral("格式刷：连续模式，可反复刷取，Esc 退出"));
        return;
    }
    pickFormatBrush();
}

void MainWindow::pickFormatBrush()
{
    QTextCursor cur = m_editor->textCursor();
    // 有选区时取选区首个字符的格式；否则取光标所在位置格式
    if (cur.hasSelection()) {
        QTextCursor probe = cur;
        probe.setPosition(qMin(cur.selectionEnd(), cur.selectionStart() + 1));
        m_brushFormat = probe.charFormat();
    } else {
        m_brushFormat = m_editor->currentCharFormat();
    }
    m_brushMdPrefix.clear();
    m_brushMdSuffix.clear();
    if (m_mdMode) {
        QString probe = cur.selectedText();
        if (probe.isEmpty()) {
            QTextCursor w = cur;
            w.select(QTextCursor::WordUnderCursor);
            probe = w.selectedText();
        }
        QRegularExpression spanRe(QStringLiteral("^(<span[^>]*>)(.*)(</span>)$"), QRegularExpression::DotMatchesEverythingOption);
        QRegularExpressionMatch sm = spanRe.match(probe);
        if (sm.hasMatch()) {
            m_brushMdPrefix = sm.captured(1);
            m_brushMdSuffix = sm.captured(3);
        } else if (probe.startsWith(QStringLiteral("**")) && probe.endsWith(QStringLiteral("**")) && probe.size() > 4) {
            m_brushMdPrefix = QStringLiteral("**");
            m_brushMdSuffix = QStringLiteral("**");
        } else if (probe.startsWith(QStringLiteral("<u>")) && probe.endsWith(QStringLiteral("</u>"))) {
            m_brushMdPrefix = QStringLiteral("<u>");
            m_brushMdSuffix = QStringLiteral("</u>");
        } else if (probe.startsWith('*') && probe.endsWith('*') && probe.size() > 2) {
            m_brushMdPrefix = QStringLiteral("*");
            m_brushMdSuffix = QStringLiteral("*");
        }
        if (m_brushMdPrefix.isEmpty()) {
            // 光标停在 **粗体** 内部或选中了内部文字时，从所在行识别包裹标记
            const int absPos = cur.hasSelection() ? cur.selectionStart() : cur.position();
            QTextBlock blk = m_editor->document()->findBlock(absPos);
            if (blk.isValid()) {
                QString pre, suf;
                if (mdFindWrapping(blk.text(), absPos - blk.position(), &pre, &suf)) {
                    m_brushMdPrefix = pre;
                    m_brushMdSuffix = suf;
                }
            }
        }
    }
    m_brushActive = true;
    m_brushSticky = false;
    if (m_brushBtn) m_brushBtn->setChecked(true);
    // 鼠标事件实际由 viewport 接收，必须同时监听 viewport 与编辑器本体（Esc 键）
    m_editor->installEventFilter(this);
    if (QWidget *vp = m_editor->viewport()) {
        vp->installEventFilter(this);
        vp->setCursor(Qt::CrossCursor);
    }
    m_editor->setCursor(Qt::CrossCursor);
    m_editor->setFocus();
    showTransientHint(m_mdMode && m_brushMdPrefix.isEmpty()
                          ? QStringLiteral("格式刷：当前位置没有可拾取的 Markdown 行内格式，请选中带格式的文字")
                          : QStringLiteral("格式刷：已拾取格式，请选中要应用的文字（Esc 取消）"));
}

void MainWindow::applyFormatBrush()
{
    if (!m_brushActive || !m_editor || m_previewing)
        return;
    QTextCursor cur = m_editor->textCursor();
    if (!cur.hasSelection()) {
        cur.select(QTextCursor::WordUnderCursor);
        if (!cur.hasSelection())
            return;
        m_editor->setTextCursor(cur);
    }
    if (m_mdMode) {
        if (m_brushMdPrefix.isEmpty()) {
            showTransientHint(QStringLiteral("格式刷：Markdown 源码模式请先选中带行内标记的文字拾取格式"));
            cancelFormatBrush();
            return;
        }
        QString sel = cur.selectedText();
        if (!(sel.startsWith(m_brushMdPrefix) && sel.endsWith(m_brushMdSuffix)))
            cur.insertText(m_brushMdPrefix + sel + m_brushMdSuffix);
        m_editor->setTextCursor(cur);
        m_editor->setFocus();
        onEditorModified();
    } else {
        cur.mergeCharFormat(m_brushFormat);
        m_editor->setTextCursor(cur);
        m_editor->mergeCurrentCharFormat(m_brushFormat);
        m_editor->setFocus();
        onEditorModified();
    }
    updateFormatButtons();
    if (m_brushSticky) {
        showTransientHint(QStringLiteral("格式刷：可继续刷，Esc 退出"));
    } else {
        cancelFormatBrush();
        showTransientHint(QStringLiteral("格式刷：已应用"));
    }
}

void MainWindow::cancelFormatBrush()
{
    m_brushActive = false;
    m_brushSticky = false;
    if (m_brushBtn) m_brushBtn->setChecked(false);
    if (m_editor) {
        m_editor->removeEventFilter(this);
        if (QWidget *vp = m_editor->viewport()) {
            vp->removeEventFilter(this);
            vp->unsetCursor();
        }
        m_editor->unsetCursor();
    }
}
