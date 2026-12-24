// 工具集：打印 / 数据整理 / 清理释放空间 / 导出目录树与图片 / 专注全屏 / 托盘锁定 / Markdown 模式切换
#include "mainwindow.h"
#include "htmlstore.h"
#include "images.h"
#include "markdown.h"
#include "theme.h"
#include "treemodel.h"
#include "vault.h"
#include "widgets.h"

#include <QAction>
#include <QApplication>
#include <QBuffer>
#include <QClipboard>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFont>
#include <QImage>
#include <QInputDialog>
#include <QJsonDocument>
#include <QMap>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QMimeData>
#include <QPrintDialog>
#include <QPrinter>
#include <QPushButton>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStandardPaths>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextFragment>
#include <QTextImageFormat>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QTimer>
#include <QUrl>
#include <functional>

namespace {

QString safePathName(const QString &name)
{
    QString s = name;
    for (QChar &c : s) {
        if (c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|')
            c = '_';
    }
    s = s.trimmed();
    if (s.isEmpty())
        s = QStringLiteral("未命名");
    return s;
}

QString uniquePath(const QString &dir, const QString &fileName)
{
    QString p = QDir(dir).filePath(fileName);
    if (!QFileInfo::exists(p))
        return p;
    QFileInfo fi(fileName);
    QString base = fi.completeBaseName();
    QString suf = fi.suffix();
    for (int i = 2; i < 100000; ++i) {
        QString cand = QDir(dir).filePath(QString("%1_%2%3").arg(base).arg(i)
                                           .arg(suf.isEmpty() ? QString() : "." + suf));
        if (!QFileInfo::exists(cand))
            return cand;
    }
    return p;
}

// 文件夹导出：Markdown 引用的本地图片复制到同名 .assets 目录并改写为相对链接
QString exportMdWithAssets(const QString &md, const QString &mdPath)
{
    static const QRegularExpression imgRe(QStringLiteral("(!\\[[^\\]]*\\]\\()([^)\\s]+)(\\))"));
    const QFileInfo mfi(mdPath);
    const QString outDir = mfi.absolutePath();
    const QString assetName = mfi.completeBaseName() + QStringLiteral(".assets");
    QMap<QString, QString> mapping;
    QRegularExpressionMatchIterator it = imgRe.globalMatch(md);
    while (it.hasNext()) {
        QRegularExpressionMatch m = it.next();
        const QString src = m.captured(2);
        if (mapping.contains(src))
            continue;
        const QString low = src.toLower();
        if (low.startsWith("http://") || low.startsWith("https://") || low.startsWith("data:")
            || low.startsWith("//"))
            continue;
        QString abs = Images::resolvePath(src);
        if (abs.isEmpty())
            continue;
        if (!QDir().mkpath(QDir(outDir).filePath(assetName)))
            continue;
        QString fileName = QFileInfo(abs).fileName();
        QString dst = QDir(outDir).filePath(assetName + "/" + fileName);
        if (!QFileInfo::exists(dst))
            QFile::copy(abs, dst);
        if (QFileInfo::exists(dst))
            mapping.insert(src, assetName + "/" + fileName);
    }
    if (mapping.isEmpty())
        return md;
    QString out;
    int last = 0;
    it = imgRe.globalMatch(md);
    while (it.hasNext()) {
        QRegularExpressionMatch m = it.next();
        out += md.mid(last, m.capturedStart() - last);
        const QString src = m.captured(2);
        out += m.captured(1) + mapping.value(src, src) + m.captured(3);
        last = m.capturedEnd();
    }
    out += md.mid(last);
    return out;
}

QString htmlToMarkdownText(const QString &html)
{
    QTextDocument doc;
    doc.setHtml(html);
    QString out;
    for (QTextBlock b = doc.begin(); b.isValid(); b = b.next()) {
        QString line;
        for (QTextBlock::iterator it = b.begin(); !it.atEnd(); ++it) {
            const QTextFragment fr = it.fragment();
            if (!fr.isValid())
                continue;
            if (fr.charFormat().isImageFormat()) {
                line += QStringLiteral("![](%1)").arg(fr.charFormat().toImageFormat().name());
            } else {
                line += fr.text();
            }
        }
        int lvl = b.blockFormat().headingLevel();
        if (lvl >= 1 && lvl <= 6 && !line.trimmed().isEmpty())
            line = QString(lvl, '#') + " " + line;
        else if (b.blockFormat().indent() > 0 && !line.trimmed().isEmpty())
            line = "    " + line;
        if (line.trimmed().isEmpty()) {
            if (!out.endsWith("\n\n"))
                out += "\n";
        } else {
            out += line + "\n\n";
        }
    }
    return out.trimmed() + "\n";
}

QString htmlForPrint(const QString &html)
{
    if (html.isEmpty())
        return html;
    static const QRegularExpression segRe(QStringLiteral("(<style\\b[^>]*>.*?</style>|style\\s*=\\s*\"[^\"]*\"|style\\s*=\\s*'[^']*')"),
                                          QRegularExpression::CaseInsensitiveOption | QRegularExpression::DotMatchesEverythingOption);
    static const QRegularExpression pxRe(QStringLiteral("(?<![\\w.])(-?\\d+(?:\\.\\d+)?)px\\b"));
    QString out;
    int last = 0;
    QRegularExpressionMatchIterator it = segRe.globalMatch(html);
    while (it.hasNext()) {
        QRegularExpressionMatch m = it.next();
        out += html.mid(last, m.capturedStart() - last);
        const QString seg = m.captured(0);
        QString rep;
        int p = 0;
        QRegularExpressionMatchIterator it2 = pxRe.globalMatch(seg);
        while (it2.hasNext()) {
            QRegularExpressionMatch m2 = it2.next();
            rep += seg.mid(p, m2.capturedStart() - p);
            double v = m2.captured(1).toDouble();
            rep += (v == 0 ? QStringLiteral("0pt") : QString::number(v * 0.75) + QStringLiteral("pt"));
            p = m2.capturedEnd();
        }
        rep += seg.mid(p);
        out += rep;
        last = m.capturedEnd();
    }
    out += html.mid(last);
    return out;
}

void capDocImages(QTextDocument *doc, int maxWidth)
{
    if (!doc)
        return;
    for (QTextBlock b = doc->begin(); b.isValid(); b = b.next()) {
        for (QTextBlock::iterator it = b.begin(); !it.atEnd(); ++it) {
            QTextFragment fr = it.fragment();
            if (!fr.isValid() || !fr.charFormat().isImageFormat())
                continue;
            QTextImageFormat f = fr.charFormat().toImageFormat();
            int w = int(f.width());
            int h = int(f.height());
            if (w > maxWidth && w > 0) {
                int nh = qMax(1, h * maxWidth / w);
                f.setWidth(maxWidth);
                f.setHeight(nh);
                QTextCursor c(doc);
                c.setPosition(fr.position());
                c.setPosition(fr.position() + fr.length(), QTextCursor::KeepAnchor);
                c.setCharFormat(f);
            }
        }
    }
}

QString embedImagesForExport(const QString &html)
{
    static const QRegularExpression re(QStringLiteral("(<img\\b[^>]*\\bsrc\\s*=\\s*\")([^\"]+)(\")"),
                                       QRegularExpression::CaseInsensitiveOption);
    QString out;
    int last = 0;
    QRegularExpressionMatchIterator it = re.globalMatch(html);
    while (it.hasNext()) {
        QRegularExpressionMatch m = it.next();
        out += html.mid(last, m.capturedStart() - last);
        QString src = m.captured(2);
        QString rep = src;
        if (!src.startsWith("data:") && !src.startsWith("http")) {
            QString p = Images::resolvePath(src);
            if (!p.isEmpty()) {
                QFile f(p);
                if (f.open(QIODevice::ReadOnly)) {
                    QByteArray raw = f.readAll();
                    QString ext = QFileInfo(p).suffix().toLower();
                    QString mime = "image/png";
                    if (ext == "jpg" || ext == "jpeg") mime = "image/jpeg";
                    else if (ext == "gif") mime = "image/gif";
                    else if (ext == "bmp") mime = "image/bmp";
                    else if (ext == "webp") mime = "image/webp";
                    rep = QString("data:%1;base64,%2").arg(mime, QString::fromLatin1(raw.toBase64()));
                }
            }
        }
        out += m.captured(1) + rep + m.captured(3);
        last = m.capturedEnd();
    }
    out += html.mid(last);
    return out;
}

} // namespace

// ============================================================ 启动整理（兼容旧数据）

void MainWindow::optimizeStoredData()
{
    for (TreeStore *st : {m_doc, m_diary}) {
        if (!st)
            continue;
        bool any = false;
        const QStringList ids = st->nodes.keys();
        for (const QString &id : ids) {
            TreeNode *n = st->get(id);
            if (!n)
                continue;
            QJsonObject d = n->data;
            bool changed = false;
            QJsonValue hv = d.value("content_html");
            if (hv.isString()) {
                QString h = hv.toString();
                if (h.size() >= 60 * 1024 && !HtmlStore::isPacked(h)) {
                    QString packed = HtmlStore::pack(h);
                    if (packed != h) {
                        d.insert("content_html", packed);
                        changed = true;
                    }
                }
            }
            // 历史版本内嵌的大附件（orig_b64 >= 64KB）释放到 原文件/ 目录
            QString b64 = d.value("orig_b64").toString();
            if (!b64.isEmpty() && b64.size() * 3LL / 4 >= 64 * 1024) {
                QString title = d.value("title").toString();
                if (title.isEmpty())
                    title = n->name;
                QString ext = d.value("ext").toString();
                if (ext.isEmpty() || !ext.startsWith('.'))
                    ext = ext.isEmpty() ? QStringLiteral(".bin") : "." + ext;
                QString dir = QDir(m_paths.workDir).filePath(QStringLiteral("原文件"));
                if (QDir().mkpath(dir)) {
                    QString dst = uniquePath(dir, safePathName(title) + ext);
                    QSaveFile sf(dst);
                    sf.setDirectWriteFallback(true);
                    if (sf.open(QIODevice::WriteOnly)) {
                        QByteArray raw = QByteArray::fromBase64(b64.toLatin1());
                        sf.write(raw);
                        if (sf.commit()) {
                            d.insert("orig_path", QStringLiteral("原文件/") + QFileInfo(dst).fileName());
                            d.insert("orig_size", (double)raw.size());
                            d.insert("orig_b64", QString());
                            changed = true;
                        }
                    }
                }
            }
            if (changed) {
                st->setData(id, d);
                any = true;
            }
        }
        if (any)
            st->save(true, true);
    }
}

// ============================================================ 导航 / 全屏 / 托盘

void MainWindow::gotoAdjacentDay(int delta)
{
    if (!m_diary)
        return;
    if (m_module != QLatin1String("diary"))
        goModule(QStringLiteral("diary"));
    if (m_editingNode && !m_previewing)
        flushSave();
    QDate base;
    if (TreeNode *n = currentNode(); n && m_editNodeIsDiary)
        base = QDate::fromString(n->name, "yyyy-MM-dd");
    if (!base.isValid() && m_calendar)
        base = m_calendar->selectedDate();
    if (!base.isValid())
        base = QDate::currentDate();
    newDiaryForDate(base.addDays(delta), true);
}

void MainWindow::toggleFocusFullscreen()
{
    if (m_focusFs) {
        m_focusFs = false;
        setWindowState(windowState() & ~Qt::WindowFullScreen);
        showNormal();
        for (QWidget *w : m_fsHidden) {
            if (w)
                w->show();
        }
        m_fsHidden.clear();
        if (m_diarySidebar) m_diarySidebar->setVisible(m_module == QLatin1String("diary"));
        if (m_docSidebar) m_docSidebar->setVisible(m_module == QLatin1String("doc"));
        updateNavButtons();
        return;
    }
    m_focusFs = true;
    m_fsHidden.clear();
    const QList<QWidget *> all = {m_titleBar, m_menuBar, m_navBar, m_diarySidebar, m_docSidebar};
    for (QWidget *w : all) {
        if (w && w->isVisible()) {
            m_fsHidden.append(w);
            w->hide();
        }
    }
    showFullScreen();
}

void MainWindow::lockToTray()
{
    if (m_saveTimer && m_saveTimer->isActive())
        m_saveTimer->stop();
    flushSave();
    QString err;
    // 关闭窗口（隐藏到托盘）时备份一次：等本次加密写回完成后生成快照，仅保留最近 3 份
    m_backupAfterVault = true;
    // 后台线程加密写回：避免隐藏窗口时同步 PBKDF2 / 大文件打包卡住界面；退出时会等待写盘完成
    commitVault(&err);
    hide();
}

void MainWindow::quitApp()
{
    m_reallyQuit = true;
    close();
}

void MainWindow::expandActiveTree(bool expand)
{
    QTreeWidget *tw = (m_module == QLatin1String("doc")) ? m_docTree : m_diaryTree;
    if (!tw) {
        tw = activeIsDiary() ? m_diaryTree : m_docTree;
    }
    if (!tw)
        return;
    if (expand)
        tw->expandAll();
    else
        tw->collapseAll();
}

void MainWindow::refreshCurrentView()
{
    if (m_editingNode && !m_previewing)
        flushSave();
    rebuildTree(true);
    rebuildTree(false);
    refreshAllViews();
    if (m_editingNode && !m_editNodeId.isEmpty()) {
        bool diary = m_editNodeIsDiary;
        if (TreeNode *n = (diary ? m_diary : m_doc)->get(m_editNodeId))
            openNode(diary, n);
    }
}

// ============================================================ Markdown 模式 / 粘贴图片

void MainWindow::toggleMarkdownMode()
{
    if (!m_editor || !m_editingNode) {
        message(QStringLiteral("提示"), QStringLiteral("请先打开一篇文档。"));
        return;
    }
    if (m_editNodeIsDiary) {
        message(QStringLiteral("提示"), QStringLiteral("日记固定为富文本格式；Markdown 模式适用于文档。"));
        return;
    }
    TreeNode *n = currentNode();
    if (!n)
        return;
    if (m_previewing)
        leaveMarkdownPreview();
    if (m_saveTimer && m_saveTimer->isActive())
        m_saveTimer->stop();
    saveCurrentNode();
    n = currentNode();
    if (!n)
        return;
    QJsonObject d = n->data;
    const bool wasMd = m_mdMode;
    if (!wasMd) {
        QString html = d.value("content_html").toString();
        if (HtmlStore::isPacked(html))
            html = HtmlStore::unpack(html);
        QString md = html.isEmpty() ? d.value("content").toString() : htmlToMarkdownText(html);
        d.insert("md", true);
        d.insert("content", md);
        d.insert("content_html", QString());
        if (d.value("ext").toString().compare(".md", Qt::CaseInsensitive) != 0)
            d.insert("ext", ".md");
    } else {
        QString md = d.value("content").toString();
        QHash<QString, QString> pal = Theme::palette(m_themeKey);
        d.insert("md", false);
        d.insert("content_html", Markdown::renderMarkdown(md, pal));
        if (d.value("ext").toString().compare(".md", Qt::CaseInsensitive) == 0)
            d.insert("ext", ".txt");
    }
    d.insert("updatedAt", (double)QDateTime::currentMSecsSinceEpoch());
    m_doc->setData(n->id, d);
    m_doc->save();
    openNode(false, m_doc->get(n->id));
    if (m_saveState)
        m_saveState->setText(wasMd ? QStringLiteral("已转为富文本模式") : QStringLiteral("已切换为 Markdown 模式"));
    if (m_vaultTimer && !m_vaultTimer->isActive())
        m_vaultTimer->start();
}

void MainWindow::pasteImageFromClipboard()
{
    if (!m_editor || !m_editingNode || m_previewing) {
        message(QStringLiteral("提示"), QStringLiteral("请先打开一篇日记或文档（编辑状态）再粘贴图片。"));
        return;
    }
    const QMimeData *md = QApplication::clipboard()->mimeData();
    if (md) {
        if (md->hasImage() && !md->hasUrls()) {
            QImage img = qvariant_cast<QImage>(md->imageData());
            if (img.isNull())
                img = QImage(md->imageData().toByteArray());
            if (!img.isNull()) {
                if (m_mdMode) {
                    QString saved = Images::saveQImage(img);
                    if (!saved.isEmpty())
                        insertAtCursor(QStringLiteral("![](%1)").arg(Images::relPath(saved)));
                } else {
                    m_editor->insertImageData(img);
                    onEditorModified();
                }
                if (m_saveState)
                    m_saveState->setText(QStringLiteral("已粘贴图片"));
                return;
            }
        }
        if (md->hasUrls()) {
            bool any = false;
            for (const QUrl &u : md->urls()) {
                if (!u.isLocalFile() || !Images::isImageFile(u.toLocalFile()))
                    continue;
                if (m_mdMode) {
                    QString saved = Images::importFile(u.toLocalFile());
                    if (!saved.isEmpty())
                        insertAtCursor(QStringLiteral("![](%1)").arg(Images::relPath(saved)));
                } else {
                    m_editor->insertImageFile(u.toLocalFile());
                    onEditorModified();
                }
                any = true;
            }
            if (any)
                return;
        }
    }
    message(QStringLiteral("提示"),
            QStringLiteral("剪贴板里没有图片。\n\n截图或复制图片后，直接在正文里按 Ctrl+V 即可粘贴。"));
}

// ============================================================ 打印

void MainWindow::printCurrentDocument()
{
    if (!m_editor || !m_editingNode) {
        message(QStringLiteral("提示"), QStringLiteral("当前没有打开的日记或文档。"));
        return;
    }
    if (m_editingNode && !m_previewing)
        flushSave();
    TreeNode *node = currentNode();
    QString name = node ? node->name : QString();
    QString title = m_titleEdit ? m_titleEdit->text().trimmed() : QString();
    if (title.isEmpty())
        title = name.isEmpty() ? QStringLiteral("无标题") : name;

    QString body;
    if (m_previewing)
        body = m_editor->toHtml();
    else if (m_mdMode)
        body = Markdown::renderMarkdown(m_editor->toPlainText(), Theme::palette(m_themeKey));
    else
        body = m_editor->toHtml();
    body = htmlForPrint(body);

    QStringList meta;
    if (m_mdMode)
        meta << QStringLiteral("Markdown");
    if (m_editNodeIsDiary) {
        QDate d = QDate::fromString(name, "yyyy-MM-dd");
        if (d.isValid()) {
            static const char *wd[] = {"星期一", "星期二", "星期三", "星期四", "星期五", "星期六", "星期日"};
            meta << QStringLiteral("%1 %2").arg(name, QString::fromUtf8(wd[qBound(0, d.dayOfWeek() - 1, 6)]));
        } else if (!name.isEmpty()) {
            meta << name;
        }
        QString tags = m_tagsEdit ? m_tagsEdit->text().trimmed() : QString();
        if (!tags.isEmpty())
            meta << QStringLiteral("标签：%1").arg(tags);
    } else {
        meta << QStringLiteral("文档");
    }

    QTextDocument doc;
    doc.setDocumentMargin(36);
    doc.setDefaultFont(QFont(QStringLiteral("Microsoft YaHei"), 11));
    doc.setHtml(QStringLiteral("<h2 style=\"margin:0 0 8pt 0;font-size:18pt;font-weight:600;\">%1</h2>"
                               "<p style=\"color:#6b6b6b;margin:0 0 10pt 0;font-size:10pt;\">%2</p>"
                               "<hr>%3")
                    .arg(title.toHtmlEscaped(), meta.join(QStringLiteral("　")).toHtmlEscaped(), body));
    capDocImages(&doc, 620);
    doc.setMetaInformation(QTextDocument::DocumentTitle, title);

    QPrinter printer(QPrinter::HighResolution);
    printer.setDocName(title);
    QPrintDialog dlg(&printer, this);
    dlg.setWindowTitle(QStringLiteral("打印 - %1").arg(title));
    if (dlg.exec() == QDialog::Accepted)
        doc.print(&printer);
}

// ============================================================ 导出目录树 / 文档图片

void MainWindow::exportFolderTreeDialog()
{
    bool diary = true;
    if (m_module == QLatin1String("doc"))
        diary = false;
    else if (m_module != QLatin1String("diary"))
        diary = activeIsDiary();
    TreeStore *store = storeFor(diary);
    if (!store)
        return;
    if (m_editingNode && !m_previewing)
        flushSave();

    // 只弹一次目录选择：导出当前选中的文件夹；未选中文件夹时导出全部（根目录）
    QString nodeId = store->root;
    QString scopeLabel = QStringLiteral("全部");
    QTreeWidget *tw = diary ? m_diaryTree : m_docTree;
    if (tw && tw->currentItem()) {
        QString cid = tw->currentItem()->data(0, Qt::UserRole).toString();
        QString kind = tw->currentItem()->data(0, Qt::UserRole + 1).toString();
        if (kind == QLatin1String("folder") && !cid.isEmpty() && store->get(cid)) {
            nodeId = cid;
            scopeLabel = store->get(cid)->name;
        }
    }
    const QString root = QFileDialog::getExistingDirectory(
        this, QStringLiteral("选择导出到的文件夹（导出：%1）").arg(scopeLabel),
        QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation));
    if (root.isEmpty())
        return;
    exportFolderTree(diary, nodeId, root);
}

