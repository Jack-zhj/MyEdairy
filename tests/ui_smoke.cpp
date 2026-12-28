// 界面离屏冒烟测试：构造工作目录数据 -> 创建 MainWindow -> 各页面截图 -> 编辑保存 -> 退出加密
#include <QApplication>
#include <QMainWindow>
#include <QJsonObject>
#include <QPointer>
#include <QClipboard>
#include <QComboBox>
#include <QLineEdit>
#include <QTextEdit>
#include <QTreeWidget>
#include <QLabel>
#include <QListWidget>
#include <QPushButton>
#include <QSplitter>
#include <QMenu>
#include <QMimeData>
#include <QAction>
#include <QStackedWidget>
#include <QLayout>
#include <QTest>
#include <QDir>
#include <QJsonDocument>
#include <QFile>
#include <QFileInfo>
#include <QGraphicsEffect>
#include <QDateTime>
#include <QThread>
#include <QMessageBox>
#include <QTimer>
#include <QMouseEvent>
#include <QTextDocument>
#include <QTextCursor>
#include <QTextFrameFormat>
#include <functional>
#include <cstdio>

#define private public
#define protected public
#include "../src/mainwindow.h"
#undef private
#undef protected

#include "../src/treemodel.h"
#include "../src/docimport.h"
#include "../src/htmlstore.h"
#include "../src/images.h"
#include "../src/vault.h"
#include "../src/widgets.h"
#include "../src/authdialog.h"

static int failures = 0;
#define CHECK(cond, msg) do { if (!(cond)) { ++failures; fprintf(stderr, "FAIL: %s\n", msg); fflush(stderr); } else { fprintf(stderr, "ok: %s\n", msg); fflush(stderr); } } while (0)

static void pump(int ms = 120)
{
    QDateTime end = QDateTime::currentDateTime().addMSecs(ms);
    while (QDateTime::currentDateTime() < end) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
        QThread::msleep(10);
    }
}

static void shot(QWidget *w, const QString &path)
{
    pump(150);
    QPixmap pm = w->grab();
    bool ok = pm.save(path);
    fprintf(stderr, "shot %s %dx%d ok=%d\n", path.toUtf8().constData(), pm.width(), pm.height(), int(ok));
}

// 导出函数结束时会弹出“导出完成”模态提示；测试中自动关闭，避免阻塞
static QTimer *g_modalCloser = nullptr;
static void startAutoClose()
{
    if (g_modalCloser)
        return;
    g_modalCloser = new QTimer(qApp);
    QObject::connect(g_modalCloser, &QTimer::timeout, []() {
        QWidget *w = QApplication::activeModalWidget();
        if (!w)
            return;
        if (QMessageBox *mb = qobject_cast<QMessageBox *>(w))
            mb->accept();
        else
            w->close();
    });
    g_modalCloser->start(100);
}
static void stopAutoClose()
{
    if (g_modalCloser) {
        g_modalCloser->stop();
        delete g_modalCloser;
        g_modalCloser = nullptr;
    }
}

