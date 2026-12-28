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
#include <QBrush>
#include <QCheckBox>
#include <QColor>
#include <QDateTime>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QDoubleSpinBox>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFont>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPushButton>
#include <QRegularExpression>
#include <QSet>
#include <QTextBlock>
#include <QTextBlockFormat>
#include <QTextCharFormat>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextLength>
#include <QTextTable>
#include <QTextTableFormat>
#include <QTimer>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QTextEdit>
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
    KeywordHighlightDelegate *delegate = diary ? m_diaryTreeDelegate : m_docTreeDelegate;
    if (delegate)
        delegate->setKeyword(filter);

    tw->blockSignals(true);
    tw->setUpdatesEnabled(false);
    if (auto *nt = qobject_cast<NodeTreeWidget *>(tw))
        nt->clearDropTarget();   // 防止重建后拖拽高亮指向已删除的 item
    tw->clear();

    std::function<QList<QTreeWidgetItem *>(const QString &, bool)> build =
        [&](const QString &pid, bool forceShow) -> QList<QTreeWidgetItem *> {
        QList<QTreeWidgetItem *> out;
        const QVector<TreeNode *> kids = store->children(pid);
        for (TreeNode *n : kids) {
            auto *item = new QTreeWidgetItem();
            item->setFlags(Qt::ItemIsSelectable | Qt::ItemIsEnabled | Qt::ItemIsDragEnabled
                           | Qt::ItemIsDropEnabled);
            QString prefix;
            if (n->kind == QLatin1String("folder")) prefix = QStringLiteral("📁 ");
            else if (n->kind == QLatin1String("diary")) prefix = QStringLiteral("📅 ");
            else prefix = QStringLiteral("📄 ");
            item->setText(0, prefix + n->name);
            item->setData(0, Qt::UserRole, n->id);
            item->setData(0, Qt::UserRole + 1, n->kind);
            item->setData(0, Qt::UserRole + 3, n->name);
            item->setToolTip(0, n->name);
            // 日记/文档节点下也可以挂子层：有子节点时显示原生展开三角
            item->setChildIndicatorPolicy(QTreeWidgetItem::DontShowIndicatorWhenChildless);

            QList<QTreeWidgetItem *> kidsItems = build(n->id, false);
            for (QTreeWidgetItem *k : kidsItems)
                item->addChild(k);

            bool selfMatch = filter.isEmpty() || n->name.contains(filter, Qt::CaseInsensitive);
            if (!selfMatch) {
                // 先判子节点匹配与长度缓存，避免对大文档正文做无谓的字符串拷贝
                if (!kidsItems.isEmpty())
                    selfMatch = true;
                else if (n->contentLen >= filter.size()
                         && n->data.value("content").toString().contains(filter, Qt::CaseInsensitive))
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
    tw->setUpdatesEnabled(true);
    tw->blockSignals(false);
    highlightTreeKeyword(diary, filter);
    if (!selectedId.isEmpty())
        selectTreeNode(diary, selectedId);
    // 标记该模块的目录树为最新：goModule 重复进入同一页时不再无谓重建
    if (diary)
        m_diaryTreeReady = true;
    else
        m_docTreeReady = true;
    Q_UNUSED(selectedId);
}

void MainWindow::highlightTreeKeyword(bool diary, const QString &kw)
{
    QTreeWidget *tw = diary ? m_diaryTree : m_docTree;
    KeywordHighlightDelegate *delegate = diary ? m_diaryTreeDelegate : m_docTreeDelegate;
    if (!tw)
        return;
    const QString key = kw.trimmed();
    if (delegate)
        delegate->setKeyword(key);
    std::function<void(QTreeWidgetItem *, bool)> walk = [&](QTreeWidgetItem *it, bool parentMatch) {
        const QString name = it->data(0, Qt::UserRole + 3).toString();
        const bool nameHit = !key.isEmpty() && name.contains(key, Qt::CaseInsensitive);
        const bool hit = !key.isEmpty() && (nameHit || parentMatch);
        if (!key.isEmpty()) {
            QFont f = it->font(0);
            f.setBold(hit);
            it->setFont(0, f);
            if (hit)
                it->setBackground(0, nameHit ? QColor(255, 240, 198) : QColor(255, 230, 190));
            else
                it->setData(0, Qt::BackgroundRole, QVariant());
        } else {
            QFont f = it->font(0);
            if (f.bold()) {
                f.setBold(false);
                it->setFont(0, f);
            }
            it->setData(0, Qt::BackgroundRole, QVariant());
            it->setToolTip(0, it->data(0, Qt::UserRole + 3).toString());
        }
        for (int i = 0; i < it->childCount(); ++i)
            walk(it->child(i), hit);
    };
    for (int i = 0; i < tw->topLevelItemCount(); ++i)
        walk(tw->topLevelItem(i), false);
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
    // 从首页/搜索等模块切回同一篇日记（编辑器里仍是该篇已解析内容、未改动且没有预览）时
    // 直接复用：大日记重新 setHtml 解析要 ~40ms，这里只恢复编辑态并刷新头部/元信息。
    const bool canReuse = m_editor && !m_previewing && !m_loading
                          && m_editNodeId == nodeId && m_editNodeIsDiary == diary
                          && !m_dirty && !m_editor->document()->isModified()
                          && !m_editor->isReadOnly();
    if (canReuse) {
        m_loading = true;
        m_dirty = false;
        m_contentDirty = false;
        clearEditorHighlight();
        m_editingNode = true;
        const QJsonObject data = node->data;
        if (m_titleEdit) {
            m_titleEdit->setReadOnly(false);
            m_titleEdit->setEnabled(true);
            m_titleEdit->setText(data.value("title").toString());
        }
        if (diary) {
            m_metaRow->show();
            if (m_moodCombo) {
                m_moodCombo->setEnabled(true);
                const int mi = m_moodCombo->findText(data.value("mood").toString());
                m_moodCombo->setCurrentIndex(mi >= 0 ? mi : 0);
            }
            if (m_tagsEdit) {
                m_tagsEdit->setEnabled(true);
                m_tagsEdit->setReadOnly(false);
                m_tagsEdit->setText(data.value("tags").toString());
            }
        } else {
            m_metaRow->hide();
        }
        if (m_fmtBar)
            m_fmtBar->setEnabled(!m_previewing);
        m_editor->setReadOnly(false);
        m_loading = false;
        updateEditorHeader();
        updateWordCount();
        updateFormatButtons();
        if (m_saveState)
            m_saveState->clear();
        if (diary && m_calendar) {
            const QDate d = node->diaryDate();
            if (d.isValid())
                m_calendar->setSelectedDate(d);
        }
        selectTreeNode(diary, nodeId);
        m_editor->setFocus();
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

void MainWindow::handleTreeDrop(bool diary, const QStringList &nodeIds, const QString &targetId)
{
    TreeStore *store = storeFor(diary);
    if (!store || nodeIds.isEmpty())
        return;
    if (m_editingNode && !m_previewing)
        flushSave();
    const QString dest = targetId.isEmpty() ? store->root : targetId;
    if (!store->get(dest))
        return;
    // 去重并剔除被同批拖动的祖先所包含的后代，避免次序影响移动
    QSet<QString> moving;
    for (const QString &id : nodeIds) {
        if (store->get(id) && id != store->root)
            moving.insert(id);
    }
    QStringList ordered;
    for (const QString &id : nodeIds) {
        if (!moving.contains(id))
            continue;
        bool covered = false;
        for (const QString &other : moving) {
            if (other != id && store->isDescendant(id, other)) {
                covered = true;
                break;
            }
        }
        if (!covered)
            ordered.append(id);
    }
    int moved = 0;
    for (const QString &id : ordered) {
        if (store->move(id, dest))
            ++moved;
    }
    if (moved == 0) {
        showTransientHint(QStringLiteral("不能移动到该位置（已在此层或构成循环）"));
        return;
    }
    store->save();
    rebuildTree(diary);
    if (!ordered.isEmpty())
        selectTreeNode(diary, ordered.last());
    if (m_vaultTimer && !m_vaultTimer->isActive())
        m_vaultTimer->start();
    showTransientHint(QStringLiteral("已迁移 %1 项").arg(moved));
}

QString MainWindow::pickDirectoryDialog(bool diary, const QString &excludeId)
{
    TreeStore *store = storeFor(diary);
    if (!store)
        return QString();
    QDialog dlg(this);
    dlg.setWindowTitle(QStringLiteral("选择目标目录"));
    dlg.resize(420, 440);
    auto *vl = new QVBoxLayout(&dlg);
    vl->setContentsMargins(12, 12, 12, 10);
    vl->setSpacing(8);
    auto *hint = new QLabel(QStringLiteral("选择文件/目录要迁移到的位置（可拖放或直接点选）："), &dlg);
    hint->setObjectName("hint");
    vl->addWidget(hint);
    auto *filter = new QLineEdit(&dlg);
    filter->setObjectName("search");
    filter->setPlaceholderText(QStringLiteral("筛选目录名称…"));
    vl->addWidget(filter);
    auto *tree = new QTreeWidget(&dlg);
    tree->setObjectName("dirPickerTree");
    tree->setHeaderHidden(true);
    tree->setIndentation(16);
    tree->setRootIsDecorated(true);
    const QString kRootId = QStringLiteral("__ROOT__");
    auto *rootItem = new QTreeWidgetItem(tree);
    rootItem->setText(0, QStringLiteral("📁 ") + store->get(store->root)->name + QStringLiteral("（根目录）"));
    rootItem->setData(0, Qt::UserRole, kRootId);
    QTreeWidgetItem *defaultItem = rootItem;
    std::function<QTreeWidgetItem *(QTreeWidgetItem *, const QString &)> build =
        [&](QTreeWidgetItem *parentItem, const QString &pid) -> QTreeWidgetItem * {
        QTreeWidgetItem *found = nullptr;
        for (TreeNode *n : store->children(pid)) {
            auto *it = new QTreeWidgetItem(parentItem);
            it->setData(0, Qt::UserRole, n->id);
            it->setText(0, (n->kind == QLatin1String("folder") ? QStringLiteral("📁 ")
                                                               : QStringLiteral("📄 ")) + n->name);
            it->setToolTip(0, store->pathOf(n->id).join(QStringLiteral(" / ")));
            const bool invalid = !excludeId.isEmpty()
                                 && (n->id == excludeId || store->isDescendant(n->id, excludeId));
            if (invalid)
                it->setFlags(it->flags() & ~Qt::ItemIsEnabled & ~Qt::ItemIsSelectable);
            build(it, n->id);
            if (!defaultItem && !invalid && n->kind == QLatin1String("folder"))
                defaultItem = it;
        }
        return found;
    };
    build(rootItem, store->root);
    tree->expandAll();
    // 默认选中当前要迁移项所在的父目录
    if (!excludeId.isEmpty()) {
        TreeNode *src = store->get(excludeId);
        if (src && !src->parent.isEmpty() && src->parent != store->root) {
            for (int i = 0; i < tree->topLevelItemCount(); ++i) {
                std::function<QTreeWidgetItem *(QTreeWidgetItem *)> walk =
                    [&](QTreeWidgetItem *it) -> QTreeWidgetItem * {
                    if (it->data(0, Qt::UserRole).toString() == src->parent)
                        return it;
                    for (int j = 0; j < it->childCount(); ++j) {
                        if (auto *r = walk(it->child(j)))
                            return r;
                    }
                    return nullptr;
                };
                if (auto *f = walk(tree->topLevelItem(i))) {
                    defaultItem = f;
                    break;
                }
            }
        }
    }
    tree->setCurrentItem(defaultItem);
    tree->scrollToItem(defaultItem);
    vl->addWidget(tree, 1);
    auto *btns = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, Qt::Horizontal, &dlg);
    connect(btns, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(btns, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    vl->addWidget(btns);
    connect(filter, &QLineEdit::textChanged, &dlg, [tree](const QString &kw) {
        const QString key = kw.trimmed();
        std::function<void(QTreeWidgetItem *, bool)> apply = [&](QTreeWidgetItem *it, bool parentMatch) {
            const bool self = key.isEmpty() || it->text(0).contains(key, Qt::CaseInsensitive);
            const bool keep = key.isEmpty() || self || parentMatch;
            int visibleKids = 0;
            for (int i = 0; i < it->childCount(); ++i) {
                apply(it->child(i), keep && self);
                if (!it->child(i)->isHidden())
                    ++visibleKids;
            }
            it->setHidden(!keep && visibleKids == 0);
            if (!key.isEmpty() && (self || visibleKids))
                it->setExpanded(true);
        };
        for (int i = 0; i < tree->topLevelItemCount(); ++i)
            apply(tree->topLevelItem(i), false);
    });
    if (dlg.exec() != QDialog::Accepted)
        return QString();
    QTreeWidgetItem *sel = tree->currentItem();
    if (!sel || !(sel->flags() & Qt::ItemIsEnabled))
        return QString();
    const QString id = sel->data(0, Qt::UserRole).toString();
    return id == kRootId ? QStringLiteral("") : id;
}

void MainWindow::moveNodeDialog(bool diary, const QString &nodeId)
{
    TreeStore *store = storeFor(diary);
    TreeNode *n = store->get(nodeId);
    if (!n || n->id == store->root)
        return;
    // 若树中多选了多个节点，一并迁移
    QTreeWidget *tw = diary ? m_diaryTree : m_docTree;
    QStringList ids;
    if (tw && tw->selectedItems().size() > 1) {
        for (QTreeWidgetItem *it : tw->selectedItems()) {
            const QString id = it->data(0, Qt::UserRole).toString();
            if (!id.isEmpty() && store->get(id) && id != store->root)
                ids.append(id);
        }
    }
    if (ids.isEmpty())
        ids.append(nodeId);
    const QString target = pickDirectoryDialog(diary, ids.size() == 1 ? ids.first() : QString());
    if (target.isNull())
        return;   // 用户取消
    if (m_editingNode && !m_previewing)
        flushSave();
    int moved = 0;
    for (const QString &id : ids) {
        if (id == target || store->isDescendant(target, id))
            continue;
        if (store->move(id, target))
            ++moved;
    }
    if (moved == 0) {
        message(QStringLiteral("提示"), QStringLiteral("不能移动到该目录（已在其中或构成循环）。"));
        return;
    }
    store->save();
    rebuildTree(diary);
    selectTreeNode(diary, ids.last());
    if (m_vaultTimer && !m_vaultTimer->isActive())
        m_vaultTimer->start();
    showTransientHint(QStringLiteral("已迁移 %1 项").arg(moved));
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
        const int selCount = tw->selectedItems().size();
        if (selCount > 1) {
            menu->addAction(QStringLiteral("迁移选中的 %1 项到目录…").arg(selCount),
                            [this, diary, id]() { moveNodeDialog(diary, id); });
            menu->addSeparator();
        }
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
        menu->addAction(QStringLiteral("选择目录迁移…"), [this, diary, id]() { moveNodeDialog(diary, id); });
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
    bar->setMinimumWidth(0);
    // 不把格式栏按钮总宽度强加给窗口最小宽度，便于窄屏下侧栏保持自适应宽度
    bar->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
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
    auto *tblPropsBtn = makeButton(QStringLiteral("表格属性"), "fmtTableProps",
                                   QStringLiteral("设置光标所在表格的宽度、行高、边框磅值与颜色（Ctrl+Shift+T 后可调整）"), bar);
    auto *codeBtn = makeButton(QStringLiteral("代码块"), "fmtCode", QStringLiteral("插入代码块"), bar);
    auto *mdCodeBtn = makeButton(QStringLiteral("MD代码"), "fmtMdCode",
                                 QStringLiteral("将选中的代码/配置一键修饰为 Markdown 代码块，自动识别语言（Ctrl+Shift+M）"), bar);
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
    l->addWidget(tblPropsBtn);
    l->addWidget(codeBtn);
    l->addWidget(mdCodeBtn);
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
    connect(tblPropsBtn, &QPushButton::clicked, this, [this]() { tablePropertiesDialog(); });
    connect(codeBtn, &QPushButton::clicked, this, [this]() { insertCodeBlockAction(); });
    connect(mdCodeBtn, &QPushButton::clicked, this, [this]() { decorateSelectionAsMarkdownCode(); });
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
        QDate d = node->diaryDate();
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
    m_contentDirty = false;
    clearEditorHighlight();
    cancelFormatBrush();
    hideLoadMask();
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
    m_contentDirty = false;
    clearEditorHighlight();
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
    // 大文档加载优化：
    //   1) 超过阈值时先显示加载遮罩并让出一次事件循环，避免点击后界面“假死转圈”无反馈；
    //   2) 加载期间关闭重绘与撤销记录，setHtml 不再边解析边排版/记录整篇撤销命令，实测耗时降到约 1/3；
    //   3) 完成后恢复撤销能力并标记文档未修改。
    const int kBigDocBytes = 512 * 1024;
    QTextDocument *doc = m_editor->document();
    auto maskText = [](int bytes) {
        return QStringLiteral("正在打开大文档（约 %1 MB）…")
            .arg(QString::number(bytes / 1048576.0, 'f', 1));
    };
    if (m_mdMode) {
        const QString plain = data.value("content").toString();
        if (plain.size() > kBigDocBytes)
            showLoadMask(maskText(plain.size()));
        m_editor->setUpdatesEnabled(false);
        doc->setUndoRedoEnabled(false);
        m_editor->setPlainText(plain);
        m_editor->setPlaceholderText(QStringLiteral("支持 Markdown：# 标题、- 列表、**加粗**、`代码`、```代码块```"));
        doc->setModified(false);
        doc->setUndoRedoEnabled(true);
        m_editor->setUpdatesEnabled(true);
        hideLoadMask();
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
        if (html.size() > kBigDocBytes)
            showLoadMask(maskText(html.size()));
        m_editor->setUpdatesEnabled(false);
        doc->setUndoRedoEnabled(false);
        if (html.isEmpty())
            m_editor->clear();
        else
            m_editor->setHtml(html);
        m_editor->setPlaceholderText(diary ? QStringLiteral("写下今天发生的事…") : QStringLiteral("开始写文档…"));
        doc->setModified(false);
        doc->setUndoRedoEnabled(true);
        m_editor->setUpdatesEnabled(true);
        hideLoadMask();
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
        QDate d = node->diaryDate();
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

// 表格属性编辑对话框（插入表格 / 修改已有表格共用）
static bool editTableStyleProps(QWidget *parent, TableStyleProps &p)
{
    QDialog dlg(parent);
    dlg.setWindowTitle(QStringLiteral("表格属性"));
    dlg.setMinimumWidth(340);
    auto *form = new QFormLayout(&dlg);
    form->setLabelAlignment(Qt::AlignRight);
    form->setHorizontalSpacing(14);
    form->setVerticalSpacing(9);
    form->setContentsMargins(18, 16, 18, 16);

    auto *widthType = new QComboBox(&dlg);
    widthType->addItem(QStringLiteral("百分比 (%)"), 1);
    widthType->addItem(QStringLiteral("固定宽度 (px)"), 0);
    widthType->setCurrentIndex(p.percentWidth ? 0 : 1);

    auto *widthSpin = new QDoubleSpinBox(&dlg);
    widthSpin->setDecimals(1);
    widthSpin->setSingleStep(5);
    auto syncWidth = [&]() {
        if (widthType->currentIndex() == 0) {
            widthSpin->setRange(10, 100);
            widthSpin->setSuffix(QStringLiteral(" %"));
            widthSpin->setValue(qBound(10.0, p.widthValue, 100.0));
        } else {
            widthSpin->setRange(80, 4000);
            widthSpin->setSuffix(QStringLiteral(" px"));
            widthSpin->setValue(qBound(80.0, p.widthValue, 4000.0));
        }
    };
    syncWidth();
    QObject::connect(widthType, QOverload<int>::of(&QComboBox::currentIndexChanged), &dlg, [&](int) {
        p.widthValue = widthSpin->value();
        syncWidth();
    });

    auto *borderSpin = new QDoubleSpinBox(&dlg);
    borderSpin->setRange(0, 24);
    borderSpin->setDecimals(2);
    borderSpin->setSingleStep(0.25);
    borderSpin->setSuffix(QStringLiteral(" pt"));
    borderSpin->setToolTip(QStringLiteral("0 表示无边框；支持 0.5、1.5 等小数磅值"));
    borderSpin->setValue(p.borderPt);

    auto *styleCombo = new QComboBox(&dlg);
    static const char *const kBorderStyles[] = {
        "无", "点线", "虚线", "实线", "双线", "点划线", "双点划线", "凹槽", "凸脊", "内嵌", "外凸"
    };
    for (int i = 0; i <= QTextFrameFormat::BorderStyle_Outset; ++i)
        styleCombo->addItem(QString::fromUtf8(kBorderStyles[i]), i);
    styleCombo->setCurrentIndex(qBound(0, p.borderStyle, int(QTextFrameFormat::BorderStyle_Outset)));

    auto *colorBtn = new QPushButton(&dlg);
    colorBtn->setObjectName("tool");
    QColor borderColor(p.borderColor);
    if (!borderColor.isValid())
        borderColor = QColor(QStringLiteral("#808080"));
    auto refreshColor = [&]() {
        colorBtn->setText(borderColor.name(QColor::HexRgb).toUpper());
        colorBtn->setStyleSheet(QStringLiteral("background:%1;color:%2;")
                                    .arg(borderColor.name(QColor::HexRgb),
                                         borderColor.lightness() < 128 ? QStringLiteral("#ffffff")
                                                                       : QStringLiteral("#222222")));
    };
    refreshColor();
    QObject::connect(colorBtn, &QPushButton::clicked, &dlg, [&]() {
        QColor c = QColorDialog::getColor(borderColor, &dlg, QStringLiteral("选择边框颜色"));
        if (c.isValid()) {
            borderColor = c;
            refreshColor();
        }
    });

    auto *padSpin = new QDoubleSpinBox(&dlg);
    padSpin->setRange(0, 40);
    padSpin->setDecimals(1);
    padSpin->setSingleStep(1);
    padSpin->setSuffix(QStringLiteral(" px"));
    padSpin->setValue(p.cellPaddingPx);

    auto *rowSpin = new QDoubleSpinBox(&dlg);
    rowSpin->setRange(0, 600);
    rowSpin->setDecimals(1);
    rowSpin->setSingleStep(4);
    rowSpin->setSpecialValueText(QStringLiteral("自动"));
    rowSpin->setSuffix(QStringLiteral(" px"));
    rowSpin->setValue(p.minRowHeightPx);

    auto *fixedChk = new QCheckBox(QStringLiteral("固定行高（超出内容裁剪，否则为最小行高）"), &dlg);
    fixedChk->setChecked(p.fixedRowHeight);

    form->addRow(QStringLiteral("表格宽度："), widthType);
    form->addRow(QStringLiteral("宽度数值："), widthSpin);
    form->addRow(QStringLiteral("边框磅值："), borderSpin);
    form->addRow(QStringLiteral("边框样式："), styleCombo);
    form->addRow(QStringLiteral("边框颜色："), colorBtn);
    form->addRow(QStringLiteral("单元格内边距："), padSpin);
    form->addRow(QStringLiteral("行高："), rowSpin);
    form->addRow(QString(), fixedChk);

    auto *btns = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, Qt::Horizontal, &dlg);
    form->addRow(btns);
    QObject::connect(btns, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    QObject::connect(btns, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    if (dlg.exec() != QDialog::Accepted)
        return false;

    p.percentWidth = widthType->currentIndex() == 0;
    p.widthValue = widthSpin->value();
    p.borderPt = borderSpin->value();
    p.borderStyle = styleCombo->currentData().toInt();
    p.borderColor = borderColor.name(QColor::HexRgb);
    p.cellPaddingPx = padSpin->value();
    p.minRowHeightPx = rowSpin->value();
    p.fixedRowHeight = fixedChk->isChecked();
    return true;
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

    TableStyleProps props;
    if (!editTableStyleProps(this, props))
        return;

    const QString widthAttr = props.percentWidth
                                  ? QStringLiteral("%1%").arg(props.widthValue, 0, 'f', 1)
                                  : QStringLiteral("%1").arg(props.widthValue, 0, 'f', 0);
    static const char *const kCssBorder[] = {
        "none", "dotted", "dashed", "solid", "double", "dashdot", "dotdash", "groove", "ridge", "inset", "outset"
    };
    const int bs = qBound(0, props.borderStyle, int(QTextFrameFormat::BorderStyle_Outset));
    const QString cssBorder = (props.borderPt <= 0 || bs == QTextFrameFormat::BorderStyle_None)
                                  ? QStringLiteral("none")
                                  : QString::fromUtf8(kCssBorder[bs]);
    const QString htmlStyle = QStringLiteral("border-collapse:collapse;border-style:%1;border-color:%2;")
                                  .arg(cssBorder, props.borderColor);
    QString html = QStringLiteral("<table border=\"%1\" cellspacing=\"0\" cellpadding=\"%2\" width=\"%3\" style=\"%4\">")
                       .arg(props.borderPt, 0, 'f', 2)
                       .arg(props.cellPaddingPx, 0, 'f', 0)
                       .arg(widthAttr, htmlStyle);
    const QString rowStyle = props.minRowHeightPx > 0
                                 ? QStringLiteral("<p style=\"line-height:%1; -qt-line-height-type:%2;\"><br></p>")
                                       .arg(props.minRowHeightPx, 0, 'f', 0)
                                       .arg(props.fixedRowHeight ? QStringLiteral("fixed") : QStringLiteral("minimum"))
                                 : QStringLiteral("<p><br></p>");
    for (int r = 0; r < rows; ++r) {
        html += QStringLiteral("<tr>");
        for (int c = 0; c < cols; ++c) {
            if (r == 0)
                html += QStringLiteral("<td style=\"background-color:#eef2f8;font-weight:600;\">") + rowStyle
                        + QStringLiteral("</td>");
            else
                html += QStringLiteral("<td>") + rowStyle + QStringLiteral("</td>");
        }
        html += QStringLiteral("</tr>");
    }
    html += QStringLiteral("</table><p><br></p>");
    insertAtCursor(QString(), html);
}

void MainWindow::tablePropertiesDialog()
{
    if (!m_editor || m_previewing)
        return;
    if (m_mdMode) {
        showTransientHint(QStringLiteral("Markdown 源码模式请直接编辑表格语法"));
        return;
    }
    QTextTable *table = m_editor->textCursor().currentTable();
    if (!table) {
        showTransientHint(QStringLiteral("请先把光标放在表格内"));
        return;
    }
    const QTextTableFormat fmt = table->format();
    TableStyleProps p;
    p.percentWidth = fmt.width().type() != QTextLength::FixedLength;
    p.widthValue = fmt.width().rawValue();
    if (qAbs(p.widthValue) < 0.01)
        p.widthValue = 100;
    p.borderPt = fmt.border();
    p.borderStyle = fmt.borderStyle();
    p.borderColor = fmt.borderBrush().color().isValid() ? fmt.borderBrush().color().name(QColor::HexRgb)
                                                        : QStringLiteral("#808080");
    p.cellPaddingPx = fmt.cellPadding();
    QTextBlockFormat bf = table->cellAt(0, 0).firstCursorPosition().blockFormat();
    if (bf.lineHeightType() == QTextBlockFormat::FixedHeight
        || bf.lineHeightType() == QTextBlockFormat::MinimumHeight) {
        p.minRowHeightPx = bf.lineHeight(14.0, 1.0);
        p.fixedRowHeight = bf.lineHeightType() == QTextBlockFormat::FixedHeight;
    }
    if (editTableStyleProps(this, p))
        applyTableStyle(p);
}

bool MainWindow::applyTableStyle(const TableStyleProps &props)
{
    if (!m_editor || m_previewing)
        return false;
    QTextTable *table = m_editor->textCursor().currentTable();
    if (!table)
        return false;

    QTextTableFormat fmt = table->format();
    fmt.setWidth(QTextLength(props.percentWidth ? QTextLength::PercentageLength
                                                : QTextLength::FixedLength,
                             props.widthValue));
    fmt.setBorder(props.borderPt);
    fmt.setBorderStyle(static_cast<QTextFrameFormat::BorderStyle>(props.borderStyle));
    fmt.setBorderBrush(QBrush(QColor(props.borderColor)));
    fmt.setCellPadding(props.cellPaddingPx);
    fmt.setCellSpacing(0);
    fmt.setBorderCollapse(true);
    table->setFormat(fmt);

    // Qt 不序列化 table 整体高度：以各单元格段落固定/最小行高表达，toHtml 与打印均保留
    QTextBlockFormat bf;
    const int heightType = props.minRowHeightPx > 0
                               ? (props.fixedRowHeight ? QTextBlockFormat::FixedHeight
                                                       : QTextBlockFormat::MinimumHeight)
                               : QTextBlockFormat::SingleHeight;
    bf.setLineHeight(props.minRowHeightPx, heightType);
    for (int r = 0; r < table->rows(); ++r) {
        for (int c = 0; c < table->columns(); ++c) {
            QTextTableCell cell = table->cellAt(r, c);
            if (!cell.isValid())
                continue;
            QTextCursor cc = cell.firstCursorPosition();
            cc.setPosition(cell.lastCursorPosition().position(), QTextCursor::KeepAnchor);
            cc.mergeBlockFormat(bf);
        }
    }
    onEditorModified();
    return true;
}

void MainWindow::decorateSelectionAsMarkdownCode()
{
    if (!m_editor || m_previewing)
        return;
    QTextCursor cur = m_editor->textCursor();
    QString code;
    if (cur.hasSelection()) {
        code = cur.selectedText();
    } else if (m_mdMode) {
        code = cur.block().text();
    } else {
        showTransientHint(QStringLiteral("请先选中需要 MD 修饰的代码或配置内容"));
        return;
    }
    // QTextCursor::selectedText() 以 U+2029 表示段落分隔，识别语言与生成 HTML 前统一转为 \n
    code.replace(QChar::ParagraphSeparator, QLatin1Char('\n'));
    code.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    if (code.trimmed().isEmpty()) {
        showTransientHint(QStringLiteral("所选内容为空"));
        return;
    }
    const QString lang = Markdown::detectLang(code);
    if (m_mdMode) {
        // 已处于围栏代码块内时不重复包裹
        const QString before = m_editor->toPlainText().left(cur.selectionStart());
        if (before.lastIndexOf(QStringLiteral("```")) > before.lastIndexOf('\n'))
            return;
        const QString fenced = QStringLiteral("```%1\n%2\n```\n").arg(lang, code);
        cur.insertText(fenced);
        m_editor->setTextCursor(cur);
        onEditorModified();
        showTransientHint(lang.isEmpty() ? QStringLiteral("已修饰为 Markdown 代码块")
                                         : QStringLiteral("已修饰为 %1 代码块").arg(lang));
        return;
    }
    const QString html = Markdown::renderCode(code, Theme::palette(m_themeKey), lang);
    cur.insertHtml(html);
    m_editor->setTextCursor(cur);
    onEditorModified();
    showTransientHint(lang.isEmpty() ? QStringLiteral("已一键 MD 修饰")
                                     : QStringLiteral("已识别为 %1 并完成一键 MD 修饰").arg(lang));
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
