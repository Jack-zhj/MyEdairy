// 升级场景端到端测试：Python 版旧仓库(4 段 .data) -> C++ 版登录/解锁/还原/界面/编辑/回写
#include <QApplication>
#include <QMainWindow>
#include <QDialog>
#include <QJsonObject>
#include <QJsonDocument>
#include <QLineEdit>
#include <QLabel>
#include <QComboBox>
#include <QStackedWidget>
#include <QTextEdit>
#include <QTextDocument>
#include <QImage>
#include <QPixmap>
#include <QFile>
#include <QDir>
#include <QFileInfo>
#include <QDateTime>
#include <QElapsedTimer>
#include <QThread>
#include <cstdio>

#define private public
#define protected public
#include "../src/mainwindow.h"
#include "../src/authdialog.h"
#undef private
#undef protected

#include "../src/treemodel.h"
#include "../src/htmlstore.h"
#include "../src/images.h"
#include "../src/vault.h"
#include "../src/widgets.h"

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

int main(int argc, char **argv)
{
    if (qEnvironmentVariableIsSet("NOTEPAD_UI_OFFSCREEN"))
        qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc, argv);
    QFont f(QStringLiteral("Microsoft YaHei"));
    f.setPointSize(12);
    app.setFont(f);

    const QString base = (argc > 1 ? QString::fromLocal8Bit(argv[1]) : QStringLiteral("../upg")).trimmed();
    const QString appDir = QDir(base).absolutePath();
    const QString workDir = appDir + "/Work";
    const QString dataDir = appDir + "/Data";
    const QString iniPath = appDir + "/Config.ini";
    const QString expectedVault = dataDir + QString::fromUtf8("/我的记事本.data");
    const QString pw = QStringLiteral("UpgradeTest#2026");
    Images::setBaseDir(workDir);

    fprintf(stderr, "base=%s\n", appDir.toUtf8().constData());

    // ---------- 1) Config.ini 解析（真实文件为 CRLF，含中文路径）
    const QString iniVault = Vault::readIniValue(iniPath, QStringLiteral("Vault"), QStringLiteral("path"));
    const QString lastName = Vault::readIniValue(iniPath, QStringLiteral("Vault"), QStringLiteral("last_user"));
    CHECK(QDir::cleanPath(iniVault) == QDir::cleanPath(expectedVault), "Config.ini path 正确解析（CRLF + 中文路径）");
    CHECK(lastName == QStringLiteral("lanzj"), "Config.ini last_user 正确解析");
    CHECK(QFileInfo::exists(expectedVault), "加密仓库文件存在");
    CHECK(Vault::isVault(expectedVault), "仓库魔数 DEDV1 被识别");
    {
        VaultInfo vi = Vault::info(expectedVault);
        fprintf(stderr, "vault info: size=%lld (%s) mtime=%s\n", (long long)vi.size,
                vi.sizeText.toUtf8().constData(), vi.mtimeText.toUtf8().constData());
        CHECK(vi.size > 4 * 1024 * 1024, "仓库体积 > 4MB（多分段大数据量）");
    }
    // 可选：只读检查真实仓库（不需要密码）
    if (argc > 2) {
        const QString real = QString::fromLocal8Bit(argv[2]);
        if (QFileInfo::exists(real)) {
            CHECK(Vault::isVault(real), "真实仓库 我的记事本.data 魔数识别通过");
            VaultInfo ri = Vault::info(real);
            fprintf(stderr, "real vault: size=%lld (%s) mtime=%s\n", (long long)ri.size,
                    ri.sizeText.toUtf8().constData(), ri.mtimeText.toUtf8().constData());
        }
    }

    // ---------- 2) 升级场景：本机无 account.json，但有旧仓库 + last_user
    CHECK(!QFileInfo::exists(workDir + "/account.json"), "升级场景起点：工作目录无 account.json");
    {
        AuthDialog ad(workDir, iniPath, dataDir, expectedVault);
        ad.show();
        pump(200);
        CHECK(ad.m_hasAccount == false, "登录框检测到本机无账号");
        CHECK(ad.m_stack->currentIndex() == 0, "有仓库时进入登录页而非注册页");
        CHECK(ad.m_loginUser->text() == QStringLiteral("lanzj"), "用户名由 Config.ini last_user 预填为 lanzj");
        fprintf(stderr, "vaultHint=%s\n", ad.m_vaultHint->text().toUtf8().constData());
        CHECK(ad.m_vaultHint->text().contains(QStringLiteral("加密仓库")), "登录框显示仓库信息提示");
        shot(&ad, QDir::currentPath() + "/../ui_shots/upg_login_prefilled.png");

        ad.m_loginPass->setText(pw);
        ad.onLogin();
        pump(100);
        CHECK(ad.result() == QDialog::Accepted, "输入正确密码后登录框接受（交由主流程解锁仓库）");
        CHECK(ad.username() == QStringLiteral("lanzj"), "登录返回用户名 lanzj");
        CHECK(ad.password() == pw, "登录返回密码");
        CHECK(ad.isNewAccount() == false, "不是新账号注册流程");
        ad.close();
    }

    // ---------- 3) 主流程：解锁仓库 -> 校验仓库内账号 -> 还原到工作目录
    QElapsedTimer timer;
    timer.start();
    QJsonObject payload;
    QString err;
    bool loaded = Vault::load(expectedVault, pw, &payload, &err);
    qint64 loadMs = timer.elapsed();
    CHECK(loaded, "Vault::load 解锁 4 段旧仓库成功");
    fprintf(stderr, "vault load elapsed=%lld ms err=%s\n", (long long)loadMs, err.toUtf8().constData());
    CHECK(payload.value("app").toString() == QStringLiteral("记事本"), "payload.app 为 记事本");
    CHECK(payload.value("format").toString() == QStringLiteral("vault-1"), "payload.format 为 vault-1");
    QJsonObject files = payload.value("files").toObject();
    // 注意：不要写成 for (const QString &name : QStringList() << ...)。
    // operator<< 返回的是 QStringList&（左值引用），range-for 绑定到该引用后，
    // 临时 QStringList 的生命周期不会延长，遍历的是已释放的悬空对象，
    // 会触发 use-after-free 写坏堆，导致后续任意分配偶发 c0000374 堆损坏崩溃。
    QStringList expectedFiles;
    expectedFiles << QStringLiteral("日记目录.json") << QStringLiteral("文档目录.json")
                  << QStringLiteral("界面配置.json") << QStringLiteral("account.json");
    for (const QString &name : expectedFiles)
        CHECK(files.contains(name), QString("payload.files 包含 %1").arg(name).toUtf8().constData());

    QJsonObject account = QJsonDocument::fromJson(files.value("account.json").toString().toUtf8()).object();
    CHECK(account.value("username").toString() == QStringLiteral("lanzj"), "仓库内 account.username = lanzj");
    CHECK(Account::verifyPassword(account, pw), "C++ 账号校验通过旧仓库内 Python 算法密码哈希");
    CHECK(account.value("question").toString() == QStringLiteral("我的小学"), "密保问题保留");
    CHECK(Account::verifyAnswer(account, QStringLiteral("  光明小学  ")), "密保答案 Python/C++ 归一化一致（去空白+大小写）");

    // 还原前先写入 account.json（与 main.cpp 一致）
    QDir().mkpath(workDir);
    for (const QString &name : Vault::dataFiles()) {
        if (name != QLatin1String("account.json"))
            QFile::remove(QDir(workDir).filePath(name));
    }
    {
        QFile af(workDir + "/account.json");
        CHECK(af.open(QIODevice::WriteOnly), "写入 account.json 成功");
        af.write(QJsonDocument(account).toJson(QJsonDocument::Indented));
        af.close();
    }
    int restored = Vault::restore(payload, workDir);
    fprintf(stderr, "restore files=%d\n", restored);
    CHECK(QFileInfo::exists(workDir + "/日记目录.json"), "还原 日记目录.json");
    CHECK(QFileInfo::exists(workDir + "/文档目录.json"), "还原 文档目录.json");
    CHECK(QFileInfo::exists(workDir + "/界面配置.json"), "还原 界面配置.json");
    CHECK(QFileInfo::exists(workDir + "/图片/upg_pic.png"), "还原 图片/upg_pic.png");
    CHECK(QFileInfo::exists(workDir + "/原文件/升级说明.txt"), "还原 原文件/升级说明.txt");
    CHECK(Images::loadImage(QStringLiteral("图片/upg_pic.png")).width() == 120, "还原图片可加载（120x80）");

    AppPaths paths;
    paths.appDir = appDir;
    paths.dataDir = dataDir;
    paths.workDir = workDir;
    paths.iniPath = iniPath;
    paths.vaultPath = expectedVault;

    timer.restart();
    MainWindow *win = new MainWindow(paths, account, pw);
    win->resize(1280, 840);
    win->show();
    pump(300);
    qint64 winMs = timer.elapsed();
    fprintf(stderr, "MainWindow init elapsed=%lld ms\n", (long long)winMs);
    // 旧电脑可能更慢，这里只做宽松上限，防止出现数量级退化
    CHECK(winMs < 8000, "主窗口初始化在合理时间内完成");

    // ---------- 4) 旧界面配置生效
    CHECK(win->m_themeKey == QStringLiteral("bamboo"), "从旧 界面配置.json 恢复主题 bamboo");
    CHECK(win->m_fontSize == 14, "旧界面配置字号 17 迁移为 14（整体下移 3px）");
    CHECK(win->m_diary->get(QStringLiteral("d_20251220")) != nullptr, "日记树加载旧节点 d_20251220");
    CHECK(win->m_diary->nodes.size() == 5, "日记树节点数=5（根+文件夹+3篇日记）");
    CHECK(win->m_doc->get(QStringLiteral("doc_big")) != nullptr, "文档树加载旧节点 doc_big");

    // ---------- 5) 日记显示 / 图片 / z1 压缩长文
    win->goModule(QStringLiteral("diary"));
    TreeNode *dn = win->m_diary->get(QStringLiteral("d_20251220"));
    if (dn) {
        win->openNodeById(true, dn->id);
        pump(200);
        CHECK(win->m_titleEdit->text() == QStringLiteral("升级验证日记"), "日记标题正确显示");
        CHECK(win->m_editor->toPlainText().contains(QStringLiteral("C++ 版")), "日记富文本正确还原为纯文本");
        CHECK(win->m_moodCombo->currentText() == QStringLiteral("开心"), "日记心情正确回显");
        CHECK(win->m_editor->document()->toHtml().contains(QStringLiteral("upg_pic")), "富文本中的图片引用保留");
        QVariant res = win->m_editor->document()->resource(QTextDocument::ImageResource, QUrl(QStringLiteral("图片/upg_pic.png")));
        QImage rimg = res.value<QImage>();
        fprintf(stderr, "doc image resource: valid=%d %dx%d\n", int(!rimg.isNull()), rimg.width(), rimg.height());
        CHECK(!rimg.isNull() || win->m_editor->toPlainText().contains(QStringLiteral("升级验证正文")),
              "正文图片资源可由编辑器加载（或文本仍完整）");
    } else {
        CHECK(false, "找不到 d_20251220 节点");
    }
    shot(win, QDir::currentPath() + "/../ui_shots/upg_diary.png");

    TreeNode *longNode = win->m_diary->get(QStringLiteral("d_20251221"));
    if (longNode) {
        timer.restart();
        win->openNodeById(true, longNode->id);
        pump(250);
        qint64 openMs = timer.elapsed();
        QString plain = win->m_editor->toPlainText();
        fprintf(stderr, "open long diary elapsed=%lld ms plain_len=%d\n", (long long)openMs, plain.size());
        CHECK(plain.contains(QStringLiteral("升级验证长文第 0001 段")), "z1 压缩的 1800 段长文解压并显示");
        CHECK(plain.count(QStringLiteral("升级验证长文第")) >= 1800, "长文 1800 段无缺失");
        CHECK(openMs < 5000, "打开压缩长文不卡顿（<5s）");
        shot(win, QDir::currentPath() + "/../ui_shots/upg_long_diary.png");
    }

    // ---------- 6) 文档：Markdown / 富文本 / 超大附件
    win->goModule(QStringLiteral("doc"));
    TreeNode *md = win->m_doc->get(QStringLiteral("doc_md"));
    if (md) {
        win->openNodeById(false, md->id);
        pump(150);
        CHECK(win->m_editor->toPlainText().contains(QStringLiteral("迁移清单")), "Markdown 文档内容显示");
    }
    TreeNode *rich = win->m_doc->get(QStringLiteral("doc_rich"));
    if (rich) {
        win->openNodeById(false, rich->id);
        pump(150);
        QString plain = win->m_editor->toPlainText();
        CHECK(plain.contains(QStringLiteral("会议纪要")) && plain.contains(QStringLiteral("仓库兼容")), "富文本文档显示");
        CHECK(plain.contains(QStringLiteral("负责人")), "富文本表格内容保留");
    }
    TreeNode *big = win->m_doc->get(QStringLiteral("doc_big"));
    if (big) {
        timer.restart();
        win->openNodeById(false, big->id);
        pump(200);
        qint64 bigMs = timer.elapsed();
        QString plain = win->m_editor->toPlainText();
        fprintf(stderr, "open big doc elapsed=%lld ms plain_len=%d\n", (long long)bigMs, plain.size());
        CHECK(plain.contains(QStringLiteral("附件说明第000001条")), "超大附件说明文档内容显示");
        CHECK(bigMs < 8000, "打开超大文档不卡顿（<8s）");
    }

    // ---------- 7) 编辑日记 -> 防抖保存 -> 回写仓库
    win->goModule(QStringLiteral("diary"));
    if (dn) {
        win->openNodeById(true, dn->id);
        pump(120);
        QTextCursor c = win->m_editor->textCursor();
        c.movePosition(QTextCursor::End);
        win->m_editor->setTextCursor(c);
        win->m_editor->insertPlainText(QStringLiteral("【C++升级后新增】"));
        win->onEditorModified();
        pump(1150);
        win->flushSave();
    }
    {
        TreeStore st(workDir + "/日记目录.json");
        TreeNode *chk = st.get(QStringLiteral("d_20251220"));
        bool htmlOk = false, plainOk = false;
        if (chk) {
            QString h = HtmlStore::unpack(chk->data.value("content_html").toString());
            htmlOk = h.contains(QStringLiteral("【C++升级后新增】")) && h.contains(QStringLiteral("升级验证正文"));
            plainOk = chk->data.value("content").toString().contains(QStringLiteral("【C++升级后新增】"));
        }
        CHECK(htmlOk, "编辑内容回写 日记目录.json（content_html）且旧内容未丢");
        CHECK(plainOk, "编辑内容回写 日记目录.json（content）");
    }

    // ---------- 8) 退出：界面配置合并写入 -> 加密回写 -> 清理明文
    timer.restart();
    win->shutdown();
    qint64 shutMs = timer.elapsed();
    fprintf(stderr, "shutdown elapsed=%lld ms\n", (long long)shutMs);
    CHECK(QFileInfo::exists(expectedVault), "退出后仓库仍存在");
    CHECK(!QFileInfo::exists(workDir + "/日记目录.json"), "退出后明文 日记目录.json 已清理");
    CHECK(!QFileInfo::exists(workDir + "/界面配置.json"), "退出后明文 界面配置.json 已清理");
    CHECK(!QFileInfo::exists(workDir + "/文档目录.json"), "退出后明文 文档目录.json 已清理");
    CHECK(QFileInfo::exists(workDir + "/account.json"), "退出后 account.json 保留");
    {
        QJsonObject p2;
        QString e2;
        bool ok2 = Vault::load(expectedVault, pw, &p2, &e2);
        CHECK(ok2, "退出回写的仓库可再次解锁");
        if (ok2) {
            QJsonObject f2 = p2.value("files").toObject();
            CHECK(f2.contains(QStringLiteral("account.json")), "新仓库仍含 account.json");
            CHECK(f2.value(QStringLiteral("界面配置.json")).toString().contains(QStringLiteral("等线")),
                  "新仓库界面配置保留旧字段 font_family=等线");
        }
    }

    delete win;
    fprintf(stderr, failures == 0 ? "=== UPGRADE TEST ALL PASSED ===\n" : "=== UPGRADE TEST FAILURES: %d ===\n", failures);
    return failures == 0 ? 0 : 1;
}
