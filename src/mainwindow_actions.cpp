// 导入导出、搜索、仓库操作（加密导出/导入、改密、信息）
#include "mainwindow.h"
#include "crypto.h"
#include "docimport.h"
#include "docexport.h"
#include "htmlstore.h"
#include "images.h"
#include "markdown.h"
#include "theme.h"
#include "treemodel.h"
#include "vault.h"
#include "version.h"
#include "widgets.h"

#include <QComboBox>
#include <QApplication>
#include <QBuffer>
#include <QColor>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QImage>
#include <QInputDialog>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMap>
#include <QMessageBox>
#include <QPushButton>
#include <QRegularExpression>
#include <QSaveFile>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextEdit>
#include <QTextFragment>
#include <QTextImageFormat>
#include <QTimer>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QVBoxLayout>
#include <QXmlStreamWriter>
#include <zlib.h>

// ============================================================ 工具

namespace {

void put16(QByteArray &b, quint16 v)
{
    b.append(char(v & 0xff));
    b.append(char((v >> 8) & 0xff));
}

void put32(QByteArray &b, quint32 v)
{
    b.append(char(v & 0xff));
    b.append(char((v >> 8) & 0xff));
    b.append(char((v >> 16) & 0xff));
    b.append(char((v >> 24) & 0xff));
}

// 最小 ZIP 写入（store 存储模式，不压缩；文件带 UTF-8 文件名标志）
struct ZipWriter {
    QByteArray out, central;
    quint16 count = 0;

    void add(const QString &name, const QByteArray &data)
    {
        const QByteArray nb = name.toUtf8();
        quint32 crc = crc32(0L, Z_NULL, 0);
        crc = crc32(crc, reinterpret_cast<const Bytef *>(data.constData()), (uInt)data.size());
        const quint32 offset = (quint32)out.size();
        put32(out, 0x04034b50);
        put16(out, 20);
        put16(out, 0x0800);
        put16(out, 0);          // store
        put16(out, 0);
        put16(out, 0);
        put32(out, crc);
        put32(out, (quint32)data.size());
        put32(out, (quint32)data.size());
        put16(out, (quint16)nb.size());
        put16(out, 0);
        out += nb;
        out += data;

        put32(central, 0x02014b50);
        put16(central, 20);
        put16(central, 20);
        put16(central, 0x0800);
        put16(central, 0);
        put16(central, 0);
        put16(central, 0);
        put32(central, crc);
        put32(central, (quint32)data.size());
        put32(central, (quint32)data.size());
        put16(central, (quint16)nb.size());
        put16(central, 0);
        put16(central, 0);
        put16(central, 0);
        put16(central, 0);
        put32(central, 0);
        put32(central, offset);
        central += nb;
        ++count;
    }