int main(int argc, char **argv)
{
    if (qEnvironmentVariableIsSet("NOTEPAD_UI_OFFSCREEN"))
        qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc, argv);
    QFont f(QStringLiteral("Microsoft YaHei"));
    f.setPointSize(12);
    app.setFont(f);

    QString base = QDir::currentPath() + "/../ui_tmp";
    QDir(base).removeRecursively();
    QString appDir = base + "/app";
    QString workDir = base + "/work";
    QString shotDir = QDir::currentPath() + "/../ui_shots";
    QDir().mkpath(appDir + "/Data");
    QDir().mkpath(workDir);
    QDir().mkpath(shotDir);

    Images::setBaseDir(workDir);

    // ---------- 构造日记数据
    {
        TreeStore st(workDir + "/日记目录.json");
        st.add(QStringLiteral("2024年"), "folder");
        QString folderId = st.findByParentName(QStringLiteral("2024年"), "folder", st.root)->id;
        st.add(QStringLiteral("2024-12-31"), "diary", folderId, QJsonObject{
            {"title", "年终总结"}, {"mood", "开心"}, {"tags", "总结,生活"},
            {"content", "年终总结正文"},
            {"content_html", "<h2>年终总结</h2><p>今年完成了 <b>记账本Pro</b> 的云同步，也把记事本用 C++ 重写了。</p>"}
        });
        QStringList dates = {"2025-12-18", "2025-12-19", "2025-12-20", "2025-12-21", "2025-12-22"};
        QStringList titles = {"普通的一天", "项目启动", "编译踩坑", "界面重构", "C++ 重写完成"};
        QStringList moods = {"平静", "开心", "疲惫", "专注", "开心"};
        for (int i = 0; i < dates.size(); ++i) {
            QJsonObject data;
            data["title"] = titles[i];
            data["mood"] = moods[i];
            data["tags"] = "日记,记录";
            QString plain = QString("%1\n今天把 C++ 版记事本继续推进了一步，加密仓库与原有数据完全兼容。").arg(titles[i]);
            data["content"] = plain;
            QString html = QString("<h2>%1</h2><p>今天把 <b>C++ 版记事本</b> 继续推进了一步，<span style=\"color:#c0392b\">加密仓库</span>与原有数据完全兼容。</p><p>列表：</p><ul><li>启动更快</li><li>内存更省</li><li>鼠标不跳</li></ul>").arg(titles[i]);
            data["content_html"] = html;
            data["updatedAt"] = (double)QDateTime::currentMSecsSinceEpoch();
            st.add(dates[i], "diary", QString(), data);
        }
        st.save(true, true);
    }

    // ---------- 构造文档数据
    QString mdDocId, codeDocId, richDocId, bigDocId;
    {
        TreeStore st(workDir + "/文档目录.json");
        st.add(QStringLiteral("工作"), "folder");
        QString folderId = st.findByParentName(QStringLiteral("工作"), "folder", st.root)->id;
        TreeNode *a = st.add(QStringLiteral("项目周报"), "doc", folderId, QJsonObject{
            {"title", "项目周报"}, {"md", true}, {"ext", ".md"},
            {"content", "# 本周进展\n\n- 完成 DEDV1 仓库读写\n- 完成 **Markdown** 预览\n\n```cpp\nint main() { return 0; }\n```\n"}
        });
        mdDocId = a->id;
        TreeNode *b = st.add(QStringLiteral("排序算法.cpp"), "doc", folderId, QJsonObject{
            {"title", "排序算法.cpp"}, {"ext", ".cpp"},
            {"content", "#include <vector>\n\nvoid quickSort(std::vector<int> &a, int l, int r) {\n    // 快速排序\n    if (l >= r) return;\n}\n"}
        });
        codeDocId = b->id;
        TreeNode *c = st.add(QStringLiteral("会议纪要"), "doc", QString(), QJsonObject{
            {"title", "会议纪要"},
            {"content", "会议纪要正文"},
            {"content_html", "<h1 style=\"font-size:22px\">会议纪要</h1><p>讨论了 <b>同步策略</b> 与导出格式。</p><table border=\"1\" cellspacing=\"0\" cellpadding=\"4\"><tr><th>事项</th><th>负责人</th></tr><tr><td>加密仓库</td><td>我</td></tr></table>"}
        });
        richDocId = c->id;
        QString big;
        for (int i = 0; i < 400; ++i)
            big += QString("<p>第 %1 段：这是一段用于测试滚动与排版的长文档内容，包含中文标点，以及 English words。</p>").arg(i + 1);
        TreeNode *d = st.add(QStringLiteral("长文档"), "doc", QString(), QJsonObject{
            {"title", "长文档"}, {"content", "长文档"}, {"content_html", big}
        });
        bigDocId = d->id;
        st.save(true, true);
    }

    AppPaths paths;
    paths.appDir = appDir;
    paths.dataDir = appDir + "/Data";
    paths.workDir = workDir;
    paths.iniPath = appDir + "/Config.ini";
    paths.vaultPath = paths.dataDir + "/我的记事本.data";

    // ---------- 登录 / 注册对话框截图（首次无账号状态）
    {
        AuthDialog ad(workDir, paths.iniPath, paths.dataDir, paths.vaultPath);
        ad.show();
        pump(150);
        shot(&ad, shotDir + "/00_login.png");
        for (QPushButton *b : ad.findChildren<QPushButton *>()) {
            if (b->isVisible() && (b->text().contains(QStringLiteral("创建")) || b->text().contains(QStringLiteral("注册")))) {
                b->click();
                break;
            }
        }
        pump(150);
        shot(&ad, shotDir + "/00b_register.png");
        for (QPushButton *b : ad.findChildren<QPushButton *>()) {
            if (b->isVisible() && b->text().contains(QStringLiteral("返回登录"))) {
                b->click();
                break;
            }
        }
        pump(150);
        shot(&ad, shotDir + "/00c_login.png");
        CHECK(ad.height() <= 540, "登录/注册窗口高度紧凑（<=540px）");
        CHECK(ad.findChild<QWidget *>("authBar") != nullptr, "登录窗口使用紧凑自定义标题栏");
        CHECK(ad.windowTitle().contains(QStringLiteral("v2.10")) && ad.windowTitle().contains(QStringLiteral("记事本")),
              "登录窗口标题显示版本号 v2.10");
        ad.close();
    }

    QJsonObject account;
    account["username"] = "测试用户";
    // 用真实账号结构（make）保证 account.json 可校验
    account = Account::make("测试用户", "test-pass-123", "我的小学", "光明小学");
    {
        QFile af(workDir + "/account.json");
        af.open(QIODevice::WriteOnly);
        af.write(QJsonDocument(account).toJson(QJsonDocument::Indented));
        af.close();
    }

    MainWindow *win = new MainWindow(paths, account, "test-pass-123");
    win->resize(1320, 840);
    win->show();
    pump(300);
    CHECK(win->windowTitle().contains(QStringLiteral("v2.10")),
          "登录后主窗口标题显示版本号 v2.10");
    {
        bool homeHasVersion = false;
        for (QLabel *l : win->findChildren<QLabel *>())
            if (l->text().contains(QStringLiteral("v2.10")) && l->text().contains(QStringLiteral("更新日期")))
                homeHasVersion = true;
        CHECK(homeHasVersion, "登录后首页显示版本号与更新日期");
    }

    fprintf(stderr, "home: diary=%d doc=%d\n", win->m_diary->nodes.size(), win->m_doc->nodes.size());
    shot(win, shotDir + "/01_home.png");

    // ---------- 日记页
    win->goModule("diary");
    pump(100);
    TreeNode *dnode = nullptr;
    for (auto &n : win->m_diary->nodes) {
        if (n.name == "2025-12-22") { dnode = win->m_diary->get(n.id); break; }
    }
    CHECK(dnode != nullptr, "找到 2025-12-22 日记节点");
    const QString dnodeId = dnode ? dnode->id : QString();
    if (dnode) {
        win->openNode(true, dnode);
        pump(150);
        shot(win, shotDir + "/02_diary.png");
        CHECK(win->m_editor->toPlainText().contains("C++ 版记事本"), "日记富文本正确还原");
        CHECK(win->m_titleEdit->text() == "C++ 重写完成", "日记标题正确显示");
        CHECK(win->m_moodCombo->currentText() == "开心", "心情正确回显");
    }

    // 模拟编辑后再切换节点，确认不丢内容
    if (dnode) {
        QTextCursor c = win->m_editor->textCursor();
        c.movePosition(QTextCursor::End);
        win->m_editor->setTextCursor(c);
        win->m_editor->insertPlainText(QStringLiteral("【追加内容】"));
        win->onEditorModified();
        pump(1100);   // 等待 800ms 防抖保存落盘
        win->flushSave();
    }
    {
        TreeStore st(workDir + "/日记目录.json");
        bool found = false;
        for (auto &n : st.nodes)
            if (n.name == "2025-12-22" && n.data.value("content_html").toString().contains("追加内容"))
                found = true;
        bool foundPlain = false;
        for (auto &n : st.nodes)
            if (n.name == "2025-12-22" && n.data.value("content").toString().contains("追加内容"))
                foundPlain = true;
        CHECK(found, "编辑内容已写入节点 content_html（z1 打包）");
        fprintf(stderr, "plain_has_append=%d\n", int(foundPlain));
    }

    // ---------- 文档页
    win->goModule("doc");
    pump(100);
    win->openNode(false, win->m_doc->get(richDocId));
    pump(120);
    shot(win, shotDir + "/03_doc_rich.png");

    win->openNode(false, win->m_doc->get(mdDocId));
    pump(120);
    shot(win, shotDir + "/04_doc_md_edit.png");
    win->togglePreview();
    pump(150);
    shot(win, shotDir + "/05_doc_md_preview.png");
    CHECK(win->m_editor->toPlainText().contains("本周进展"), "Markdown 预览包含标题文本");
    win->togglePreview();
    pump(100);

    win->openNode(false, win->m_doc->get(codeDocId));
    pump(100);
    win->togglePreview();
    pump(120);
    shot(win, shotDir + "/06_doc_code_preview.png");
    win->togglePreview();

    win->openNode(false, win->m_doc->get(bigDocId));
    pump(120);
    shot(win, shotDir + "/07_doc_big.png");
    CHECK(win->m_editor->document()->isUndoRedoEnabled(), "大文档加载后恢复撤销/重做能力");
    CHECK(win->m_editor->toPlainText().contains(QStringLiteral("第 400 段")), "大文档正文完整加载");
    CHECK(!win->m_loadMask || !win->m_loadMask->isVisible(), "大文档加载完成后隐藏加载遮罩");

    // 仅修改标题/标签时不应重新序列化整篇正文（大文档保存性能优化）
    {
        win->openNode(false, win->m_doc->get(richDocId));
        pump(60);
        const QString beforeHtml = win->m_doc->get(richDocId)->data.value("content_html").toString();
        win->m_titleEdit->setText(QStringLiteral("会议纪要（改标题）"));
        win->flushSave();
        TreeNode *rn = win->m_doc->get(richDocId);
        CHECK(rn && rn->data.value("title").toString() == QStringLiteral("会议纪要（改标题）"), "仅修改标题可正常保存");
        CHECK(rn && rn->data.value("content_html").toString() == beforeHtml, "仅修改标题不重建正文 HTML");
        win->m_titleEdit->setText(QStringLiteral("会议纪要"));
        win->flushSave();
    }

    // 正文格 / 分隔状态
    fprintf(stderr, "tree diary top=%d doc top=%d\n",
            win->m_diaryTree ? win->m_diaryTree->topLevelItemCount() : -1,
            win->m_docTree ? win->m_docTree->topLevelItemCount() : -1);

    // ---------- 新增功能：Markdown 模式切换 / 上下一天 / 专注全屏 / 导出目录树 / 粘贴图片 / 快捷键
    win->openNode(false, win->m_doc->get(richDocId));
    pump(80);
    win->toggleMarkdownMode();
    pump(80);
    CHECK(win->m_mdMode, "富文本文档切换为 Markdown 模式");
    win->toggleMarkdownMode();
    pump(80);
    CHECK(!win->m_mdMode, "Markdown 文档切回富文本模式");
    fprintf(stderr, "md roundtrip chars=%d\n", win->m_editor->toPlainText().size());

    win->goModule("diary");
    if (!dnodeId.isEmpty()) win->openNode(true, win->m_diary->get(dnodeId));
    pump(80);
    win->gotoAdjacentDay(1);
    pump(120);
    TreeNode *nd = win->currentNode();
    CHECK(nd && nd->name == "2025-12-23", "下一天自动创建 2025-12-23 日记");
    win->gotoAdjacentDay(-1);
    pump(120);
    nd = win->currentNode();
    CHECK(nd && nd->name == "2025-12-22", "上一天回到 2025-12-22 日记");

    win->toggleFocusFullscreen();
    pump(200);
    CHECK(win->m_focusFs && !win->m_titleBar->isVisible() && !win->m_navBar->isVisible(), "专注全屏隐藏外框");
    win->toggleFocusFullscreen();
    pump(200);
    CHECK(!win->m_focusFs && win->m_titleBar->isVisible(), "退出专注全屏恢复外框");

    {
        TreeStore *st = win->m_doc;
        TreeNode *folder = nullptr;
        for (auto &n : st->nodes) if (n.name == "工作" && n.kind == "folder") folder = st->get(n.id);
        CHECK(folder != nullptr, "找到 工作 目录");
        if (folder) {
            QString out = base + "/export_test";
            QDir(out).removeRecursively();
            QDir().mkpath(out);
            startAutoClose();
            win->exportFolderTree(false, folder->id, out);
            pump(100);
            fprintf(stderr, "export tree: %s\n", QDir(out + "/工作").entryList(QDir::Files).join("|").toUtf8().constData());
            CHECK(QFile::exists(out + "/工作/项目周报.md"), "导出目录树：Markdown 文档导出为 .md");
            CHECK(QFile::exists(out + "/工作/排序算法.cpp.txt"), "导出目录树：普通文档导出为 .txt");
        }
    }

    {
        QString imgDir = workDir + "/图片";
        QDir().mkpath(imgDir);
        QImage red(48, 32, QImage::Format_RGB32);
        red.fill(QColor("#cc3333"));
        red.save(imgDir + "/pic_test.png");
        TreeStore *st = win->m_doc;
        QJsonObject d;
        d["title"] = "带图文档";
        d["content"] = "看图";
        d["content_html"] = "<p>看图</p><p><img src=\"图片/pic_test.png\" width=\"48\" height=\"32\" /></p>";
        TreeNode *imgDoc = st->add("带图文档", "doc", st->root, d);
        st->save(true, true);
        win->goModule("doc");
        win->rebuildTree(false);
        win->openNode(false, st->get(imgDoc->id));
        pump(100);
        CHECK(win->m_editor->toHtml().contains("pic_test"), "带图文档图片引用加载");
        QImage green(20, 20, QImage::Format_RGB32);
        green.fill(QColor("#33aa55"));
        QApplication::clipboard()->setImage(green);
        pump(60);
        win->pasteImageFromClipboard();
        pump(120);
        win->flushSave();
        QString savedHtml = st->get(imgDoc->id)->data.value("content_html").toString();
        if (HtmlStore::isPacked(savedHtml)) savedHtml = HtmlStore::unpack(savedHtml);
        CHECK(savedHtml.contains("图片/"), "粘贴图片后正文含 图片/ 相对路径");
        fprintf(stderr, "img html: %s\n", savedHtml.left(300).toUtf8().constData());

        // ---------- 导出当前文件（带图片，savePath 直传即只选一次路径）：验证各格式产物
        startAutoClose();
        {
            const QString outDir = base + "/export_files";
            QDir(outDir).removeRecursively();
            QDir().mkpath(outDir);
            const QString id = imgDoc->id;
            auto readAll = [](const QString &p) {
                QFile f(p);
                return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
            };
            win->exportNodeToFile(false, id, "md", outDir + "/带图导出.md");
            const QString mdTxt = QString::fromUtf8(readAll(outDir + "/带图导出.md"));
            fprintf(stderr, "export md: %s\n", mdTxt.left(240).toUtf8().constData());
            CHECK(mdTxt.contains("带图导出.assets/")
                      && QDir(outDir + "/带图导出.assets").entryList(QDir::Files).size() > 0,
                  "导出 Markdown：图片复制到 .assets 并改写相对链接");

            win->exportNodeToFile(false, id, "html", outDir + "/带图导出.html");
            const QString htmlTxt = QString::fromUtf8(readAll(outDir + "/带图导出.html"));
            CHECK(htmlTxt.contains("data:image/") && !htmlTxt.contains("src=\"图片/"), "导出 HTML：图片 base64 内嵌");

            win->exportNodeToFile(false, id, "txt", outDir + "/带图导出.txt");
            CHECK(QString::fromUtf8(readAll(outDir + "/带图导出.txt")).contains("看图"), "导出 TXT 含正文");

            win->exportNodeToFile(false, id, "docx", outDir + "/带图导出.docx");
            const QByteArray docx = readAll(outDir + "/带图导出.docx");
            CHECK(docx.startsWith("PK") && docx.contains("word/media/image"), "导出 DOCX 含内嵌图片");

            win->exportNodeToFile(false, id, "pdf", outDir + "/带图导出.pdf");
            const QByteArray pdf = readAll(outDir + "/带图导出.pdf");
            CHECK(pdf.startsWith("%PDF") && pdf.size() > 2000, "导出 PDF 生成有效文件");

            win->exportNodeToFile(false, id, "rtf", outDir + "/带图导出.rtf");
            const QByteArray rtf = readAll(outDir + "/带图导出.rtf");
            CHECK(rtf.startsWith("{\\rtf") && rtf.contains("\\pict") && rtf.contains("pngblip"), "导出 RTF 含 \\pict 图片");

            win->exportNodeToFile(false, id, "odt", outDir + "/带图导出.odt");
            const QByteArray odt = readAll(outDir + "/带图导出.odt");
            CHECK(odt.startsWith("PK") && odt.size() > 1000, "导出 ODT 生成有效文件");
        }
        stopAutoClose();
    }

    {
        win->goModule("diary");
        win->activateWindow(); win->raise(); pump(150);
        int before = 0;
        for (auto &n : win->m_diary->nodes) if (n.kind == "diary") ++before;
        QTest::keyClick(win, Qt::Key_N, Qt::ControlModifier);
        pump(300);
        int after = 0;
        for (auto &n : win->m_diary->nodes) if (n.kind == "diary") ++after;
        fprintf(stderr, "shortcut Ctrl+N: diaries %d -> %d\n", before, after);
        CHECK(after == before + 1, "快捷键 Ctrl+N 新建今日日记");
        if (after == before + 1) {
            const QString today = QDate::currentDate().toString("yyyy-MM-dd");
            for (auto it = win->m_diary->nodes.begin(); it != win->m_diary->nodes.end(); ) {
                if (it.value().kind == "diary" && it.value().name == today) it = win->m_diary->nodes.erase(it);
                else ++it;
            }
            win->m_diary->markDirty();
            win->m_diary->save();
            win->rebuildTree(true);
        }
    }

    // ---------- 搜索页
    win->goModule("search");
    pump(100);
    win->m_searchEdit->setText(QStringLiteral("C++"));
    win->doSearch();
    pump(200);
    shot(win, shotDir + "/08_search.png");
    fprintf(stderr, "search results=%d\n", win->m_searchResults->count());
    CHECK(win->m_searchResults->count() > 0, "搜索 C++ 有结果");

    // ---------- 移除左侧搜索模块 + 检索高亮
    {
        bool hasSearchNav = false;
        for (QPushButton *b : win->m_navButtons)
            if (b->property("module").toString() == QLatin1String("search"))
                hasSearchNav = true;
        CHECK(!hasSearchNav && win->m_navButtons.size() == 4, "最左侧导航已移除搜索模块");
        CHECK(win->m_searchResultDelegate && win->m_searchResultDelegate->keyword() == QStringLiteral("C++"),
              "搜索结果列表按关键词高亮");
        QListWidgetItem *hit = nullptr;
        for (int i = 0; i < win->m_searchResults->count(); ++i) {
            QListWidgetItem *it = win->m_searchResults->item(i);
            if (it->text().contains(QStringLiteral("…"))) { hit = it; break; }
        }
        if (!hit) hit = win->m_searchResults->item(0);
        if (hit) {
            QTest::mouseClick(win->m_searchResults->viewport(), Qt::LeftButton, Qt::NoModifier,
                              win->m_searchResults->visualItemRect(hit).center());
            pump(100);
            const QString kw = QStringLiteral("C++");
            const bool diaryHit = (hit->data(Qt::UserRole).toString() == QLatin1String("diary"));
            CHECK(win->m_editor->extraSelections().size() > 0, "点击搜索结果后正文高亮命中内容");
            CHECK((diaryHit ? win->m_diaryTreeDelegate : win->m_docTreeDelegate)->keyword() == kw,
                  "跳转后目录树保持命中高亮");
        }
        // 侧栏筛选高亮：取某个文档标题中的关键字作为筛选词
        win->goModule("doc");
        QString docKw;
        for (TreeNode *n : win->m_doc->allDescendants(win->m_doc->root)) {
            if (n->kind == QLatin1String("doc") && n->name.size() >= 2) {
                docKw = n->name.mid(0, 2);
                break;
            }
        }
        win->m_docFilter->setText(docKw);
        pump(80);
        int boldHits = 0;
        for (int i = 0; i < win->m_docTree->topLevelItemCount(); ++i) {
            std::function<int(QTreeWidgetItem *)> walk = [&](QTreeWidgetItem *it) -> int {
                int n = it->font(0).bold() ? 1 : 0;
                for (int j = 0; j < it->childCount(); ++j) n += walk(it->child(j));
                return n;
            };
            boldHits += walk(win->m_docTree->topLevelItem(i));
        }
        CHECK(boldHits > 0 && win->m_docTreeDelegate->keyword() == docKw,
              "侧栏按标题/内容筛选时命中文件高亮显示");
        win->m_docFilter->clear();
        pump(60);
    }

    // ---------- 侧栏收缩与拖拽宽度 / 拖拽移动 / 右键目录迁移
    {
        win->goModule("doc");
        win->toggleSidebarCollapsed(true);
        pump(80);
        CHECK(!win->m_docSidebar->isVisible() && win->m_sideExpandBtn->isVisible(),
              "左侧目录栏可一键收起并显示展开按钮");
        win->toggleSidebarCollapsed(false);
        pump(80);
        CHECK(win->m_docSidebar->isVisible() && !win->m_sideExpandBtn->isVisible(),
              "左侧目录栏可恢复展开");
        QList<int> sizes = win->m_sideSplitter->sizes();
        int sideIdx = -1, rightIdx = -1;
        for (int i = 0; i < win->m_sideSplitter->count(); ++i) {
            QWidget *wd = win->m_sideSplitter->widget(i);
            if (wd == win->m_docSidebar) sideIdx = i;
            else if (wd != win->m_diarySidebar) rightIdx = i;
        }
        if (sideIdx >= 0 && rightIdx >= 0 && sizes.size() > qMax(sideIdx, rightIdx)) {
            win->m_splitterDragging = true;
            sizes[sideIdx] = 340;
            sizes[rightIdx] = qMax(300, win->m_sideSplitter->width() - 340);
            win->m_sideSplitter->setSizes(sizes);
            win->onSidebarSplitterMoved(0, 0);
            win->m_splitterDragging = false;
            pump(80);
        }
        CHECK(win->m_sidebarUserResized && win->m_sidebarWidth >= 320,
              "目录栏支持左右拖拽调整宽度并持久化");

        // 左键拖拽 MIME 解析 + 目录迁移
        QMimeData dragMime;
        dragMime.setData(QLatin1String("application/x-myedairy-nodes"), "c|abc,def");
        CHECK(NodeTreeWidget::parseDraggedIds(&dragMime, QStringLiteral("c")) == QStringList() << "abc" << "def",
              "树控件拖拽数据支持多节点");
        TreeNode *folder = nullptr;
        TreeNode *docNode = nullptr;
        const QVector<TreeNode *> all = win->m_doc->allDescendants(win->m_doc->root);
        for (TreeNode *d : all) {
            if (d->kind != QLatin1String("doc")) continue;
            for (TreeNode *f : all) {
                if (f->kind != QLatin1String("folder")) continue;
                if (d->parent != f->id && !win->m_doc->isDescendant(f->id, d->id)) {
                    docNode = d;
                    folder = f;
                    break;
                }
            }
            if (docNode && folder) break;
        }
        if (folder && docNode) {
            const QString oldParent = docNode->parent;
            win->handleTreeDrop(false, QStringList() << docNode->id, folder->id);
            pump(60);
            CHECK(win->m_doc->get(docNode->id)->parent == folder->id && oldParent != folder->id,
                  "左键拖拽可将文件移动到任意目录");
            auto findItemLocal = [](QTreeWidget *tw, const QString &id) -> QTreeWidgetItem * {
                for (int i = 0; i < tw->topLevelItemCount(); ++i) {
                    std::function<QTreeWidgetItem *(QTreeWidgetItem *)> walk =
                        [&](QTreeWidgetItem *it) -> QTreeWidgetItem * {
                        if (it->data(0, Qt::UserRole).toString() == id) return it;
                        for (int j = 0; j < it->childCount(); ++j)
                            if (auto *r = walk(it->child(j))) return r;
                        return nullptr;
                    };
                    if (auto *r = walk(tw->topLevelItem(i))) return r;
                }
                return nullptr;
            };
            if (QTreeWidgetItem *it = findItemLocal(win->m_docTree, docNode->id)) {
                QMenu *m = win->buildTreeMenu(false, win->m_docTree->visualItemRect(it).center());
                bool hasMigrate = false;
                for (QAction *a : m->actions())
                    if (a->text().contains(QStringLiteral("选择目录迁移"))) hasMigrate = true;
                delete m;
                CHECK(hasMigrate, "右键菜单支持选择目录迁移");
            }
        }
        // 恢复响应式默认宽度，保证后续分辨率断言不受影响
        win->m_sidebarUserResized = false;
        win->m_layoutTier = -1;
        win->applyResponsiveLayout();
    }

    // ---------- 设置页
    win->goModule("settings");
    pump(150);
    shot(win, shotDir + "/09_settings.png");

    // ---------- 主题切换（深/浅各截一张）
    win->goModule("diary");
    if (!dnodeId.isEmpty()) win->openNode(true, win->m_diary->get(dnodeId));
    win->applyTheme("classic", false);
    pump(100);
    shot(win, shotDir + "/10_theme_classic.png");
    win->applyTheme("ink", false);
    pump(100);
    shot(win, shotDir + "/11_theme_ink.png");

    // ---------- 响应式布局：小窗口 / 大窗口
    win->applyTheme("classic", false);
    win->goModule("diary");
    if (!dnodeId.isEmpty()) win->openNodeById(true, dnodeId);
    win->resize(980, 640);
    pump(180);
    shot(win, shotDir + "/12_resp_small.png");
    CHECK(win->m_diarySidebar->width() == 238, "小窗口（<1020）侧栏收窄为 238");
    CHECK(win->m_navBar->width() == 54, "小窗口导航条收窄为 54");
    CHECK(win->m_exportBtn->isVisible(), "编辑界面显示导出当前文件按钮");
    win->resize(1560, 940);
    pump(180);
    shot(win, shotDir + "/13_resp_large.png");
    CHECK(win->m_diarySidebar->width() == 272, "中窗口侧栏为 272");
    win->resize(1760, 1000);
    pump(180);
    CHECK(win->m_diarySidebar->width() == 300, "大窗口侧栏放宽到 300");
    shot(win, shotDir + "/14_resp_xlarge.png");
    win->resize(1320, 840);
    pump(150);

    // ---------- PDF 导入后格式栏可用，不误判为 Markdown 源码模式
    {
        const QString pdfPath = QDir::currentPath() + "/../../tests/fmtdata/sample_cn.pdf";
        if (QFile::exists(pdfPath)) {
            DocImport::Result r = DocImport::importFile(pdfPath);
            QJsonObject d;
            d["title"] = r.title;
            d["name"] = QFileInfo(pdfPath).fileName();
            d["ext"] = ".pdf";
            d["content"] = r.plain;
            d["content_html"] = r.html;
            d["readonly"] = r.readonly;
            // 不写 md 字段，验证旧数据 / 含 # 或 - 的 PDF 正文不会被误判为 Markdown
            TreeNode *pdfNode = win->m_doc->add(r.title, "doc", win->m_doc->root, d);
            win->m_doc->save(true, true);
            win->goModule("doc");
            win->openNodeById(false, pdfNode->id);
            pump(100);
            CHECK(!win->m_mdMode, "PDF 导入文档不误判为 Markdown 模式");
            CHECK(win->m_fmtBar->isEnabled(), "PDF 导入文档格式栏可用（字号/颜色/背景可修饰）");
            CHECK(win->m_boldBtn->isEnabled() && win->m_sizeCombo->isEnabled(),
                  "格式工具栏按钮与字号框均可用");
        }
    }

    // ---------- 点击灵敏：卡片不挂 QGraphicsEffect；无修改时不重复序列化写盘
    {
        int effectCards = 0;
        for (QWidget *w : win->findChildren<QWidget *>()) {
            if (w->objectName() == "ovCard" && w->graphicsEffect())
                ++effectCards;
        }
        CHECK(effectCards == 0, "卡片不挂 QGraphicsEffect（避免高 DPI 鼠标点击偏移/失灵）");
        CHECK(!win->m_dirty && !win->m_doc->dirty, "加载文档后无脏数据");
        win->flushSave();
        CHECK(!win->m_doc->dirty, "无修改时 flushSave 不重复写盘");
    }

    // ---------- 格式刷：拾取粗体+颜色并刷到另一段文字
    {
        TreeNode *rich = nullptr;
        for (auto &n : win->m_doc->nodes)
            if (n.name == QString::fromUtf8("会议纪要") && n.kind == "doc") rich = win->m_doc->get(n.id);
        if (rich) {
            win->goModule("doc");
            win->openNodeById(false, rich->id);
            pump(100);
            CHECK(win->m_fmtBar->isEnabled() && win->m_brushBtn && win->m_brushBtn->isEnabled(),
                  "格式栏包含可用格式刷按钮");
            QTextEdit *ed = win->m_editor;
            QTextCursor cur = ed->textCursor();
            cur.movePosition(QTextCursor::Start);
            cur.movePosition(QTextCursor::EndOfLine);
            const int anchor = cur.position();
            QTextCharFormat src;
            src.setFontWeight(QFont::Bold);
            src.setForeground(QColor("#c0392b"));
            QTextCursor pick = ed->textCursor();
            pick.setPosition(qMax(0, anchor - 2));
            pick.setPosition(anchor, QTextCursor::KeepAnchor);
            if (pick.selectedText().size() >= 2) {
                pick.mergeCharFormat(src);
                ed->setTextCursor(pick);
                win->toggleFormatBrush(false);
                CHECK(win->m_brushActive && win->m_brushBtn->isChecked(), "格式刷已拾取格式并进入待应用状态");
                // 关键回归：通过真实 viewport 鼠标按下/拖动/释放选取目标文字，
                // 验证事件过滤器挂在 viewport 上（挂到 QTextEdit 本体收不到鼠标事件）
                QTextCursor c0(ed->document());
                c0.setPosition(0);
                QTextCursor c1(ed->document());
                c1.setPosition(2);
                const QRect r0 = ed->cursorRect(c0);
                const QRect r1 = ed->cursorRect(c1);
                const QPoint p1(r0.left() + 1, r0.center().y());
                const QPoint p2(r1.center().x(), r1.center().y());
                QMouseEvent press(QEvent::MouseButtonPress, p1, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                QApplication::sendEvent(ed->viewport(), &press);
                QMouseEvent moveEv(QEvent::MouseMove, p2, Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
                QApplication::sendEvent(ed->viewport(), &moveEv);
                QMouseEvent release(QEvent::MouseButtonRelease, p2, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
                QApplication::sendEvent(ed->viewport(), &release);
                pump(80);
                QTextCursor verify = ed->textCursor();
                fprintf(stderr, "  [brush-mouse] sel=%d,%d weight=%d fg=%s active=%d\n",
                        verify.selectionStart(), verify.selectionEnd(), verify.charFormat().fontWeight(),
                        verify.charFormat().foreground().color().name().toUtf8().constData(), win->m_brushActive ? 1 : 0);
                CHECK(verify.hasSelection() && verify.selectionStart() == 0 && verify.selectionEnd() == 2,
                      "真实鼠标拖动选中目标文字");
                verify.setPosition(verify.selectionStart() + 1);
                CHECK(verify.charFormat().fontWeight() >= QFont::Bold
                      && verify.charFormat().foreground().color().name() == QColor("#c0392b").name(),
                      "格式刷将粗体与文字颜色应用到目标文字（真实鼠标事件）");
                CHECK(!win->m_brushActive, "单次格式刷应用后自动退出");
            }
        }
    }

    // ---------- 交互性能：保存/加密/格式刷新节流，重复点击当前节点不重建文档
    {
        CHECK(win->m_saveTimer && win->m_saveTimer->interval() >= 1000, "保存防抖延长，减少整库序列化卡顿");
        CHECK(win->m_vaultTimer && win->m_vaultTimer->interval() >= 5000, "加密写回空闲延迟，避免编辑中阻塞");
        CHECK(win->m_fmtTimer && win->m_fmtTimer->isSingleShot() && win->m_fmtTimer->interval() > 0,
              "格式按钮刷新已节流");
        TreeNode *rich = nullptr;
        for (auto &n : win->m_doc->nodes)
            if (n.name == QString::fromUtf8("会议纪要") && n.kind == "doc") rich = win->m_doc->get(n.id);
        if (rich) {
            win->goModule("doc");
            win->openNodeById(false, rich->id);
            pump(80);
            QTextCursor c = win->m_editor->textCursor();
            c.setPosition(qMin(3, qMax(0, win->m_editor->toPlainText().size())));
            win->m_editor->setTextCursor(c);
            QTextDocument *docBefore = win->m_editor->document();
            win->openNodeById(false, rich->id);
            pump(30);
            CHECK(win->m_editor->document() == docBefore
                  && win->m_editor->textCursor().position() == c.position(),
                  "重复点击当前节点不重建文档、不丢光标");
        }
    }

    // ---------- Markdown 源码模式格式栏不再整栏置灰
    {
        TreeNode *md = nullptr;
        for (auto &n : win->m_doc->nodes)
            if (n.name == QString::fromUtf8("项目周报") && n.kind == "doc") md = win->m_doc->get(n.id);
        if (md) {
            win->goModule("doc");
            win->openNodeById(false, md->id);
            pump(100);
            CHECK(win->m_mdMode && win->m_fmtBar->isEnabled(), "Markdown 源码页格式栏保持可用（不灰化）");
            QTextCursor cur = win->m_editor->textCursor();
            cur.movePosition(QTextCursor::Start);
            cur.setPosition(2, QTextCursor::KeepAnchor);
            win->m_editor->setTextCursor(cur);
            win->formatBold();
            CHECK(win->m_editor->toPlainText().startsWith(QStringLiteral("**#")),
                  "Markdown 源码页粗体按钮写入 ** 标记");
            win->m_editor->undo();
            // 光标停在 **Markdown** 内部时自动识别包裹标记，并刷到目标文字
            const QString mdText = win->m_editor->toPlainText();
            const int inside = mdText.indexOf(QStringLiteral("Markdown")) + 2;
            if (inside > 2) {
                QTextCursor c(win->m_editor->document());
                c.setPosition(inside);
                win->m_editor->setTextCursor(c);
                win->toggleFormatBrush(false);
                CHECK(win->m_brushActive && win->m_brushMdPrefix == QStringLiteral("**"),
                      "Markdown 格式刷可从光标所在粗体内部拾取 ** 标记");
                const int w1 = mdText.indexOf(QStringLiteral("DEDV1"));
                if (w1 >= 0) {
                    QTextCursor dst(win->m_editor->document());
                    dst.setPosition(w1);
                    dst.setPosition(w1 + 5, QTextCursor::KeepAnchor);
                    win->m_editor->setTextCursor(dst);
                    win->applyFormatBrush();
                    CHECK(win->m_editor->toPlainText().contains(QStringLiteral("**DEDV1**")),
                          "Markdown 格式刷将 ** 标记刷到目标文字");
                    win->m_editor->undo();
                }
            }
        }
    }

    // ---------- v2.6：表格自定义宽高/边框磅值 + 一键 MD 代码修饰
    {
        TreeNode *rich = nullptr;
        TreeNode *md = nullptr;
        for (auto &n : win->m_doc->nodes) {
            if (n.name == QString::fromUtf8("会议纪要") && n.kind == "doc") rich = win->m_doc->get(n.id);
            if (n.name == QString::fromUtf8("项目周报") && n.kind == "doc") md = win->m_doc->get(n.id);
        }
        if (rich) {
            win->goModule("doc");
            win->openNodeById(false, rich->id);
            pump(60);
            win->m_editor->setHtml(QStringLiteral(
                "<table border=\"1\" cellpadding=\"4\" width=\"100%\"><tr><td><p>单元格</p></td></tr></table>"));
            QTextCursor tc(win->m_editor->document());
            tc.setPosition(2);
            win->m_editor->setTextCursor(tc);
            TableStyleProps p;
            p.percentWidth = true;
            p.widthValue = 70;
            p.borderPt = 2.5;
            p.borderColor = QStringLiteral("#336699");
            p.borderStyle = QTextFrameFormat::BorderStyle_Solid;
            p.cellPaddingPx = 8;
            p.minRowHeightPx = 36;
            p.fixedRowHeight = false;
            CHECK(win->applyTableStyle(p), "表格属性可应用到光标所在表格");
            const QString th = win->m_editor->toHtml();
            CHECK(th.contains(QStringLiteral("width=\"70%\""))
                  && th.contains(QStringLiteral("border=\"2.5\""))
                  && th.contains(QStringLiteral("line-height:36")),
                  "表格宽度、边框磅值与行高写入 HTML 并保留");
            win->m_editor->undo();
        }
        if (md) {
            win->goModule("doc");
            win->openNodeById(false, md->id);
            pump(60);
            win->m_mdMode = true;
            win->m_editor->setPlainText(QStringLiteral("{\n  \"name\": \"test\",\n  \"version\": 2\n}"));
            QTextCursor c(win->m_editor->document());
            c.select(QTextCursor::Document);
            win->m_editor->setTextCursor(c);
            win->decorateSelectionAsMarkdownCode();
            const QString mdOut = win->m_editor->toPlainText();
            CHECK(mdOut.contains(QStringLiteral("```json")) && mdOut.contains(QStringLiteral("```")),
                  "一键 MD 修饰自动识别 JSON 并包裹围栏代码块");
            win->m_editor->undo();
            win->m_mdMode = false;
            win->m_editor->setHtml(QStringLiteral("<p>{\"a\": 1, \"b\": 2}</p>"));
            QTextCursor c2(win->m_editor->document());
            c2.select(QTextCursor::Document);
            win->m_editor->setTextCursor(c2);
            win->decorateSelectionAsMarkdownCode();
            CHECK(win->m_editor->toHtml().contains(QStringLiteral("<table"))
                  && win->m_editor->toHtml().contains(QStringLiteral("JSON")),
                  "富文本模式一键 MD 修饰生成带语言标签的代码块表格");
            win->m_editor->undo();
        }
    }

    // ---------- 新增：任意节点右键新建子层 / 导入自动建子层 / 右键导入导出
    {
        auto menuTexts = [](QMenu *m) {
            QStringList out;
            for (QAction *a : m->actions())
                if (!a->isSeparator() && !a->text().isEmpty())
                    out << a->text();
            return out;
        };
        auto findItem = [](QTreeWidget *tw, const QString &id) -> QTreeWidgetItem * {
            std::function<QTreeWidgetItem *(QTreeWidgetItem *)> walk = [&](QTreeWidgetItem *it) -> QTreeWidgetItem * {
                if (it->data(0, Qt::UserRole).toString() == id)
                    return it;
                for (int j = 0; j < it->childCount(); ++j)
                    if (auto *r = walk(it->child(j)))
                        return r;
                return nullptr;
            };
            for (int i = 0; i < tw->topLevelItemCount(); ++i)
                if (auto *r = walk(tw->topLevelItem(i)))
                    return r;
            return nullptr;
        };
        auto itemPos = [](QTreeWidget *tw, QTreeWidgetItem *it) {
            QRect r = tw->visualItemRect(it);
            return QPoint(r.left() + 26, r.top() + r.height() / 2);
        };

        // 日记节点右键：新建子层 + 导入到子层 + 导出
        win->goModule("diary");
        if (!dnodeId.isEmpty()) win->openNodeById(true, dnodeId);
        pump(80);
        if (QTreeWidgetItem *it = findItem(win->m_diaryTree, dnodeId)) {
            QMenu *m = win->buildTreeMenu(true, itemPos(win->m_diaryTree, it));
            QStringList t = menuTexts(m);
            CHECK(t.contains(QStringLiteral("新建子层（文件夹）")), "日记节点右键：新建子层");
            CHECK(t.contains(QStringLiteral("在此项下新建日记")), "日记节点右键：在此项下新建日记");
            CHECK(t.contains(QStringLiteral("导入文件到子层…")), "日记节点右键：导入文件到子层");
            CHECK(t.contains(QStringLiteral("导入文件夹到子层…")), "日记节点右键：导入文件夹到子层");
            CHECK(t.contains(QStringLiteral("导出…")), "日记节点右键：导出");
            delete m;
        } else {
            CHECK(false, "日记树找到目标日记项");
        }

        // 文档节点右键：新建子层 + 导入到子层 + 导出
        win->goModule("doc");
        win->openNodeById(false, richDocId);
        pump(80);
        if (QTreeWidgetItem *it = findItem(win->m_docTree, richDocId)) {
            QMenu *m = win->buildTreeMenu(false, itemPos(win->m_docTree, it));
            QStringList t = menuTexts(m);
            CHECK(t.contains(QStringLiteral("新建子层（文件夹）")), "文档节点右键：新建子层");
            CHECK(t.contains(QStringLiteral("导入文件到子层…")), "文档节点右键：导入文件到子层");
            CHECK(t.contains(QStringLiteral("导出…")), "文档节点右键：导出");
            delete m;
        } else {
            CHECK(false, "文档树找到目标文档项");
        }

        // 文件夹节点右键：新建子层 + 导入到此层 + 导出此层
        TreeNode *workFolder = nullptr;
        for (auto &n : win->m_doc->nodes)
            if (n.name == QStringLiteral("工作") && n.kind == QStringLiteral("folder"))
                workFolder = win->m_doc->get(n.id);
        if (workFolder) {
            win->rebuildTree(false);
            if (QTreeWidgetItem *it = findItem(win->m_docTree, workFolder->id)) {
                QMenu *m = win->buildTreeMenu(false, itemPos(win->m_docTree, it));
                QStringList t = menuTexts(m);
                CHECK(t.contains(QStringLiteral("新建子文件夹")), "文件夹右键：新建子文件夹");
                CHECK(t.contains(QStringLiteral("导入文件到此层…")), "文件夹右键：导入文件到此层");
                CHECK(t.contains(QStringLiteral("导出此层…")), "文件夹右键：导出此层");
                delete m;
            } else {
                CHECK(false, "文档树找到工作文件夹项");
            }
        }

        // 导入目标推导：选中日记/文档节点时标记为自动建子层
        bool isFile = false;
        QString pid = win->prepareImportTarget(true, dnodeId, &isFile);
        CHECK(isFile && pid == dnodeId, "选定日记节点导入时自动创建子层");
        isFile = false;
        pid = win->prepareImportTarget(false, richDocId, &isFile);
        CHECK(isFile && pid == richDocId, "选定文档节点导入时自动创建子层");
        if (workFolder) {
            isFile = true;
            pid = win->prepareImportTarget(false, workFolder->id, &isFile);
            CHECK(!isFile && pid == workFolder->id, "选定文件夹导入时直接导入到该层");
        }

        // 自动建子层：支持重名去重，且挂在任意日记/文档下
        const QString sub1 = win->ensureImportSubLayer(true, dnodeId, QStringLiteral("导入测试"));
        const QString sub2 = win->ensureImportSubLayer(true, dnodeId, QStringLiteral("导入测试"));
        CHECK(!sub1.isEmpty() && !sub2.isEmpty() && sub1 != sub2, "自动创建子层并去重");
        CHECK(win->m_diary->get(sub1) && win->m_diary->get(sub1)->parent == dnodeId,
              "子层挂在选定日记节点下");
        CHECK(win->m_diary->get(sub2) && win->m_diary->get(sub2)->name == QStringLiteral("导入测试 (2)"),
              "重名子层自动加序号");
        const QString docSub = win->ensureImportSubLayer(false, richDocId, QStringLiteral("附件"));
        CHECK(!docSub.isEmpty() && win->m_doc->get(docSub)->parent == richDocId,
              "子层挂在选定文档节点下");

        // 从日记/文件节点导出整个层：包含节点自身与子层内容
        QJsonObject subData;
        subData["title"] = QStringLiteral("子层日记");
        subData["content"] = QStringLiteral("子层内容");
        subData["content_html"] = QStringLiteral("<p>子层内容</p>");
        win->m_diary->add(QStringLiteral("子层日记"), QStringLiteral("diary"), sub1, subData);
        win->m_diary->save(true, true);
        win->rebuildTree(true);
        const QString outDir = base + "/export_sublayer";
        QDir(outDir).removeRecursively();
        QDir().mkpath(outDir);
        startAutoClose();
        win->exportFolderTree(true, dnodeId, outDir);
        pump(100);
        CHECK(!QDir(outDir + "/2025-12-22").entryList(QDir::Files).isEmpty(),
              "导出日记节点子树：包含该日记自身");
        CHECK(QFile::exists(outDir + "/2025-12-22/导入测试/子层日记.txt"),
              "导出日记节点子树：包含自动子层内内容");
        // 有子节点的日记右键菜单同时提供单文件与整层导出
        if (QTreeWidgetItem *it = findItem(win->m_diaryTree, dnodeId)) {
            QMenu *m = win->buildTreeMenu(true, itemPos(win->m_diaryTree, it));
            QStringList t = menuTexts(m);
            CHECK(t.contains(QStringLiteral("导出…")) && t.contains(QStringLiteral("导出此层及子层…")),
                  "带子层的日记右键：单文件导出与整层导出均可用");
            delete m;
        }
        stopAutoClose();
    }

    // ---------- 退出：加密写回仓库并清理明文
    win->shutdown();
    QFile fv(paths.vaultPath);
    CHECK(fv.exists(), "退出后生成加密仓库 .data");
    QJsonObject payload;
    QString err;
    bool loaded = Vault::load(paths.vaultPath, "test-pass-123", &payload, &err);
    CHECK(loaded, "退出后的仓库可用密码解锁");
    if (loaded) {
        QStringList names = payload.value("files").toObject().keys();
        fprintf(stderr, "vault files: %s\n", names.join(",").toUtf8().constData());
        CHECK(names.contains(QStringLiteral("日记目录.json")), "仓库包含 日记目录.json");
        CHECK(names.contains(QStringLiteral("文档目录.json")), "仓库包含 文档目录.json");
        QString acc = payload.value("files").toObject().value("account.json").toString();
        CHECK(!acc.isEmpty(), "仓库包含 account.json");
    }
    CHECK(!QFile::exists(workDir + "/日记目录.json"), "退出后明文 日记目录.json 已清理");
    CHECK(!QFile::exists(workDir + "/界面配置.json"), "退出后明文 界面配置.json 已清理");
    CHECK(QFile::exists(workDir + "/account.json"), "account.json 按原逻辑保留");

    delete win;
    fprintf(stderr, failures == 0 ? "=== UI SMOKE ALL PASSED ===\n" : "=== UI SMOKE FAILURES: %d ===\n", failures);
    return failures == 0 ? 0 : 1;
}