void MainWindow::exportFolderDialog(bool diary, const QString &nodeId)
{
    TreeStore *store = storeFor(diary);
    TreeNode *node = store ? store->get(nodeId) : nullptr;
    if (!node)
        return;
    if (m_editingNode && !m_previewing)
        flushSave();
    const QString root = QFileDialog::getExistingDirectory(
        this, QStringLiteral("选择导出到的文件夹（导出：%1）").arg(node->name),
        QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation));
    if (root.isEmpty())
        return;
    exportFolderTree(diary, nodeId, root);
}

void MainWindow::exportFolderTree(bool diary, const QString &nodeId, const QString &outRootDir)
{
    TreeStore *store = storeFor(diary);
    TreeNode *node = store ? store->get(nodeId) : nullptr;
    if (!node)
        return;
    QString outRoot = QDir(outRootDir).filePath(safePathName(node->name));
    if (!QDir().mkpath(outRoot)) {
        message(QStringLiteral("导出失败"), QStringLiteral("无法创建导出目录：\n%1").arg(QDir::toNativeSeparators(outRoot)));
        return;
    }
    int exported = 0, failed = 0;
    QApplication::setOverrideCursor(Qt::WaitCursor);
    std::function<void(TreeNode *, const QString &)> exportDoc = [&](TreeNode *c, const QString &dir) {
        const QJsonObject d = c->data;
        QString title = d.value("title").toString();
        if (title.isEmpty())
            title = c->name;
        title = safePathName(title);

        // 1) 原始文件优先原样导出
        QString orig = d.value("orig_path").toString();
        if (!orig.isEmpty()) {
            QString cand = orig;
            if (QFileInfo(cand).isRelative())
                cand = QDir(m_paths.workDir).filePath(orig);
            if (QFileInfo::exists(cand)) {
                QString ext = d.value("ext").toString().trimmed();
                if (ext.isEmpty())
                    ext = QFileInfo(cand).suffix().isEmpty() ? QString() : "." + QFileInfo(cand).suffix();
                else if (!ext.startsWith('.'))
                    ext = "." + ext;
                QString target = uniquePath(dir, title + ext);
                if (QFile::copy(cand, target)) {
                    ++exported;
                    return;
                }
            }
        }

        QString html = d.value("content_html").toString();
        if (HtmlStore::isPacked(html))
            html = HtmlStore::unpack(html);
        const bool md = !diary && (d.value("md").toBool() || d.value("ext").toString().compare(".md", Qt::CaseInsensitive) == 0);
        const QString content = d.value("content").toString();
        QByteArray bytes;
        QString ext;
        if (md) {
            QString mdOut = content;
            if (!title.isEmpty() && !mdOut.startsWith("# "))
                mdOut = QStringLiteral("# %1\n\n").arg(title) + mdOut;
            QString mdTarget = uniquePath(dir, title + ".md");
            mdOut = exportMdWithAssets(mdOut, mdTarget);
            bytes = mdOut.toUtf8();
            ext = ".md";
        } else if (html.contains("<img", Qt::CaseInsensitive)) {
            QString docHtml = QStringLiteral("<!DOCTYPE html>\n<html lang=\"zh-CN\"><head><meta charset=\"utf-8\">"
                                             "<title>%1</title><style>body{max-width:820px;margin:30px auto;padding:0 20px;"
                                             "font-family:'Microsoft YaHei',sans-serif;line-height:1.7;color:#242424;}"
                                             "img{max-width:100%;} table{border-collapse:collapse;} td,th{padding:4px 8px;}"
                                             "pre{white-space:pre-wrap;}</style></head><body>%2</body></html>")
                                        .arg(title.toHtmlEscaped(), embedImagesForExport(html));
            bytes = docHtml.toUtf8();
            ext = ".html";
        } else {
            QString plain;
            if (!html.trimmed().isEmpty()) {
                QTextDocument tdoc;
                tdoc.setHtml(html);
                plain = tdoc.toPlainText();
            } else {
                plain = content;
            }
            bytes = QByteArray("\xEF\xBB\xBF") + plain.toUtf8();
            ext = ".txt";
        }
        QString target = uniquePath(dir, title + ext);
        QSaveFile out(target);
        out.setDirectWriteFallback(true);
        if (out.open(QIODevice::WriteOnly)) {
            out.write(bytes);
            if (out.commit()) {
                ++exported;
                return;
            }
        }
        ++failed;
    };
    std::function<void(const QString &, const QString &)> walk = [&](const QString &nid, const QString &dir) {
        for (TreeNode *c : store->children(nid)) {
            if (c->kind == QLatin1String("folder")) {
                QString sub = QDir(dir).filePath(safePathName(c->name));
                if (QDir().mkpath(sub))
                    walk(c->id, sub);
                else
                    ++failed;
                continue;
            }
            exportDoc(c, dir);
        }
    };
    // 从日记/文档节点导出子树时，连同该节点自身一起导出
    if (node->kind != QLatin1String("folder"))
        exportDoc(node, outRoot);
    walk(nodeId, outRoot);
    QApplication::restoreOverrideCursor();
    QString msg = QStringLiteral("已导出 %1 个文件到：\n%2").arg(exported).arg(QDir::toNativeSeparators(outRoot));
    if (failed > 0)
        msg += QStringLiteral("\n%1 个文件导出失败").arg(failed);
    message(QStringLiteral("导出完成"), msg);
}