    QByteArray finish()
    {
        QByteArray z = out + central;
        put32(z, 0x06054b50);
        put16(z, 0);
        put16(z, 0);
        put16(z, count);
        put16(z, count);
        put32(z, (quint32)central.size());
        put32(z, (quint32)out.size());
        put16(z, 0);
        return z;
    }
};

bool writeZipFile(const QString &path, ZipWriter &w)
{
    QSaveFile f(path);
    f.setDirectWriteFallback(true);
    if (!f.open(QIODevice::WriteOnly))
        return false;
    f.write(w.finish());
    return f.commit();
}

QString xmlEsc(const QString &s)
{
    return s.toHtmlEscaped();
}

QString uniqueFileName(const QString &dir, const QString &name)
{
    QString p = QDir(dir).filePath(name);
    if (!QFileInfo::exists(p))
        return p;
    QString base = QFileInfo(name).completeBaseName();
    QString ext = QFileInfo(name).suffix();
    int i = 2;
    while (true) {
        QString cand = QDir(dir).filePath(QString("%1_%2%3").arg(base).arg(i)
                                          .arg(ext.isEmpty() ? QString() : "." + ext));
        if (!QFileInfo::exists(cand))
            return cand;
        ++i;
    }
}

QString htmlToPlainForExport(const QString &html)
{
    QTextDocument d;
    d.setHtml(html);
    return d.toPlainText();
}

QString htmlToMarkdownish(const QString &html)
{
    QTextDocument d;
    d.setHtml(html);
    QString out;
    for (QTextBlock b = d.begin(); b.isValid(); b = b.next()) {
        QString line;
        for (QTextBlock::iterator it = b.begin(); !it.atEnd(); ++it) {
            const QTextFragment fr = it.fragment();
            if (!fr.isValid())
                continue;
            if (fr.charFormat().isImageFormat()) {
                const QTextImageFormat img = fr.charFormat().toImageFormat();
                if (!img.name().isEmpty())
                    line += QStringLiteral("![图](%1)").arg(img.name());
            } else {
                line += fr.text();
            }
        }
        if (line.trimmed().isEmpty()) {
            if (!out.endsWith("\n\n"))
                out += "\n";
            continue;
        }
        int lvl = b.blockFormat().headingLevel();
        if (lvl >= 1 && lvl <= 6)
            line = QString(lvl, '#') + " " + line;
        else if (b.blockFormat().indent() > 0)
            line = QString(b.blockFormat().indent() * 4, ' ') + line;
        out += line + "\n\n";
    }
    return out;
}

// 导出 Markdown 时把本地图片复制到 <文件名>.assets/，并把链接改为相对路径，
// 这样单独拿走 .md 与同名资源目录也能看到图片。
QString exportMarkdownWithImages(const QString &md, const QString &mdPath)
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

QString embedHtmlImages(const QString &html)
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

// ============================================================ 导入

QString MainWindow::prepareImportTarget(bool diary, const QString &targetId, bool *targetIsFile)
{
    if (targetIsFile)
        *targetIsFile = false;
    TreeStore *store = storeFor(diary);
    if (!store)
        return QString();

    QString id = targetId;
    if (id.isEmpty()) {
        // 无显式目标：按当前模块与侧栏选中项推导；全局入口（首页等）默认文档库
        QTreeWidget *tw = diary ? m_diaryTree : m_docTree;
        const bool moduleMatches = (m_module == (diary ? QLatin1String("diary") : QLatin1String("doc")));
        if (moduleMatches && tw && tw->currentItem())
            id = tw->currentItem()->data(0, Qt::UserRole).toString();
        else if (!diary && m_module != QLatin1String("diary") && m_docTree && m_docTree->currentItem())
            id = m_docTree->currentItem()->data(0, Qt::UserRole).toString();
    }
    TreeNode *target = id.isEmpty() ? nullptr : store->get(id);
    if (!target || target->id == store->root)
        return store->root;
    if (target->kind == QLatin1String("folder"))
        return target->id;
    // 选定任意日记或文件：导入时在其下自动创建子层
    if (targetIsFile)
        *targetIsFile = true;
    return target->id;
}

QString MainWindow::ensureImportSubLayer(bool diary, const QString &parentId, const QString &preferredName)
{
    TreeStore *store = storeFor(diary);
    if (!store || !store->get(parentId))
        return QString();
    QString subName = preferredName.trimmed();
    if (subName.isEmpty())
        subName = QStringLiteral("导入");
    QString trySub = subName;
    int k = 2;
    while (store->findByParentName(trySub, QStringLiteral("folder"), parentId))
        trySub = QString("%1 (%2)").arg(subName).arg(k++);
    TreeNode *sub = store->add(trySub, QStringLiteral("folder"), parentId);
    return sub ? sub->id : QString();
}

void MainWindow::importFilesDialog()
{
    // 菜单 / 快捷键 / 首页入口：按当前所在模块选择日记库或文档库
    const bool diary = (m_module == QLatin1String("diary"));
    importFilesDialog(diary, QString());
}

void MainWindow::importFilesDialog(bool diary, const QString &targetId)
{
    TreeStore *store = storeFor(diary);
    if (!store)
        return;
    if (m_editingNode && !m_previewing)
        flushSave();
    const QStringList files = QFileDialog::getOpenFileNames(
        this, QStringLiteral("导入文件"),
        QDir(QDir::homePath()).filePath(QString()),
        QStringLiteral("文档与表格 (*.txt *.md *.markdown *.html *.htm *.docx *.docm *.pdf *.rtf *.odt *.epub *.pptx *.ppsx *.xlsx *.xlsm *.csv *.tsv *.json *.xml *.ini *.log *.sql *.py *.js *.css *.java *.c *.cpp *.h);;"
                       "PDF 文档 (*.pdf);;Word 文档 (*.docx *.docm);;演示文稿 (*.pptx *.ppsx);;"
                       "Excel / CSV 表格 (*.xlsx *.xlsm *.csv *.tsv);;"
                       "网页 / 电子书 (*.html *.htm *.epub *.odt *.rtf *.md *.markdown);;"
                       "纯文本与代码 (*.txt *.json *.xml *.ini *.log *.sql *.py *.js *.css *.java *.c *.cpp *.h);;"
                       "图片 (*.png *.jpg *.jpeg *.gif *.bmp *.ico *.svg *.tif *.tiff);;所有文件 (*.*)"));
    if (files.isEmpty())
        return;

    bool targetIsFile = false;
    QString parentId = prepareImportTarget(diary, targetId, &targetIsFile);
    const QString nodeKind = diary ? QStringLiteral("diary") : QStringLiteral("doc");
    // 选定任意日记/文档节点时，自动在该节点下创建一个子层，导入内容放入子层
    const QString preferred = (files.size() == 1)
                                  ? QFileInfo(files.first()).completeBaseName()
                                  : QDateTime::currentDateTime().toString(QStringLiteral("导入 yyyyMMdd_HHmm"));
    const QString autoFolderId = targetIsFile ? ensureImportSubLayer(diary, parentId, preferred) : QString();
    if (!autoFolderId.isEmpty())
        parentId = autoFolderId;

    QString firstId;
    int okCount = 0, failCount = 0;
    QStringList skipped;
    QApplication::setOverrideCursor(Qt::WaitCursor);
    for (const QString &path : files) {
        DocImport::Result r = DocImport::importFile(path);
        if (r.kind == QLatin1String("empty")) {
            ++failCount;
            skipped << QFileInfo(path).fileName();
            continue;
        }
        // 节点名：标题去重
        QString name = r.title.isEmpty() ? QFileInfo(path).completeBaseName() : r.title;
        QString tryName = name;
        int idx = 2;
        while (store->findByParentName(tryName, nodeKind, parentId)) {
            tryName = QString("%1 (%2)").arg(name).arg(idx++);
        }
        QJsonObject data;
        data.insert("title", name);
        data.insert("name", QFileInfo(path).fileName());
        data.insert("ext", "." + QFileInfo(path).suffix().toLower());
        data.insert("content", r.plain);
        data.insert("content_html", r.html);
        data.insert("readonly", r.readonly);
        if (diary) {
            data.insert("date", tryName);
            data.insert("mood", QString());
            data.insert("tags", QString());
        }
        if (r.isMarkdown && !diary)
            data.insert("md", true);
        else
            data.insert("md", false);
        // 原文件：拷贝到 原文件/（保留用于导出原始文件）
        QFileInfo fi(path);
        if (fi.size() > 0) {
            QDir().mkpath(QDir(m_paths.workDir).filePath(QStringLiteral("原文件")));
            QString dst = uniqueFileName(QDir(m_paths.workDir).filePath(QStringLiteral("原文件")), fi.fileName());
            if (QFile::copy(path, dst)) {
                data.insert("orig_path", QStringLiteral("原文件/") + QFileInfo(dst).fileName());
                data.insert("orig_size", (double)fi.size());
            }
        }
        if (r.kind == QLatin1String("image") && r.readonly)
            data.insert("title", name);
        TreeNode *n = store->add(tryName, nodeKind, parentId, data);
        if (firstId.isEmpty() && n)
            firstId = n->id;
        ++okCount;
        QApplication::processEvents();
    }
    if (okCount == 0 && !autoFolderId.isEmpty())
        store->remove(autoFolderId);   // 全部失败时清理自动创建的空子层
    store->save();
    QApplication::restoreOverrideCursor();
    refreshStats();
    if (!firstId.isEmpty()) {
        if (diary) m_currentDiaryId = firstId;
        else m_currentDocId = firstId;
        const QString mod = diary ? QStringLiteral("diary") : QStringLiteral("doc");
        if (m_module != mod)
            goModule(mod);
        else {
            rebuildTree(diary);
            openNodeById(diary, firstId);
        }
    } else {
        rebuildTree(diary);
    }
    if (m_vaultTimer && !m_vaultTimer->isActive())
        m_vaultTimer->start();
    QString msg = QStringLiteral("已导入 %1 个文件").arg(okCount);
    if (targetIsFile && okCount > 0)
        msg += QStringLiteral("（已自动创建子层）");
    if (failCount > 0) {
        msg += QStringLiteral("，%1 个文件未能解析已跳过").arg(failCount);
        if (skipped.size() <= 3)
            msg += QStringLiteral("：%1").arg(skipped.join(QStringLiteral("、")));
        else
            msg += QStringLiteral("（如 %1 等）").arg(skipped.mid(0, 3).join(QStringLiteral("、")));
        msg += QStringLiteral("\n\n旧版 .doc/.xls/.ppt 请先另存为 .docx/.xlsx/.pptx；加密 PDF 需先解除密码。");
    }
    message(QStringLiteral("导入完成"), msg);
}

void MainWindow::importFolderDialog()
{
    const bool diary = (m_module == QLatin1String("diary"));
    importFolderDialog(diary, QString());
}

void MainWindow::importFolderDialog(bool diary, const QString &targetId)
{
    TreeStore *store = storeFor(diary);
    if (!store)
        return;
    if (m_editingNode && !m_previewing)
        flushSave();
    const QString dir = QFileDialog::getExistingDirectory(this, QStringLiteral("选择要导入的文件夹"), QDir::homePath());
    if (dir.isEmpty())
        return;
    QFileInfo di(dir);
    const QStringList entries = QDir(dir).entryList(QDir::Files | QDir::NoDotAndDotDot, QDir::Name);
    if (entries.isEmpty()) {
        message(QStringLiteral("提示"), QStringLiteral("该文件夹中没有可导入的文件。"));
        return;
    }
    bool targetIsFile = false;
    // 选定日记/文件节点时，parentId 就是该节点；下面新建的同名文件夹即自动创建的子层
    QString parentId = prepareImportTarget(diary, targetId, &targetIsFile);
    const QString nodeKind = diary ? QStringLiteral("diary") : QStringLiteral("doc");

    QString folderName = di.fileName();
    QString tryFolder = folderName;
    int fi2 = 2;
    while (store->findByParentName(tryFolder, QStringLiteral("folder"), parentId))
        tryFolder = QString("%1 (%2)").arg(folderName).arg(fi2++);
    TreeNode *folder = store->add(tryFolder, QStringLiteral("folder"), parentId);
    // TreeStore 以 QHash 存储节点，后续 add() 可能触发 rehash 使 TreeNode* 失效，
    // 循环里只保留 id，避免使用悬空指针导致崩溃
    const QString folderId = folder ? folder->id : QString();
    QString firstId;
    int okCount = 0, skipCount = 0;
    QApplication::setOverrideCursor(Qt::WaitCursor);
    for (const QString &fn : entries) {
        QString path = QDir(dir).filePath(fn);
        DocImport::Result r = DocImport::importFile(path);
        if (r.kind == QLatin1String("empty")) {
            ++skipCount;
            continue;
        }
        QString name = r.title.isEmpty() ? QFileInfo(path).completeBaseName() : r.title;
        QString tryName = name;
        int idx = 2;
        while (!folderId.isEmpty() && store->findByParentName(tryName, nodeKind, folderId))
            tryName = QString("%1 (%2)").arg(name).arg(idx++);
        QJsonObject data;
        data.insert("title", name);
        data.insert("name", fn);
        data.insert("ext", "." + QFileInfo(path).suffix().toLower());
        data.insert("content", r.plain);
        data.insert("content_html", r.html);
        data.insert("readonly", r.readonly);
        if (diary) {
            data.insert("date", tryName);
            data.insert("mood", QString());
            data.insert("tags", QString());
        }
        if (r.isMarkdown && !diary)
            data.insert("md", true);
        else
            data.insert("md", false);
        QDir().mkpath(QDir(m_paths.workDir).filePath(QStringLiteral("原文件")));
        QString dst = uniqueFileName(QDir(m_paths.workDir).filePath(QStringLiteral("原文件")), fn);
        if (QFile::copy(path, dst)) {
            data.insert("orig_path", QStringLiteral("原文件/") + QFileInfo(dst).fileName());
            data.insert("orig_size", (double)QFileInfo(path).size());
        }
        TreeNode *n = folderId.isEmpty() ? nullptr : store->add(tryName, nodeKind, folderId, data);
        if (firstId.isEmpty() && n)
            firstId = n->id;
        ++okCount;
        QApplication::processEvents();
    }
    if (okCount == 0 && targetIsFile && !folderId.isEmpty())
        store->remove(folderId);
    store->save();
    QApplication::restoreOverrideCursor();
    refreshStats();
    if (!firstId.isEmpty()) {
        if (diary) m_currentDiaryId = firstId;
        else m_currentDocId = firstId;
        const QString mod = diary ? QStringLiteral("diary") : QStringLiteral("doc");
        if (m_module != mod)
            goModule(mod);
        else {
            rebuildTree(diary);
            openNodeById(diary, firstId);
        }
    } else {
        rebuildTree(diary);
    }
    if (m_vaultTimer && !m_vaultTimer->isActive())
        m_vaultTimer->start();
    QString msg = QStringLiteral("已导入文件夹「%1」中的 %2 个文件").arg(tryFolder).arg(okCount);
    if (targetIsFile && okCount > 0)
        msg += QStringLiteral("（已自动创建子层）");
    if (skipCount > 0)
        msg += QStringLiteral("，%1 个文件未能解析已跳过").arg(skipCount);
    message(QStringLiteral("导入完成"), msg);
}

// ============================================================ 导出

void MainWindow::exportNodeToFile(bool diary, const QString &nodeId, const QString &fmt,
                                   const QString &savePath)
{
    TreeStore *store = storeFor(diary);
    TreeNode *n = store ? store->get(nodeId) : nullptr;
    if (!n || n->kind == QLatin1String("folder"))
        return;
    // 如果是当前正在编辑的节点，先把最新内容保存进内存
    if (m_editNodeId == nodeId && m_editNodeIsDiary == diary && m_editingNode && !m_previewing)
        flushSave();
    n = store->get(nodeId);
    QJsonObject data = n->data;
    QString html = data.value("content_html").toString();
    if (HtmlStore::isPacked(html))
        html = HtmlStore::unpack(html);
    const bool md = diary ? false : (data.value("md").toBool() || data.value("ext").toString().compare(".md", Qt::CaseInsensitive) == 0);
    const QString mdText = data.value("content").toString();
    QString title = data.value("title").toString();
    if (title.isEmpty())
        title = n->name;

    QString path = savePath;
    if (path.isEmpty()) {
        // 兼容直接调用（不经过 exportNodeDialog）：仅在没有传入路径时才询问一次
        QString stem = n->name;
        for (QChar &c : stem) {
            if (c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>')
                c = '_';
        }
        QString ext = ".txt";
        if (fmt == QLatin1String("html")) ext = ".html";
        else if (fmt == QLatin1String("md")) ext = ".md";
        else if (fmt == QLatin1String("docx")) ext = ".docx";
        else if (fmt == QLatin1String("pdf")) ext = ".pdf";
        else if (fmt == QLatin1String("rtf")) ext = ".rtf";
        else if (fmt == QLatin1String("odt")) ext = ".odt";
        QString filter = QStringLiteral("文档 (*%1)").arg(ext);
        path = QFileDialog::getSaveFileName(this, QStringLiteral("导出文档"),
                                            QDir(QDir::homePath()).filePath(stem + ext), filter);
        if (path.isEmpty())
            return;
        if (!path.endsWith(ext, Qt::CaseInsensitive))
            path += ext;
    }

    // 富文本正文：Markdown 节点按当前主题渲染为 HTML
    QString richHtml = html;
    if (md)
        richHtml = Markdown::renderMarkdown(mdText, Theme::palette(m_themeKey));

    // 元信息行（日记显示日期与星期）
    QString meta;
    if (diary) {
        QDate d = n->diaryDate();
        if (d.isValid()) {
            static const char *wd[] = {"星期一", "星期二", "星期三", "星期四", "星期五", "星期六", "星期日"};
            meta = QStringLiteral("%1年%2月%3日 %4").arg(d.year()).arg(d.month()).arg(d.day())
                       .arg(QString::fromUtf8(wd[qBound(0, d.dayOfWeek() - 1, 6)]));
        }
    }

    QString err;
    bool ok = false;
    if (fmt == QLatin1String("txt")) {
        QString plain = (md || html.trimmed().isEmpty()) ? mdText : htmlToPlainForExport(html);
        QSaveFile out(path);
        out.setDirectWriteFallback(true);
        if (out.open(QIODevice::WriteOnly)) {
            out.write("\xEF\xBB\xBF");
            out.write(plain.toUtf8());
            ok = out.commit();
        }
        if (!ok)
            err = QStringLiteral("无法写入文件：%1").arg(out.errorString());
    } else if (fmt == QLatin1String("html")) {
        QString body = DocExport::composeHtml(title, meta, richHtml);
        QString doc = QStringLiteral("<!DOCTYPE html>\n<html lang=\"zh-CN\"><head><meta charset=\"utf-8\">"
                                     "<title>%1</title><style>body{max-width:820px;margin:30px auto;padding:0 20px;"
                                     "font-family:'Microsoft YaHei',sans-serif;line-height:1.7;color:#242424;}"
                                     "img{max-width:100%;} table{border-collapse:collapse;} td,th{padding:4px 8px;}"
                                     "pre{white-space:pre-wrap;}</style></head><body>%2</body></html>")
                        .arg(title.toHtmlEscaped(), embedHtmlImages(body));
        QSaveFile out(path);
        out.setDirectWriteFallback(true);
        if (out.open(QIODevice::WriteOnly)) {
            out.write(doc.toUtf8());
            ok = out.commit();
        }
        if (!ok)
            err = QStringLiteral("无法写入文件：%1").arg(out.errorString());
    } else if (fmt == QLatin1String("md")) {
        QString mdOut;
        if (md)
            mdOut = mdText;
        else if (!html.trimmed().isEmpty())
            mdOut = htmlToMarkdownish(html);
        else
            mdOut = mdText;
        if (title.size() && !mdOut.startsWith("# "))
            mdOut = QStringLiteral("# %1\n\n").arg(title) + mdOut;
        mdOut = exportMarkdownWithImages(mdOut, path);
        QSaveFile out(path);
        out.setDirectWriteFallback(true);
        if (out.open(QIODevice::WriteOnly)) {
            out.write(mdOut.toUtf8());
            ok = out.commit();
        }
        if (!ok)
            err = QStringLiteral("无法写入文件：%1").arg(out.errorString());
    } else if (fmt == QLatin1String("docx")) {
        ok = DocExport::writeDocx(path, title, meta, richHtml, &err);
    } else if (fmt == QLatin1String("pdf")) {
        ok = DocExport::writePdf(path, title, meta, richHtml, &err);
    } else if (fmt == QLatin1String("rtf")) {
        ok = DocExport::writeRtf(path, title, meta, richHtml, &err);
    } else if (fmt == QLatin1String("odt")) {
        ok = DocExport::writeOdt(path, title, meta, richHtml, &err);
    } else {
        err = QStringLiteral("不支持的导出格式：%1").arg(fmt);
    }
    if (!ok) {
        message(QStringLiteral("导出失败"), err.isEmpty() ? QStringLiteral("写入文件失败。") : err);
        return;
    }
    message(QStringLiteral("导出完成"), QStringLiteral("已导出到：\n%1").arg(QDir::toNativeSeparators(path)));
}

void MainWindow::exportCurrentDocDialog()
{
    if (!m_editingNode || m_editNodeId.isEmpty()) {
        message(QStringLiteral("提示"), QStringLiteral("当前没有打开的日记或文档。"));
        return;
    }
    exportNodeDialog(m_editNodeIsDiary, m_editNodeId);
}

// ============================================================ 仓库操作

void MainWindow::exportEncryptedDialog()
{
    if (m_editingNode && !m_previewing)
        flushSave();
    if (m_saveTimer) m_saveTimer->stop();
    QString err;
    if (!commitVault(&err)) {
        message(QStringLiteral("导出失败"), QStringLiteral("无法写入当前仓库：%1").arg(err));
        return;
    }
    QString def = QDir(QDir::homePath()).filePath(
        QStringLiteral("我的记事本_%1.data").arg(QDateTime::currentDateTime().toString("yyyyMMdd_HHmmss")));
    QString path = QFileDialog::getSaveFileName(this, QStringLiteral("加密导出（全部数据）"), def,
                                                QStringLiteral("加密仓库 (*.data)"));
    if (path.isEmpty())
        return;
    if (!path.endsWith(".data", Qt::CaseInsensitive))
        path += ".data";
    if (QFileInfo::exists(path))
        QFile::remove(path);
    if (!QFile::copy(m_paths.vaultPath, path)) {
        message(QStringLiteral("导出失败"), QStringLiteral("复制仓库文件失败。"));
        return;
    }
    VaultInfo vi = Vault::info(path);
    message(QStringLiteral("加密导出完成"),
            QStringLiteral("已导出加密仓库副本：\n%1\n\n体积：%2\n\n"
                           "该文件即为全部数据的加密封装，可用「加密导入」或直接双击（.data 文件关联）打开；"
                           "解锁密码与当前登录密码相同。")
                .arg(QDir::toNativeSeparators(path), vi.sizeText));
}

void MainWindow::importEncryptedDialog()
{
    QString path = QFileDialog::getOpenFileName(this, QStringLiteral("加密导入（全部数据）"), QDir::homePath(),
                                                QStringLiteral("加密仓库 (*.data);;所有文件 (*.*)"));
    if (path.isEmpty())
        return;
    if (!Vault::isVault(path)) {
        message(QStringLiteral("导入失败"), QStringLiteral("所选文件不是有效的记事本加密仓库（.data）。"));
        return;
    }
    bool ok = false;
    QString pwd = QInputDialog::getText(this, QStringLiteral("加密导入"),
                                        QStringLiteral("请输入该仓库原用户的登录密码："),
                                        QLineEdit::Password, QString(), &ok);
    if (!ok || pwd.isEmpty())
        return;
    QJsonObject payload;
    QString err;
    if (!Vault::load(path, pwd, &payload, &err)) {
        message(QStringLiteral("导入被拒绝"), QStringLiteral("密码错误或仓库损坏，导入已取消。\n%1").arg(err));
        return;
    }
    // 校验仓库内账号（若存在 account.json）
    QJsonObject files = payload.value("files").toObject();
    QString accText = files.value("account.json").toString();
    if (!accText.isEmpty()) {
        QJsonObject acc = QJsonDocument::fromJson(accText.toUtf8()).object();
        if (!Account::verifyPassword(acc, pwd)) {
            message(QStringLiteral("导入被拒绝"),
                    QStringLiteral("密码与仓库内的账号不匹配，导入已取消。"));
            return;
        }
    }
    if (!confirm(QStringLiteral("确认导入"),
                 QStringLiteral("将用所选仓库的全部数据替换当前仓库内容（当前数据会先自动备份到 Backup 目录）。\n\n是否继续？")))
        return;

    // 当前账号（用当前登录密码加密保存），保持本机登录不变
    QSaveFile accOut(QDir(m_paths.workDir).filePath("account.json"));
    if (accOut.open(QIODevice::WriteOnly)) {
        accOut.write(QJsonDocument(m_account).toJson(QJsonDocument::Indented));
        accOut.commit();
    }
    files.insert("account.json", QString::fromUtf8(QJsonDocument(m_account).toJson(QJsonDocument::Indented)));
    payload.insert("files", files);

    // 替换整个仓库属于破坏性操作：覆盖前强制留一份旧仓库备份（保留最近 3 份）
    Vault::autoBackup(m_paths.vaultPath, 3);
    if (!Vault::save(payload, m_password, m_paths.vaultPath, &err)) {
        message(QStringLiteral("导入失败"), QStringLiteral("无法写入当前仓库：%1").arg(err));
        return;
    }
    // 还原到工作目录并刷新界面
    Vault::restore(payload, m_paths.workDir);
    delete m_diary;
    delete m_doc;
    m_diary = nullptr;
    m_doc = nullptr;
    loadStores();
    m_currentDiaryId.clear();
    m_currentDocId.clear();
    m_editNodeId.clear();
    m_editingNode = false;
    m_loading = true;
    refreshAllViews();
    m_loading = false;
    goModule(QStringLiteral("home"));
    rebuildTree(true);
    rebuildTree(false);
    message(QStringLiteral("导入完成"), QStringLiteral("已导入并重新加密保存（密码仍为当前账号的登录密码）。"));
}

void MainWindow::showVaultInfo()
{
    if (m_editingNode && !m_previewing)
        flushSave();
    VaultInfo vi = Vault::info(m_paths.vaultPath);
    QStringList backups = Vault::listBackups(m_paths.vaultPath);
    QString backupText = backups.isEmpty() ? QStringLiteral("（暂无，关闭窗口时自动生成）")
                                           : QStringLiteral("共 %1 份，保留最近 3 份（关闭窗口时备份一次，位于同级 Backup 目录）").arg(backups.size());
    message(QStringLiteral("加密仓库信息"),
            QStringLiteral("<b>当前仓库文件</b><br>%1<br><br>"
                           "<b>体积</b>：%2　　<b>修改时间</b>：%3<br>"
                           "<b>自动备份</b>：%4<br><br>"
                           "全部日记、文档、图片与上传原文件都加密保存在这一个文件中，仓库本身不含任何明文；"
                           "换设备时把该 .data 文件拷过去，用原账号密码登录即可解锁全部数据。<br>"
                           "加密：PBKDF2-HMAC-SHA256（20 万次迭代）派生密钥 + AES-128-CBC + HMAC-SHA256。")
                .arg(QDir::toNativeSeparators(vi.path), vi.sizeText, vi.mtimeText, backupText));
}

void MainWindow::copyVaultDialog()
{
    exportEncryptedDialog();
}

void MainWindow::showAccountDialog()
{
    QString created = QStringLiteral("—");
    if (m_account.contains("createdAt"))
        created = QDateTime::fromMSecsSinceEpoch((qint64)m_account.value("createdAt").toDouble())
                      .toString("yyyy-MM-dd HH:mm:ss");
    message(QStringLiteral("账号与密保"),
            QStringLiteral("<b>用户名</b>：%1<br><b>密保问题</b>：%2<br><b>创建时间</b>：%3<br>"
                           "<b>版本</b>：%4　<b>更新日期</b>：%5<br><br>"
                           "密码与密保答案都只保存加盐哈希（PBKDF2-HMAC-SHA256），不保存明文；"
                           "登录密码同时是加密仓库的解锁密钥。")
                .arg(m_account.value("username").toString(), m_account.value("question").toString(), created,
                     QLatin1String(AppVersion::kVersion), QLatin1String(AppVersion::kUpdateDate)));
}

void MainWindow::changePasswordDialog()
{
    flushSave();
    if (m_editor && m_editor->isComposing())
        return;
    QDialog dlg(this);
    dlg.setWindowTitle(QStringLiteral("修改登录密码"));
    dlg.setFixedWidth(400);
    auto *v = new QVBoxLayout(&dlg);
    v->setContentsMargins(24, 20, 24, 18);
    v->setSpacing(8);
    auto *tip = new QLabel(QStringLiteral("密码与加密仓库绑定：修改后会用新密码重新加密整个仓库。"));
    tip->setObjectName("dlgHint");
    tip->setWordWrap(true);
    v->addWidget(tip);
    auto *oldE = new QLineEdit(&dlg);
    oldE->setObjectName("pwInput");
    oldE->setEchoMode(QLineEdit::Password);
    oldE->setPlaceholderText(QStringLiteral("当前密码"));
    auto *new1E = new QLineEdit(&dlg);
    new1E->setObjectName("pwInput");
    new1E->setEchoMode(QLineEdit::Password);
    new1E->setPlaceholderText(QStringLiteral("新密码（至少 6 位）"));
    auto *new2E = new QLineEdit(&dlg);
    new2E->setObjectName("pwInput");
    new2E->setEchoMode(QLineEdit::Password);
    new2E->setPlaceholderText(QStringLiteral("再次输入新密码"));
    auto *err = new QLabel(&dlg);
    err->setStyleSheet("color:#c0392b;font-size:12px;");
    auto *okBtn = new QPushButton(QStringLiteral("确认修改"), &dlg);
    okBtn->setObjectName("dlgPrimary");
    okBtn->setCursor(Qt::PointingHandCursor);
    auto *cancelBtn = new QPushButton(QStringLiteral("取消"), &dlg);
    cancelBtn->setObjectName("dlgGhost");
    cancelBtn->setCursor(Qt::PointingHandCursor);
    auto *row = new QHBoxLayout();
    row->addStretch(1);
    row->addWidget(cancelBtn);
    row->addWidget(okBtn);
    v->addWidget(oldE);
    v->addWidget(new1E);
    v->addWidget(new2E);
    v->addWidget(err);
    v->addLayout(row);
    connect(cancelBtn, &QPushButton::clicked, &dlg, &QDialog::reject);

    bool changed = false;
    auto submit = [&]() {
        QString oldP = oldE->text(), p1 = new1E->text(), p2 = new2E->text();
        if (oldP.isEmpty()) { err->setText(QStringLiteral("请输入当前密码")); oldE->setFocus(); return; }
        if (!Account::verifyPassword(m_account, oldP)) {
            err->setText(QStringLiteral("当前密码错误"));
            oldE->selectAll();
            oldE->setFocus();
            return;
        }
        if (p1.size() < 6) { err->setText(QStringLiteral("新密码至少 6 位")); new1E->setFocus(); return; }
        if (p1 != p2) { err->setText(QStringLiteral("两次输入的新密码不一致")); new2E->selectAll(); new2E->setFocus(); return; }
        if (p1 == oldP) { err->setText(QStringLiteral("新密码不能与当前密码相同")); new1E->setFocus(); return; }
        // 解锁仓库（旧密码）→ 用新密码重建账号并重加密
        QJsonObject payload;
        QString verr;
        if (!Vault::load(m_paths.vaultPath, oldP, &payload, &verr)) {
            err->setText(QStringLiteral("当前密码与仓库不匹配，无法修改"));
            return;
        }
        QJsonObject newAcc = m_account;
        QByteArray salt = Crypto::randomBytes(16);
        newAcc.insert("pw_salt", QString::fromLatin1(salt.toHex()));
        newAcc.insert("pw_hash", QString::fromLatin1(Account::hashSecret(p1, salt)));
        QJsonObject files = payload.value("files").toObject();
        files.insert("account.json", QString::fromUtf8(QJsonDocument(newAcc).toJson(QJsonDocument::Indented)));
        payload.insert("files", files);
        Vault::autoBackup(m_paths.vaultPath, 3);   // 重新加密前保留旧密码仓库快照
        if (!Vault::save(payload, p1, m_paths.vaultPath, &verr)) {
            err->setText(QStringLiteral("仓库重加密失败：%1").arg(verr));
            return;
        }
        // 更新工作目录账号文件
        QSaveFile accOut(QDir(m_paths.workDir).filePath("account.json"));
        if (accOut.open(QIODevice::WriteOnly)) {
            accOut.write(QJsonDocument(newAcc).toJson(QJsonDocument::Indented));
            accOut.commit();
        }
        m_account = newAcc;
        m_password = p1;
        changed = true;
        dlg.accept();
    };
    connect(okBtn, &QPushButton::clicked, &dlg, [&]() { submit(); });
    connect(new2E, &QLineEdit::returnPressed, &dlg, [&]() { submit(); });
    dlg.exec();
    if (changed)
        message(QStringLiteral("成功"), QStringLiteral("登录密码已修改，并已用新密码重新加密仓库。下次请用新密码登录。"));
}

// ============================================================ 搜索

void MainWindow::doSearch()
{
    if (!m_searchEdit || !m_searchResults || !m_searchTip)
        return;
    const QString kw = m_searchEdit->text().trimmed();
    // 每次重新搜索递增令牌，使上一次尚未完成的后台分块结果自动作废
    ++m_searchToken;
    if (m_searchTimer) m_searchTimer->stop();
    m_searchResults->clear();
    m_searchQueue.clear();
    m_searchCursor = 0;
    m_searchCount = 0;
    m_searchKw = kw;
    applySearchHighlight();
    if (kw.isEmpty()) {
        m_searchTip->setText(QStringLiteral("请输入关键词"));
        return;
    }
    m_searchScopeIdx = m_searchScope ? m_searchScope->currentIndex() : 0;   // 0 全部 1 日记 2 文档
    auto enqueue = [&](TreeStore *store, QChar tag) {
        if (!store)
            return;
        QStringList keys = store->nodes.keys();
        std::sort(keys.begin(), keys.end());
        for (const QString &id : keys) {
            const TreeNode *n = store->get(id);
            if (n && (n->kind == QLatin1String("diary") || n->kind == QLatin1String("doc")))
                m_searchQueue.append(QString(tag) + id);
        }
    };
    if (m_searchScopeIdx == 0 || m_searchScopeIdx == 1)
        enqueue(m_diary, QLatin1Char('d'));
    if (m_searchScopeIdx == 0 || m_searchScopeIdx == 2)
        enqueue(m_doc, QLatin1Char('c'));
    m_searchTip->setText(QStringLiteral("正在搜索「%1」…").arg(kw));
    if (m_searchTimer)
        m_searchTimer->start();
    else
        onSearchChunk();
}

void MainWindow::onSearchChunk()
{
    const qint64 token = m_searchToken;
    const QString kw = m_searchKw;
    if (kw.isEmpty() || token != m_searchToken)
        return;
    const int kMax = 200;
    const int kChunk = qMax(12, qMin(64, m_searchQueue.size() / 8));
    int processed = 0;
    // 按时间预算分块：大文档单条 indexOf 可能就要十几毫秒，固定条数会让一帧卡住
    QElapsedTimer budget;
    budget.start();
    while (m_searchCursor < m_searchQueue.size() && processed < kChunk && m_searchCount < kMax) {
        if (processed > 0 && budget.elapsed() >= 12)
            break;
        const QString entry = m_searchQueue.at(m_searchCursor++);
        ++processed;
        const bool diary = entry.startsWith(QLatin1Char('d'));
        TreeStore *store = diary ? m_diary : m_doc;
        TreeNode *n = store ? store->get(entry.mid(1)) : nullptr;
        if (!n)
            continue;
        const QString title = n->data.value("title").toString();
        const QString content = n->data.value("content").toString();
        const int pos = content.indexOf(kw, 0, Qt::CaseInsensitive);
        const bool nameHit = n->name.contains(kw, Qt::CaseInsensitive)
                             || title.contains(kw, Qt::CaseInsensitive);
        if (pos < 0 && !nameHit)
            continue;
        QString snippet;
        if (pos >= 0 && !content.isEmpty()) {
            const int from = qMax(0, pos - 30);
            snippet = content.mid(from, kw.size() + 80).simplified();
            snippet.replace('\n', ' ');
        }
        addSearchResult(diary, n, pos, kw.size(), snippet);
        ++m_searchCount;
    }
    if (m_searchCount >= kMax || m_searchCursor >= m_searchQueue.size()) {
        if (m_searchTip) {
            m_searchTip->setText(m_searchCount == 0 ? QStringLiteral("没有找到匹配「%1」的内容").arg(kw)
                                                    : QStringLiteral("找到 %1 条结果%2（点击可直接打开）")
                                                          .arg(m_searchCount)
                                                          .arg(m_searchCount >= kMax
                                                                   ? QStringLiteral("（仅显示前 200 条）")
                                                                   : QString()));
        }
        return;
    }
    if (m_searchTimer)
        m_searchTimer->start();
    else
        onSearchChunk();
}

void MainWindow::addSearchResult(bool diary, TreeNode *node, int startPos, int len,
                                 const QString &snippetIn)
{
    if (!m_searchResults || !node)
        return;
    QString title = node->data.value("title").toString();
    if (title.isEmpty())
        title = node->name;
    QString snippet = snippetIn;
    if (snippet.isEmpty() && startPos >= 0) {
        const QString content = node->data.value("content").toString();
        if (!content.isEmpty()) {
            const int from = qMax(0, startPos - 30);
            snippet = content.mid(from, len + 80).simplified();
            snippet.replace('\n', ' ');
        }
    }
    QString prefix = diary ? QStringLiteral("📅 日记") : QStringLiteral("📄 文档");
    QString text = QStringLiteral("%1　%2").arg(prefix, title);
    if (!snippet.isEmpty())
        text += QStringLiteral("\n        …%1…").arg(snippet);
    auto *item = new QListWidgetItem(text, m_searchResults);
    item->setData(Qt::UserRole, diary ? QStringLiteral("diary") : QStringLiteral("doc"));
    item->setData(Qt::UserRole + 1, node->id);
    item->setData(Qt::UserRole + 2, startPos);
    item->setToolTip(node->name);
}

// ============================================================ 检索高亮

void MainWindow::applySearchHighlight()
{
    if (m_searchResultDelegate)
        m_searchResultDelegate->setKeyword(m_searchKw);
    if (m_diaryTreeDelegate)
        m_diaryTreeDelegate->setKeyword(m_searchKw);
    if (m_docTreeDelegate)
        m_docTreeDelegate->setKeyword(m_searchKw);
}

void MainWindow::clearEditorHighlight()
{
    m_highlightKw.clear();
    m_highlightPos = -1;
    if (m_editor)
        m_editor->setExtraSelections(QList<QTextEdit::ExtraSelection>());
}

void MainWindow::highlightEditorKeyword(const QString &kw, int preferredPos)
{
    m_highlightKw = kw.trimmed();
    m_highlightPos = preferredPos;
    if (!m_editor)
        return;
    QList<QTextEdit::ExtraSelection> sels;
    if (m_highlightKw.isEmpty()) {
        m_editor->setExtraSelections(sels);
        return;
    }
    QTextCharFormat fmt;
    fmt.setBackground(QColor(255, 224, 120));
    fmt.setForeground(QColor(110, 42, 0));
    QTextCursor first;
    int from = 0;
    const int kMax = 200;
    // 关键词不存在时会扫完整个文档：实测 2MB 正文一次 highlight 要 ~75ms，
    // 每输入一个字符就重新高亮会明显卡顿。这里加时间预算（12ms），
    // 超时先返回已找到的命中，避免一次高亮拖住界面。
    QElapsedTimer budget;
    budget.start();
    while (sels.size() < kMax) {
        if (budget.elapsed() > 12)
            break;
        QTextCursor found = m_editor->document()->find(m_highlightKw, from);
        if (found.isNull())
            break;
        QTextEdit::ExtraSelection es;
        es.cursor = found;
        es.format = fmt;
        sels.append(es);
        if (first.isNull()
            || (preferredPos >= 0
                && qAbs(found.selectionStart() - preferredPos) < qAbs(first.selectionStart() - preferredPos)))
            first = found;
        from = found.selectionEnd();
        if (from <= found.selectionStart())
            break;
    }
    m_editor->setExtraSelections(sels);
    if (!first.isNull()) {
        QTextCursor cur = first;
        cur.clearSelection();
        m_editor->setTextCursor(cur);
        m_editor->ensureCursorVisible();
    } else if (preferredPos >= 0 && preferredPos < m_editor->document()->characterCount()) {
        QTextCursor cur(m_editor->document());
        cur.setPosition(preferredPos);
        m_editor->setTextCursor(cur);
        m_editor->ensureCursorVisible();
    }
}