void MainWindow::exportCurrentDocImages()
{
    if (!m_editor || !m_editingNode) {
        message(QStringLiteral("提示"), QStringLiteral("当前没有打开的文档。"));
        return;
    }
    if (m_editingNode && !m_previewing)
        flushSave();
    QStringList srcs;
    if (m_mdMode && !m_previewing) {
        static const QRegularExpression mdImg(QStringLiteral("!\\[[^\\]]*\\]\\(([^)\\s]+)"));
        QRegularExpressionMatchIterator it = mdImg.globalMatch(m_editor->toPlainText());
        while (it.hasNext()) {
            QRegularExpressionMatch m = it.next();
            srcs << m.captured(1);
        }
    } else {
        QTextDocument *doc = m_editor->document();
        for (QTextBlock b = doc->begin(); b.isValid(); b = b.next()) {
            for (QTextBlock::iterator it = b.begin(); !it.atEnd(); ++it) {
                QTextFragment fr = it.fragment();
                if (fr.isValid() && fr.charFormat().isImageFormat()) {
                    QString name = fr.charFormat().toImageFormat().name();
                    if (!name.isEmpty())
                        srcs << name;
                }
            }
        }
    }
    srcs.removeDuplicates();
    QStringList files;
    for (const QString &s : srcs) {
        QString p = Images::resolvePath(s);
        if (!p.isEmpty() && QFileInfo::exists(p))
            files << p;
    }
    if (files.isEmpty()) {
        message(QStringLiteral("提示"), QStringLiteral("当前文档里没有图片。"));
        return;
    }
    QString dir = QFileDialog::getExistingDirectory(this, QStringLiteral("选择保存图片的文件夹"),
                                                    QStandardPaths::writableLocation(QStandardPaths::PicturesLocation));
    if (dir.isEmpty())
        return;
    int n = 0;
    for (const QString &p : files) {
        QString dst = uniquePath(dir, QFileInfo(p).fileName());
        if (QFile::copy(p, dst))
            ++n;
    }
    message(QStringLiteral("完成"), QStringLiteral("已导出 %1 张图片到：\n%2").arg(n).arg(QDir::toNativeSeparators(dir)));
}

// ============================================================ 清理释放空间

void MainWindow::cleanOrphanImages()
{
    if (m_editingNode && !m_previewing)
        flushSave();
    QDir imgDir(Images::imageDir(false));
    if (!imgDir.exists()) {
        message(QStringLiteral("提示"), QStringLiteral("图片目录里还没有图片。"));
        return;
    }
    const QStringList files = imgDir.entryList(QDir::Files | QDir::NoDotAndDotDot, QDir::Name);
    if (files.isEmpty()) {
        message(QStringLiteral("提示"), QStringLiteral("图片目录里还没有图片。"));
        return;
    }
    QString blob;
    for (TreeStore *st : {m_doc, m_diary}) {
        if (!st)
            continue;
        for (auto it = st->nodes.constBegin(); it != st->nodes.constEnd(); ++it) {
            const QJsonObject d = it.value().data;
            blob += QString::fromUtf8(QJsonDocument(d).toJson(QJsonDocument::Compact));
            blob += "\n";
            // 压缩后的正文里图片引用不在 JSON 明文中，必须解包后参与匹配，避免误删
            const QString h = d.value("content_html").toString();
            if (HtmlStore::isPacked(h)) {
                QString un = HtmlStore::unpack(h);
                if (!un.isEmpty())
                    blob += un + "\n";
            }
        }
    }
    QStringList orphans;
    qint64 total = 0;
    for (const QString &fn : files) {
        if (!blob.contains(fn)) {
            orphans << fn;
            total += QFileInfo(imgDir.filePath(fn)).size();
        }
    }
    if (orphans.isEmpty()) {
        message(QStringLiteral("提示"), QStringLiteral("共 %1 张图片，全部都在使用中，无需清理。").arg(files.size()));
        return;
    }
    if (!confirm(QStringLiteral("清理未使用的图片"),
                 QStringLiteral("图片目录共 %1 张图片，其中 %2 张没有被任何日记/文档引用，合计 %3。\n\n是否删除这些图片？")
                     .arg(files.size()).arg(orphans.size()).arg(Vault::humanSize(total))))
        return;
    int removed = 0;
    for (const QString &fn : orphans) {
        if (QFile::remove(imgDir.filePath(fn)))
            ++removed;
    }
    if (m_vaultTimer && !m_vaultTimer->isActive())
        m_vaultTimer->start();
    message(QStringLiteral("清理完成"),
            QStringLiteral("已删除 %1 张未使用的图片，释放 %2。").arg(removed).arg(Vault::humanSize(total)));
}

void MainWindow::cleanEmbeddedFiles()
{
    if (m_editingNode && !m_previewing)
        flushSave();
    struct Target { QString id, label, title, ext, b64; };
    QVector<Target> targets;
    qint64 total = 0;
    if (m_doc) {
        for (auto it = m_doc->nodes.constBegin(); it != m_doc->nodes.constEnd(); ++it) {
            const TreeNode &n = it.value();
            QString b = n.data.value("orig_b64").toString();
            if (b.isEmpty())
                continue;
            qint64 sz = b.size() * 3LL / 4;
            total += sz;
            QString title = n.data.value("title").toString();
            if (title.isEmpty())
                title = n.name;
            targets.append({n.id, title, title, n.data.value("ext").toString(), b});
        }
    }
    if (targets.isEmpty()) {
        message(QStringLiteral("无需清理"),
                QStringLiteral("没有发现内嵌的原始文件。\n\n当前文档只保存文本与预览，数据文件体积已是最小。"));
        return;
    }
    QStringList lines;
    for (int i = 0; i < targets.size() && i < 8; ++i) {
        qint64 sz = targets.at(i).b64.size() * 3LL / 4;
        lines << QStringLiteral("· %1　%2").arg(targets.at(i).label.left(28), Vault::humanSize(sz));
    }
    if (targets.size() > 8)
        lines << QStringLiteral("… 共 %1 个文档").arg(targets.size());

    QMessageBox box(QMessageBox::Question, QStringLiteral("清理内嵌文件"),
                    QStringLiteral("发现 %1 个文档内嵌了原始文件，合计约 %2：\n\n%3\n\n"
                                   "推荐「释放到磁盘并清理」：原始文件另存到数据目录下的「原文件」文件夹，"
                                   "正文预览保持不变，之后仍可通过导出取回原始文件。")
                        .arg(targets.size()).arg(Vault::humanSize(total)).arg(lines.join(QStringLiteral("\n"))),
                    QMessageBox::NoButton, this);
    QPushButton *bKeep = box.addButton(QStringLiteral("释放到磁盘并清理"), QMessageBox::AcceptRole);
    QPushButton *bDrop = box.addButton(QStringLiteral("直接删除内嵌文件"), QMessageBox::DestructiveRole);
    box.addButton(QStringLiteral("取消"), QMessageBox::RejectRole);
    box.exec();
    if (box.clickedButton() != bKeep && box.clickedButton() != bDrop)
        return;
    const bool keep = (box.clickedButton() == bKeep);

    int okn = 0;
    qint64 freed = 0;
    QStringList failed;
    for (const Target &t : targets) {
        TreeNode *n = m_doc ? m_doc->get(t.id) : nullptr;
        if (!n)
            continue;
        QJsonObject d = n->data;
        const QString b = d.value("orig_b64").toString();
        if (b.isEmpty())
            continue;
        const qint64 sz = b.size() * 3LL / 4;
        if (keep) {
            QString ext = t.ext.trimmed();
            if (ext.isEmpty())
                ext = QStringLiteral(".bin");
            else if (!ext.startsWith('.'))
                ext = "." + ext;
            QString dir = QDir(m_paths.workDir).filePath(QStringLiteral("原文件"));
            if (!QDir().mkpath(dir)) {
                failed << t.label;
                continue;
            }
            QString dst = uniquePath(dir, safePathName(t.title) + ext);
            QSaveFile sf(dst);
            sf.setDirectWriteFallback(true);
            if (!sf.open(QIODevice::WriteOnly)) {
                failed << t.label;
                continue;
            }
            sf.write(QByteArray::fromBase64(b.toLatin1()));
            if (!sf.commit()) {
                failed << t.label;
                continue;
            }
            d.insert("orig_path", QStringLiteral("原文件/") + QFileInfo(dst).fileName());
            d.insert("orig_size", (double)sz);
        }
        d.insert("orig_b64", QString());
        m_doc->setData(t.id, d);
        freed += sz;
        ++okn;
    }
    if (okn > 0)
        m_doc->save(true, true);
    if (m_vaultTimer && !m_vaultTimer->isActive())
        m_vaultTimer->start();
    rebuildTree(false);
    if (m_editingNode && !m_editNodeIsDiary && m_doc->get(m_editNodeId))
        openNode(false, m_doc->get(m_editNodeId));
    QString msg = QStringLiteral("已清理 %1 个文档的内嵌文件，释放约 %2。").arg(okn).arg(Vault::humanSize(freed));
    if (!failed.isEmpty())
        msg += QStringLiteral("\n%1 个文件释放失败（未删除其内嵌数据）").arg(failed.size());
    message(QStringLiteral("清理完成"), msg);
}
