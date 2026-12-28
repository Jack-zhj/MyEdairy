#include "mainwindow.h"
#include "authdialog.h"
#include "images.h"
#include "htmlstore.h"
#include "theme.h"
#include "treemodel.h"
#include "vault.h"
#include "version.h"
#include "widgets.h"

#include <QAction>
#include <QActionGroup>
#include <QApplication>
#include <QCloseEvent>
#include <QColor>
#include <QComboBox>
#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFrame>
#include <QGraphicsDropShadowEffect>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QMetaObject>
#include <QThread>
#include <functional>
#include <QPushButton>
#include <QResizeEvent>
#include <QScrollArea>
#include <QSaveFile>
#include <QScreen>
#include <QShortcut>
#include <QSizeGrip>
#include <QSplitter>
#include <QStackedWidget>
#include <QSystemTrayIcon>
#include <QTimer>
#include <QTreeWidget>
#include <QUrl>
#include <QVBoxLayout>

namespace {

// 注意：Qt 5.15 在高 DPI 下对带 QGraphicsEffect 的容器及其子控件存在鼠标坐标偏移/丢点击问题，
// 卡片统一改用 QSS 边框与层次底色，不再挂 QGraphicsDropShadowEffect。

// 后台线程执行 PBKDF2 + AES 加密写盘，避免自动保存时阻塞 UI 线程
class VaultWriterThread : public QThread {
public:
    explicit VaultWriterThread(std::function<void()> fn, QObject *parent = nullptr)
        : QThread(parent), m_fn(std::move(fn)) {}
protected:
    void run() override { m_fn(); }
private:
    std::function<void()> m_fn;
};

} // namespace

// ============================================================ 构造 / 析构

MainWindow::MainWindow(const AppPaths &paths, const QJsonObject &account,
                       const QString &password, QWidget *parent)
    : QMainWindow(parent), m_paths(paths), m_account(account), m_password(password)
{
    m_life = QSharedPointer<MainWindowLife>(new MainWindowLife);
    m_life->win = this;
    setWindowFlags(Qt::Window | Qt::FramelessWindowHint);
    setWindowTitle(AppVersion::title());
    setWindowIcon(QIcon(QDir(m_paths.appDir).filePath("app.ico")));

    // 初始窗口：随屏幕可用区域自适应（小屏占 88%，大屏封顶 1560x960，避免 4K 下过于空旷）
    QRect avail(0, 0, 1280, 800);
    if (QScreen *scr = QApplication::primaryScreen())
        avail = scr->availableGeometry();
    const int maxW = qMin(1560, avail.width());
    const int maxH = qMin(960, avail.height());
    int w = qBound(qMin(960, avail.width()), int(avail.width() * 0.86), maxW);
    int h = qBound(qMin(640, avail.height()), int(avail.height() * 0.88), maxH);
    setMinimumSize(qMin(920, avail.width()), qMin(600, avail.height()));
    resize(w, h);
    move(avail.x() + (avail.width() - w) / 2, avail.y() + (avail.height() - h) / 2);

    m_saveTimer = new QTimer(this);
    m_saveTimer->setSingleShot(true);
    // 保存需序列化整库 JSON 与正文 HTML，间隔过短会让输入/点击频繁卡顿
    m_saveTimer->setInterval(1200);
    connect(m_saveTimer, &QTimer::timeout, this, &MainWindow::saveCurrentNode);

    m_fmtTimer = new QTimer(this);
    m_fmtTimer->setSingleShot(true);
    m_fmtTimer->setInterval(45);
    connect(m_fmtTimer, &QTimer::timeout, this, &MainWindow::updateFormatButtons);

    // 字数与状态栏刷新节流：大文档下每次按键都 setText 会造成多余的重排/重绘
    m_wordTimer = new QTimer(this);
    m_wordTimer->setSingleShot(true);
    m_wordTimer->setInterval(140);
    connect(m_wordTimer, &QTimer::timeout, this, &MainWindow::updateWordCount);

    // 侧栏筛选防抖：连续输入时不重复重建整棵树与全文扫描
    m_filterTimer = new QTimer(this);
    m_filterTimer->setSingleShot(true);
    m_filterTimer->setInterval(45);
    connect(m_filterTimer, &QTimer::timeout, this, [this]() {
        if (m_filterTimerDiary) {
            rebuildTree(true);
            highlightEditorKeyword(m_diaryFilter ? m_diaryFilter->text().trimmed() : QString());
        } else {
            rebuildTree(false);
            highlightEditorKeyword(m_docFilter ? m_docFilter->text().trimmed() : QString());
        }
    });

    m_hintTimer = new QTimer(this);
    m_hintTimer->setSingleShot(true);
    m_hintTimer->setInterval(2200);
    connect(m_hintTimer, &QTimer::timeout, this, [this]() {
        if (m_saveState && !m_dirty)
            m_saveState->clear();
    });

    m_searchTimer = new QTimer(this);
    m_searchTimer->setSingleShot(true);
    m_searchTimer->setInterval(0);
    connect(m_searchTimer, &QTimer::timeout, this, &MainWindow::onSearchChunk);

    m_vaultTimer = new QTimer(this);
    m_vaultTimer->setSingleShot(true);
    // 空闲 6 秒后再后台加密写回，避免连续编辑时反复做 PBKDF2 + 全量打包
    m_vaultTimer->setInterval(6000);
    connect(m_vaultTimer, &QTimer::timeout, this, [this]() { commitVault(); });

    loadStores();
    optimizeStoredData();
    loadUiConfig();
    buildUi();
    if (m_uiConfigDirty)
        saveUiConfig();
    applyTheme(m_themeKey, false);
    applyFontSize(m_fontSize, false);
    refreshAllViews();
    goModule(QStringLiteral("home"));

    // 托盘
    if (QSystemTrayIcon::isSystemTrayAvailable()) {
        m_tray = new QSystemTrayIcon(windowIcon(), this);
        m_tray->setToolTip(QStringLiteral("记事本"));
        auto *tm = new QMenu(this);
        auto *showAct = tm->addAction(QStringLiteral("显示主窗口"));
        auto *quitAct = tm->addAction(QStringLiteral("退出记事本"));
        connect(showAct, &QAction::triggered, this, [this]() {
            showNormal();
            raise();
            activateWindow();
        });
        connect(quitAct, &QAction::triggered, this, &MainWindow::quitApp);
        connect(m_tray, &QSystemTrayIcon::activated, this, [this](QSystemTrayIcon::ActivationReason reason) {
            if (reason != QSystemTrayIcon::Trigger && reason != QSystemTrayIcon::DoubleClick)
                return;
            if (isVisible() && !isMinimized())
                lockToTray();
            else {
                showNormal();
                raise();
                activateWindow();
            }
        });
        m_tray->setContextMenu(tm);
        m_tray->show();
    }

    // 全局快捷键
    auto addSc = [this](const QKeySequence &seq, std::function<void()> fn) {
        auto *sc = new QShortcut(seq, this);
        sc->setContext(Qt::WindowShortcut);
        connect(sc, &QShortcut::activated, this, [fn]() { fn(); });
    };
    addSc(QKeySequence("Ctrl+N"), [this]() { newDiaryForDate(QDate::currentDate(), true); });
    addSc(QKeySequence("Ctrl+Shift+N"), [this]() {
        goModule(QStringLiteral("doc"));
        newDocAction(false);
    });
    addSc(QKeySequence("Ctrl+S"), [this]() {
        flushSave();
        QString msg;
        // 后台线程加密写回，避免大仓库 PBKDF2 / 打包时界面卡死
        if (commitVault(&msg))
            showTransientHint(QStringLiteral("正在后台加密保存…"));
        else if (!msg.isEmpty())
            message(QStringLiteral("保存失败"), msg);
    });
    addSc(QKeySequence("Ctrl+F"), [this]() { goModule(QStringLiteral("search")); });
    addSc(QKeySequence("Ctrl+I"), [this]() { importFilesDialog(); });
    addSc(QKeySequence("Ctrl+P"), [this]() { printCurrentDocument(); });
    addSc(QKeySequence("Ctrl+Shift+P"), [this]() { togglePreview(); });
    addSc(QKeySequence("Ctrl+Shift+G"), [this]() { insertImageDialog(); });
    addSc(QKeySequence("Ctrl+Shift+T"), [this]() { insertTableDialog(); });
    addSc(QKeySequence("Ctrl+Shift+R"), [this]() { tablePropertiesDialog(); });
    addSc(QKeySequence("Ctrl+Shift+M"), [this]() { decorateSelectionAsMarkdownCode(); });
    addSc(QKeySequence("Ctrl+Shift+E"), [this]() { exportEncryptedDialog(); });
    addSc(QKeySequence("Ctrl+Shift+I"), [this]() { importEncryptedDialog(); });
    addSc(QKeySequence("F11"), [this]() { toggleFocusFullscreen(); });
    addSc(QKeySequence(Qt::Key_Escape), [this]() {
        if (m_focusFs || isFullScreen())
            toggleFocusFullscreen();
    });
    addSc(QKeySequence("Ctrl+B"), [this]() { formatBold(); });
    addSc(QKeySequence("Ctrl+U"), [this]() { formatUnderline(); });
    addSc(QKeySequence("Ctrl+Shift+C"), [this]() { toggleFormatBrush(false); });
}

MainWindow::~MainWindow()
{
    if (m_life) {
        m_life->alive = false;
        m_life->win = nullptr;
    }
    // 退出时若后台加密写回线程仍在运行，等待其结束，避免与同步提交并发写同一仓库或
    // 进程销毁 QThread 对象时线程仍在使用已释放资源
    if (m_vaultThread && m_vaultThread->isRunning())
        m_vaultThread->wait();
    delete m_diary;
    delete m_doc;
}

void MainWindow::message(const QString &title, const QString &text)
{
    QMessageBox box(QMessageBox::Information, title, text, QMessageBox::Ok, this);
    box.button(QMessageBox::Ok)->setText(QStringLiteral("确定"));
    box.exec();
}

bool MainWindow::confirm(const QString &title, const QString &text)
{
    QMessageBox box(QMessageBox::Question, title, text, QMessageBox::Yes | QMessageBox::No, this);
    box.button(QMessageBox::Yes)->setText(QStringLiteral("确定"));
    box.button(QMessageBox::No)->setText(QStringLiteral("取消"));
    return box.exec() == QMessageBox::Yes;
}

// ============================================================ 数据加载 / 保存

// 旧版扁平数据（日记数据.json / 文档数据.json）→ 树节点。
// 只在对应树为空时迁移，避免用户在 C++ 版删除条目后又被旧文件“复活”。
static void migrateLegacyFlat(TreeStore *store, const QString &flatPath, bool diary, const QString &workDir)
{
    if (!store)
        return;
    for (const TreeNode &n : store->nodes) {
        if (n.id != store->root)
            return;   // 树里已有内容，说明已迁移过
    }
    QFile f(QDir(workDir).filePath(flatPath));
    if (!f.open(QIODevice::ReadOnly))
        return;
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll());
    if (!doc.isObject())
        return;
    const QJsonObject old = doc.object();
    int added = 0;
    for (auto it = old.constBegin(); it != old.constEnd(); ++it) {
        if (!it.value().isObject())
            continue;
        QJsonObject data = it.value().toObject();
        if (diary) {
            const QString key = it.key();
            if (store->findByParentName(key, QStringLiteral("diary"), store->root))
                continue;
            store->add(key, QStringLiteral("diary"), store->root, data);
        } else {
            QString name = data.value("title").toString();
            if (name.isEmpty())
                name = data.value("name").toString();
            if (name.isEmpty())
                name = it.key();
            if (store->findByParentName(name, QStringLiteral("doc"), store->root))
                continue;
            store->add(name, QStringLiteral("doc"), store->root, data, it.key());
        }
        ++added;
    }
    if (added > 0)
        store->save(true, true);
}

void MainWindow::loadStores()
{
    m_diary = new TreeStore(QDir(m_paths.workDir).filePath(QStringLiteral("日记目录.json")));
    m_doc = new TreeStore(QDir(m_paths.workDir).filePath(QStringLiteral("文档目录.json")));
    migrateLegacyFlat(m_diary, QStringLiteral("日记数据.json"), true, m_paths.workDir);
    migrateLegacyFlat(m_doc, QStringLiteral("文档数据.json"), false, m_paths.workDir);
}

void MainWindow::scheduleSave()
{
    if (!m_saveTimer)
        return;
    // 文档越大，整页 toHtml + 压缩越慢：按规模自适应防抖，降低保存次数；
    // 切换节点、最小化到托盘、退出、Ctrl+S 时仍会立即强制保存，不丢内容。
    int interval = 1200;
    if (m_editor && m_editor->document()) {
        const int chars = m_editor->document()->characterCount();
        if (chars > 1500000) interval = 3800;
        else if (chars > 350000) interval = 2600;
        else if (chars > 80000) interval = 1700;
    }
    m_saveTimer->start(interval);
}

void MainWindow::onEditorModified()
{
    if (m_loading || m_previewing)
        return;
    m_dirty = true;
    m_contentDirty = true;
    const QString typing = QStringLiteral("正在输入…");
    if (m_saveState && m_saveState->text() != typing)
        m_saveState->setText(typing);
    // 中文输入法组合期间延后保存，避免打断拼音输入
    if (m_editor && m_editor->isComposing()) {
        m_saveTimer->start(1000);
        return;
    }
    scheduleSave();
}

void MainWindow::onMetaModified()
{
    if (m_loading || m_previewing || !m_editingNode)
        return;
    m_dirty = true;   // 不置 m_contentDirty：仅标题/标签/心情变化时无需重建整篇 HTML
    const QString typing = QStringLiteral("正在输入…");
    if (m_saveState && m_saveState->text() != typing)
        m_saveState->setText(typing);
    if (m_editor && m_editor->isComposing()) {
        m_saveTimer->start(1000);
        return;
    }
    scheduleSave();
}

void MainWindow::showLoadMask(const QString &text)
{
    if (!m_loadMask || !m_editor)
        return;
    const QHash<QString, QString> pal = Theme::palette(m_themeKey);
    m_loadMask->setStyleSheet(QStringLiteral("QLabel#loadMask{background:%1;color:%2;font-size:15px;border:1px solid %3;}")
                                  .arg(pal.value(QStringLiteral("panel"), QStringLiteral("#fffdf8")),
                                       pal.value(QStringLiteral("sub"), QStringLiteral("#7a6a55")),
                                       pal.value(QStringLiteral("line"), QStringLiteral("#e5ddcf"))));
    m_loadMask->setText(text);
    m_loadMask->setGeometry(m_editor->rect());
    m_loadMask->show();
    m_loadMask->raise();
    // 先把遮罩/状态提示绘制出来，再进入耗时的 setHtml 解析，用户能立刻看到反馈
    QCoreApplication::processEvents(QEventLoop::ExcludeUserInputEvents);
}

void MainWindow::hideLoadMask()
{
    if (m_loadMask && m_loadMask->isVisible())
        m_loadMask->hide();
}

void MainWindow::saveCurrentNode()
{
    if (m_loading || m_previewing || !m_editingNode)
        return;
    TreeNode *node = currentNode();
    if (!node)
        return;
    TreeStore *store = activeStore() ? const_cast<TreeStore *>(activeStore()) : nullptr;
    if (!store)
        return;

    QJsonObject data = node->data;
    QString title = m_titleEdit ? m_titleEdit->text().trimmed() : QString();
    data.insert("title", title);
    // 正文未改动（只改了标题/标签/心情）时沿用原有 content / content_html：
    // 大文档无需重复 toPlainText + toHtml + 压缩，保存耗时从数百毫秒降到毫秒级
    if (m_contentDirty) {
        if (m_mdMode) {
            data.insert("md", true);
            data.insert("content", m_editor->toPlainText());
            data.insert("content_html", QString());
        } else {
            data.insert("md", false);
            data.insert("content", m_editor->toPlainText());
            data.insert("content_html", m_editor->toHtml());
        }
    }
    if (activeIsDiary()) {
        data.insert("mood", m_moodCombo ? m_moodCombo->currentText() : QString());
        data.insert("tags", m_tagsEdit ? m_tagsEdit->text() : QString());
        data.insert("date", node->name);
    }
    data.insert("updatedAt", (double)QDateTime::currentMSecsSinceEpoch());

    store->setData(node->id, data);
    // 自动保存走异步落盘：组装 JSON 仍在 UI 线程（增量缓存都在这里），9MB 级写文件+原子改名
    // 交给后台线程，避免每次输入停止后的自动保存让界面顿一下。切节点/切模块/退出等
    // 需要立刻落盘的时机由 flushSave() 调 finishAsyncSave() 等待收尾。
    bool ok = store->saveAsync();
    m_dirty = false;
    m_contentDirty = false;
    if (m_saveState)
        m_saveState->setText(QStringLiteral("已保存 %1").arg(QTime::currentTime().toString("HH:mm:ss")));
    if (!ok && m_saveState)
        m_saveState->setText(QStringLiteral("保存失败（磁盘不可写）"));
    if (m_wordTimer)
        m_wordTimer->start();
    else
        updateWordCount();
    if (m_module == QLatin1String("home"))
        refreshStats();
    // 防抖后加密写回仓库：每次保存都重新计时，只在停止编辑后触发
    if (m_vaultTimer)
        m_vaultTimer->start();
}

bool MainWindow::flushSave()
{
    if (m_saveTimer && m_saveTimer->isActive())
        m_saveTimer->stop();
    // 无实质修改时不重复序列化 HTML + 写盘，保证各类点击/菜单操作即时响应
    if (m_dirty && m_editingNode && !m_previewing)
        saveCurrentNode();
    // 切节点 / 切模块 / 导出 / 退出等时机要求目录 JSON 确实落盘，等异步写盘收尾
    if (m_diary) m_diary->finishAsyncSave();
    if (m_doc) m_doc->finishAsyncSave();
    return true;
}

void MainWindow::showTransientHint(const QString &text)
{
    if (!m_saveState)
        return;
    m_saveState->setText(text);
    if (m_hintTimer)
        m_hintTimer->start();
}

bool MainWindow::commitVaultSync(QString *msg, bool clearPlain)
{
    // 必须确保目录 JSON 已写到 workDir，否则加密仓库会收进旧内容
    if (m_diary) m_diary->finishAsyncSave();
    if (m_doc) m_doc->finishAsyncSave();
    QJsonObject payload = Vault::collect(m_paths.workDir);
    QString err;
    bool ok = Vault::save(payload, m_password, m_paths.vaultPath, &err);
    if (!ok) {
        if (msg) *msg = err;
        return false;
    }
    if (clearPlain)
        Vault::purgePlaintext(m_paths.workDir);
    if (m_statVault)
        m_statVault->setText(Vault::info(m_paths.vaultPath).sizeText);
    return true;
}

bool MainWindow::commitVault(QString *msg, bool clearPlain)
{
    Q_UNUSED(msg);
    // 后台线程要从 workDir 收集文件，先确保目录 JSON 的异步写盘已落到 workDir，
    // 否则会把旧内容收进加密仓库
    if (m_diary) m_diary->finishAsyncSave();
    if (m_doc) m_doc->finishAsyncSave();
    // 始终在后台线程完成「收集 + PBKDF2 + AES 写回」，
    // 避免 20 万次 PBKDF2 及全量文件读取阻塞 UI 造成鼠标点击迟钝
    if (m_vaultBusy) {
        m_vaultPending = true;
        if (clearPlain)
            m_vaultClearPending = true;
        return true;
    }
    const QString password = m_password;
    const QString vaultPath = m_paths.vaultPath;
    const QString workDir = m_paths.workDir;
    const bool backupAfter = m_backupAfterVault;
    m_backupAfterVault = false;
    m_vaultBusy = true;
    const QSharedPointer<MainWindowLife> life = m_life;
    auto *thread = new VaultWriterThread([life, password, vaultPath, workDir, clearPlain, backupAfter]() {
        QString err;
        const QJsonObject payload = Vault::collect(workDir);
        const bool ok = Vault::save(payload, password, vaultPath, &err);
        if (ok && clearPlain)
            Vault::purgePlaintext(workDir);
        // 关闭窗口时的备份放在后台线程完成，避免在主线程做大文件硬链接/复制/目录清理
        if (ok && backupAfter)
            Vault::backupIfChanged(vaultPath);
        QMetaObject::invokeMethod(qApp, [life, ok, err, clearPlain, backupAfter]() {
            if (!life || !life->alive || !life->win)
                return;
            life->win->onVaultWritten(ok, err, clearPlain, backupAfter);
        }, Qt::QueuedConnection);
    });
    // 线程对象不挂到 this 下：否则窗口析构时会连带 delete 仍在运行的 QThread 导致进程 abort
    m_vaultThread = thread;
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start(QThread::LowPriority);
    return true;
}

void MainWindow::onVaultWritten(bool ok, const QString &err, bool clearPlain, bool backupAfter)
{
    m_vaultBusy = false;
    m_vaultLastOk = ok;
    m_vaultLastError = err;
    if (m_shutdownDone)
        return;
    if (ok) {
        if (m_statVault)
            m_statVault->setText(Vault::info(m_paths.vaultPath).sizeText);
        if (m_saveState && !m_dirty)
            m_saveState->setText(QStringLiteral("已加密保存 %1").arg(QTime::currentTime().toString("HH:mm:ss")));
    } else if (m_saveState) {
        m_saveState->setText(QStringLiteral("加密保存失败"));
    }
    Q_UNUSED(clearPlain);
    if (!ok && backupAfter)
        m_backupAfterVault = true;   // 写回失败时保留退出备份请求，退出时再尝试
    if (m_vaultPending && !m_shutdownDone) {
        m_vaultPending = false;
        const bool cp = m_vaultClearPending;
        m_vaultClearPending = false;
        commitVault(nullptr, cp);
        return;
    }
}

void MainWindow::shutdown()
{
    if (m_shutdownDone)
        return;
    m_shutdownDone = true;
    if (m_saveTimer) m_saveTimer->stop();
    if (m_vaultTimer) m_vaultTimer->stop();
    if (m_searchTimer) m_searchTimer->stop();
    if (m_wordTimer) m_wordTimer->stop();
    if (m_filterTimer) m_filterTimer->stop();
    // 先等后台加密写回（可能正在打包大仓库）结束，避免与下方同步提交并发写同一个仓库文件
    if (m_vaultThread && m_vaultThread->isRunning()) {
        m_vaultThread->wait();
    }
    m_vaultBusy = false;
    m_vaultPending = false;
    if (m_dirty && m_editingNode && !m_previewing)
        saveCurrentNode();
    if (m_diary) m_diary->finishAsyncSave();
    if (m_doc) m_doc->finishAsyncSave();
    if (m_diary) m_diary->save();
    if (m_doc) m_doc->save();
    saveUiConfig();   // 必须在清除明文之前写入，否则工作目录会残留 界面配置.json
    QString err;
    m_backupAfterVault = false;
    if (!commitVaultSync(&err, true))
        fprintf(stderr, "final vault commit failed: %s\n", err.toUtf8().constData());
    else
        Vault::backupIfChanged(m_paths.vaultPath);   // 退出（关闭窗口）时备份，仅保留最近 3 份
    if (m_tray) m_tray->hide();
}

void MainWindow::closeEvent(QCloseEvent *event)
{
    // 与 Python 版一致：点 ✕ / Alt+F4 只保存并隐藏到托盘；真正退出走托盘菜单或「文件→退出」
    if (!m_reallyQuit && m_tray && m_tray->isVisible()) {
        event->ignore();
        lockToTray();
        return;
    }
    shutdown();
    event->accept();
    QApplication::quit();
}

// ============================================================ 界面构建

void MainWindow::buildUi()
{
    auto *central = new QWidget(this);
    central->setObjectName("root");
    setCentralWidget(central);
    auto *rootLay = new QVBoxLayout(central);
    rootLay->setContentsMargins(0, 0, 0, 0);
    rootLay->setSpacing(0);

    m_titleBar = new TitleBar(this, AppVersion::title());
    rootLay->addWidget(m_titleBar);

    buildMenuBar(rootLay);

    auto *row = new QWidget(central);
    auto *rowLay = new QHBoxLayout(row);
    rowLay->setContentsMargins(0, 0, 0, 0);
    rowLay->setSpacing(0);

    // 左侧窄导航条
    m_navBar = new QWidget(row);
    m_navBar->setObjectName("iconBar");
    m_navBar->setFixedWidth(m_navWidth);
    auto *navLay = new QVBoxLayout(m_navBar);
    navLay->setContentsMargins(4, 10, 4, 8);
    navLay->setSpacing(6);
    struct NavDef { const char *icon; const char *label; const char *module; };
    const NavDef navs[] = {
        {"🏠", "首页", "home"},
        {"📔", "日记", "diary"},
        {"📄", "文档", "doc"},
        {"⚙", "设置", "settings"},
    };
    for (const NavDef &n : navs) {
        auto *b = new QPushButton(QString("%1\n%2").arg(QString::fromUtf8(n.icon), QString::fromUtf8(n.label)), m_navBar);
        b->setObjectName("navItem");
        b->setCheckable(true);
        b->setAutoExclusive(true);
        b->setFocusPolicy(Qt::NoFocus);
        b->setCursor(Qt::PointingHandCursor);
        b->setFixedHeight(54);
        b->setProperty("module", QString::fromUtf8(n.module));
        QString mod = QString::fromUtf8(n.module);
        connect(b, &QPushButton::clicked, this, [this, mod]() { goModule(mod); });
        navLay->addWidget(b);
        m_navButtons.append(b);
    }
    navLay->addStretch(1);
    rowLay->addWidget(m_navBar);

    m_stack = new QStackedWidget(row);
    m_stack->addWidget(buildHomePage());
    m_stack->addWidget(buildEditorWorkspace());
    // 搜索页 / 设置页改为首次进入时再构建：启动时创建并 polish 这两个不可见页面要 ~70ms，
    // 改成 placeholder，goModule 进对应模块时再真正建控件，启动与登录都更快。
    auto *searchStub = new QWidget(m_stack);
    m_stack->addWidget(searchStub);
    auto *settingsStub = new QWidget(m_stack);
    m_stack->addWidget(settingsStub);
    rowLay->addWidget(m_stack, 1);

    rootLay->addWidget(row, 1);
    m_layoutTier = -1;
    applyResponsiveLayout();
}

void MainWindow::buildMenuBar(QVBoxLayout *rootLay)
{
    auto *bar = new QWidget(this);
    bar->setObjectName("menuBar");
    m_menuBar = bar;
    bar->setFixedHeight(32);
    auto *hl = new QHBoxLayout(bar);
    hl->setContentsMargins(8, 0, 8, 0);
    hl->setSpacing(2);

    auto addMenu = [&](const QString &title) -> QMenu * {
        auto *btn = makeButton(title, "menuBtn", QString(), bar);
        auto *menu = new QMenu(btn);
        btn->setMenu(menu);
        hl->addWidget(btn);
        m_menuButtons.append(btn);
        return menu;
    };
    // 快捷键统一由窗口级 QShortcut 处理；菜单里只显示提示文字（\t 后为提示，不注册按键，避免歧义冲突）
    auto addAct = [](QMenu *m, const QString &text, const QKeySequence &seq = QKeySequence()) -> QAction * {
        QAction *a = m->addAction(seq.isEmpty() ? text : text + QStringLiteral("\t") + seq.toString(QKeySequence::NativeText));
        return a;
    };
    auto addSep = [](QMenu *m) { m->addSeparator(); };

    // ---------- 文件
    QMenu *file = addMenu(QStringLiteral("文件"));
    connect(addAct(file, QStringLiteral("新建日记"), QKeySequence("Ctrl+N")), &QAction::triggered, this,
            [this]() { newDiaryForDate(QDate::currentDate(), true); });
    connect(addAct(file, QStringLiteral("新建文档"), QKeySequence("Ctrl+Shift+N")), &QAction::triggered, this,
            [this]() { goModule(QStringLiteral("doc")); newDocAction(false); });
    connect(addAct(file, QStringLiteral("新建文件夹（文档）")), &QAction::triggered, this,
            [this]() { goModule(QStringLiteral("doc")); newDocAction(true); });
    addSep(file);
    connect(addAct(file, QStringLiteral("保存"), QKeySequence("Ctrl+S")), &QAction::triggered, this, [this]() {
        flushSave();
        QString msg;
        if (commitVault(&msg)) {
            if (m_saveState)
                m_saveState->setText(QStringLiteral("已加密保存 %1").arg(QTime::currentTime().toString("HH:mm:ss")));
        } else if (!msg.isEmpty()) {
            message(QStringLiteral("保存失败"), msg);
        }
    });
    connect(addAct(file, QStringLiteral("隐藏窗口并锁定")), &QAction::triggered, this, &MainWindow::lockToTray);
    addSep(file);
    connect(addAct(file, QStringLiteral("打印…"), QKeySequence("Ctrl+P")), &QAction::triggered, this,
            &MainWindow::printCurrentDocument);
    addSep(file);
    connect(addAct(file, QStringLiteral("导入文件…"), QKeySequence("Ctrl+I")), &QAction::triggered, this,
            [this]() { importFilesDialog(); });
    connect(addAct(file, QStringLiteral("导入文件夹…")), &QAction::triggered, this,
            [this]() { importFolderDialog(); });
    connect(addAct(file, QStringLiteral("插入图片…"), QKeySequence("Ctrl+Shift+G")), &QAction::triggered, this,
            &MainWindow::insertImageDialog);
    connect(addAct(file, QStringLiteral("导出当前文档…")), &QAction::triggered, this,
            &MainWindow::exportCurrentDocDialog);
    connect(addAct(file, QStringLiteral("导出目录…")), &QAction::triggered, this,
            &MainWindow::exportFolderTreeDialog);
    addSep(file);
    connect(addAct(file, QStringLiteral("导出当前文档的图片…")), &QAction::triggered, this,
            &MainWindow::exportCurrentDocImages);
    connect(addAct(file, QStringLiteral("清理内嵌文件（释放空间）…")), &QAction::triggered, this,
            &MainWindow::cleanEmbeddedFiles);
    connect(addAct(file, QStringLiteral("清理未使用的图片（释放空间）…")), &QAction::triggered, this,
            &MainWindow::cleanOrphanImages);
    addSep(file);
    connect(addAct(file, QStringLiteral("加密导出（全部数据）…"), QKeySequence("Ctrl+Shift+E")), &QAction::triggered, this,
            &MainWindow::exportEncryptedDialog);
    connect(addAct(file, QStringLiteral("加密导入（全部数据）…"), QKeySequence("Ctrl+Shift+I")), &QAction::triggered, this,
            &MainWindow::importEncryptedDialog);
    addSep(file);
    connect(addAct(file, QStringLiteral("账号…")), &QAction::triggered, this, &MainWindow::showAccountDialog);
    connect(addAct(file, QStringLiteral("加密仓库信息…")), &QAction::triggered, this, &MainWindow::showVaultInfo);
    connect(addAct(file, QStringLiteral("另存仓库副本…")), &QAction::triggered, this, &MainWindow::copyVaultDialog);
    addSep(file);
    connect(addAct(file, QStringLiteral("退出")), &QAction::triggered, this, &MainWindow::quitApp);

    // ---------- 编辑
    QMenu *edit = addMenu(QStringLiteral("编辑"));
    connect(addAct(edit, QStringLiteral("撤销"), QKeySequence("Ctrl+Z")), &QAction::triggered, this,
            [this]() { if (m_editor) m_editor->undo(); });
    connect(addAct(edit, QStringLiteral("重做"), QKeySequence("Ctrl+Y")), &QAction::triggered, this,
            [this]() { if (m_editor) m_editor->redo(); });
    addSep(edit);
    connect(addAct(edit, QStringLiteral("剪切"), QKeySequence("Ctrl+X")), &QAction::triggered, this,
            [this]() { if (m_editor) m_editor->cut(); });
    connect(addAct(edit, QStringLiteral("复制"), QKeySequence("Ctrl+C")), &QAction::triggered, this,
            [this]() { if (m_editor) m_editor->copy(); });
    connect(addAct(edit, QStringLiteral("粘贴"), QKeySequence("Ctrl+V")), &QAction::triggered, this,
            [this]() { if (m_editor) m_editor->paste(); });
    connect(addAct(edit, QStringLiteral("粘贴剪贴板图片")), &QAction::triggered, this,
            &MainWindow::pasteImageFromClipboard);
    connect(addAct(edit, QStringLiteral("全选"), QKeySequence("Ctrl+A")), &QAction::triggered, this,
            [this]() { if (m_editor) m_editor->selectAll(); });
    addSep(edit);
    connect(addAct(edit, QStringLiteral("插入图片…"), QKeySequence("Ctrl+Shift+G")), &QAction::triggered, this, &MainWindow::insertImageDialog);
    connect(addAct(edit, QStringLiteral("插入表格…"), QKeySequence("Ctrl+Shift+T")), &QAction::triggered, this, &MainWindow::insertTableDialog);
    connect(addAct(edit, QStringLiteral("表格属性（宽高 / 边框磅值）…"), QKeySequence("Ctrl+Shift+R")), &QAction::triggered,
            this, &MainWindow::tablePropertiesDialog);
    connect(addAct(edit, QStringLiteral("插入代码块")), &QAction::triggered, this, &MainWindow::insertCodeBlockAction);
    connect(addAct(edit, QStringLiteral("一键 MD 代码修饰"), QKeySequence("Ctrl+Shift+M")), &QAction::triggered,
            this, &MainWindow::decorateSelectionAsMarkdownCode);
    connect(addAct(edit, QStringLiteral("格式刷"), QKeySequence("Ctrl+Shift+C")), &QAction::triggered, this,
            [this]() { toggleFormatBrush(false); });
    connect(addAct(edit, QStringLiteral("清除格式")), &QAction::triggered, this, &MainWindow::clearFormat);

    // ---------- 视图
    QMenu *view = addMenu(QStringLiteral("视图"));
    connect(addAct(view, QStringLiteral("首页")), &QAction::triggered, this, [this]() { goModule(QStringLiteral("home")); });
    connect(addAct(view, QStringLiteral("日记")), &QAction::triggered, this, [this]() { goModule(QStringLiteral("diary")); });
    connect(addAct(view, QStringLiteral("文档")), &QAction::triggered, this, [this]() { goModule(QStringLiteral("doc")); });
    connect(addAct(view, QStringLiteral("搜索")), &QAction::triggered, this, [this]() { goModule(QStringLiteral("search")); });
    connect(addAct(view, QStringLiteral("设置")), &QAction::triggered, this, [this]() { goModule(QStringLiteral("settings")); });
    addSep(view);
    connect(addAct(view, QStringLiteral("预览 / 编辑切换"), QKeySequence("Ctrl+Shift+P")), &QAction::triggered, this,
            &MainWindow::togglePreview);
    connect(addAct(view, QStringLiteral("Markdown 模式（当前文件）")), &QAction::triggered, this,
            &MainWindow::toggleMarkdownMode);
    connect(addAct(view, QStringLiteral("插入代码块")), &QAction::triggered, this,
            &MainWindow::insertCodeBlockAction);
    addSep(view);
    connect(addAct(view, QStringLiteral("展开全部")), &QAction::triggered, this,
            [this]() { expandActiveTree(true); });
    connect(addAct(view, QStringLiteral("折叠全部")), &QAction::triggered, this,
            [this]() { expandActiveTree(false); });
    connect(addAct(view, QStringLiteral("收起 / 展开左侧目录栏"), QKeySequence("Ctrl+Shift+L")), &QAction::triggered,
            this, [this]() { toggleSidebarCollapsed(!m_sidebarCollapsed); });
    addSep(view);
    connect(addAct(view, QStringLiteral("专注全屏"), QKeySequence("F11")), &QAction::triggered, this,
            &MainWindow::toggleFocusFullscreen);
    connect(addAct(view, QStringLiteral("刷新")), &QAction::triggered, this, &MainWindow::refreshCurrentView);
    addSep(view);
    QMenu *themeMenu = view->addMenu(QStringLiteral("界面风格"));
    auto *themeGroup = new QActionGroup(themeMenu);
    themeGroup->setExclusive(true);
    for (const auto &pair : Theme::list()) {
        QAction *a = themeMenu->addAction(pair.second);
        a->setCheckable(true);
        a->setChecked(pair.first == m_themeKey);
        themeGroup->addAction(a);
        QString key = pair.first;
        connect(a, &QAction::triggered, this, [this, key]() { applyTheme(key, true); });
    }
    QMenu *fontMenu = view->addMenu(QStringLiteral("界面字号"));
    const int sizes[] = {12, 13, 15, 17};
    const char *sizeNames[] = {"小", "标准", "大", "特大"};
    for (int i = 0; i < 4; ++i) {
        QAction *a = fontMenu->addAction(QStringLiteral("%1（%2px）").arg(QString::fromUtf8(sizeNames[i])).arg(sizes[i]));
        a->setCheckable(true);
        a->setChecked(sizes[i] == m_fontSize);
        int sz = sizes[i];
        connect(a, &QAction::triggered, this, [this, sz]() { applyFontSize(sz, true); });
    }

    // ---------- 工具
    QMenu *tools = addMenu(QStringLiteral("工具"));
    connect(addAct(tools, QStringLiteral("搜索"), QKeySequence("Ctrl+F")), &QAction::triggered, this,
            [this]() { goModule(QStringLiteral("search")); });
    addSep(tools);
    connect(addAct(tools, QStringLiteral("修改登录密码…")), &QAction::triggered, this, &MainWindow::changePasswordDialog);
    connect(addAct(tools, QStringLiteral("账号与密保…")), &QAction::triggered, this, &MainWindow::showAccountDialog);
    connect(addAct(tools, QStringLiteral("加密仓库信息…")), &QAction::triggered, this, &MainWindow::showVaultInfo);
    connect(addAct(tools, QStringLiteral("复制当前仓库副本…")), &QAction::triggered, this, &MainWindow::copyVaultDialog);
    connect(addAct(tools, QStringLiteral("打开仓库所在文件夹")), &QAction::triggered, this, [this]() {
        QDesktopServices::openUrl(QUrl::fromLocalFile(QFileInfo(m_paths.vaultPath).absolutePath()));
    });

    // ---------- 帮助
    QMenu *help = addMenu(QStringLiteral("帮助"));
    connect(addAct(help, QStringLiteral("关于记事本")), &QAction::triggered, this, [this]() {
        message(QStringLiteral("关于记事本"),
                QStringLiteral("<b>记事本 %1</b>（C++ / Qt5 原生版）<br>%2<br><br>"
                               "全部日记、文档、图片与附件加密保存在一个 .data 仓库文件中；"
                               "登录密码即仓库解锁密钥（PBKDF2-HMAC-SHA256 200000 次迭代 + AES-128-CBC + HMAC-SHA256）。<br>"
                               "启动即原生运行，无需解压运行时，告别启动等待与输入卡顿。")
                    .arg(QLatin1String(AppVersion::kVersion), AppVersion::fullLine()));
    });
    connect(addAct(help, QStringLiteral("快捷键")), &QAction::triggered, this, [this]() {
        message(QStringLiteral("快捷键"),
                QStringLiteral("Ctrl+N 新建日记　　Ctrl+Shift+N 新建文档<br>"
                               "Ctrl+S 立即加密保存　　Ctrl+F 搜索<br>"
                               "Ctrl+I 导入文件　　Ctrl+P 打印<br>"
                               "Ctrl+Shift+G 插入图片　　Ctrl+Shift+T 插入表格<br>"
                               "Ctrl+Shift+R 表格属性　　Ctrl+Shift+M 一键 MD 代码修饰<br>"
                               "Ctrl+Shift+P 预览/编辑　　Ctrl+B 粗体　　Ctrl+U 下划线<br>"
                               "F11 专注全屏　　Esc 退出全屏"));
    });

    hl->addStretch(1);
    auto *hint = new QLabel(QStringLiteral("所有数据加密保存在单个仓库文件中"), bar);
    hint->setObjectName("menuHint");
    hl->addWidget(hint);
    rootLay->addWidget(bar);
}

// ============================================================ 首页

QWidget *MainWindow::buildHomePage()
{
    auto *page = new QWidget(this);
    page->setObjectName("overview");
    auto *v = new QVBoxLayout(page);
    v->setContentsMargins(36, 26, 36, 26);
    v->setSpacing(14);

    auto *head = new QHBoxLayout();
    auto *titleCol = new QVBoxLayout();
    titleCol->setSpacing(2);
    m_homeTitle = new QLabel(QStringLiteral("你好，%1").arg(m_account.value("username").toString()), page);
    m_homeTitle->setObjectName("ovTitle");
    m_homeDate = new QLabel(page);
    m_homeDate->setObjectName("ovDate");
    titleCol->addWidget(m_homeTitle);
    titleCol->addWidget(m_homeDate);
    head->addLayout(titleCol, 1);

    auto *newDiaryBtn = makeButton(QStringLiteral("✍ 写今天的日记"), "ovPrimary", QString(), page);
    newDiaryBtn->setFixedHeight(38);
    connect(newDiaryBtn, &QPushButton::clicked, this, [this]() {
        newDiaryForDate(QDate::currentDate(), true);
    });
    auto *newDocBtn = makeButton(QStringLiteral("＋ 新建文档"), "ovGhost", QString(), page);
    connect(newDocBtn, &QPushButton::clicked, this, [this]() {
        goModule(QStringLiteral("doc"));
        newDocAction(false);
    });
    auto *importBtn = makeButton(QStringLiteral("⇪ 导入文件"), "ovGhost", QString(), page);
    connect(importBtn, &QPushButton::clicked, this, [this]() { importFilesDialog(); });
    head->addWidget(newDiaryBtn);
    head->addWidget(newDocBtn);
    head->addWidget(importBtn);
    v->addLayout(head);

    // 统计卡片
    auto *cards = new QHBoxLayout();
    cards->setSpacing(12);
    auto makeCard = [&](const QString &caption, QLabel *&numOut) {
        auto *card = new QFrame(page);
        card->setObjectName("ovCard");
        auto *cl = new QVBoxLayout(card);
        cl->setContentsMargins(16, 12, 16, 12);
        cl->setSpacing(2);
        numOut = new QLabel(QStringLiteral("0"), card);
        numOut->setObjectName("ovNum");
        auto *cap = new QLabel(caption, card);
        cap->setObjectName("ovCap");
        cl->addWidget(numOut);
        cl->addWidget(cap);
        cards->addWidget(card, 1);
    };
    makeCard(QStringLiteral("篇日记"), m_statDiary);
    makeCard(QStringLiteral("篇文档"), m_statDoc);
    makeCard(QStringLiteral("总字数"), m_statWords);
    makeCard(QStringLiteral("加密仓库"), m_statVault);
    v->addLayout(cards);

    // 最近日记
    auto *recentHead = new QHBoxLayout();
    auto *rt = new QLabel(QStringLiteral("最近日记"), page);
    rt->setObjectName("ovSub");
    recentHead->addWidget(rt);
    recentHead->addStretch(1);
    auto *more = makeButton(QStringLiteral("查看全部 →"), "link", QString(), page);
    connect(more, &QPushButton::clicked, this, [this]() { goModule(QStringLiteral("diary")); });
    recentHead->addWidget(more);
    v->addLayout(recentHead);

    m_recentList = new QListWidget(page);
    m_recentList->setObjectName("ovRecent");
    m_recentList->setFocusPolicy(Qt::NoFocus);
    m_recentList->setCursor(Qt::PointingHandCursor);
    connect(m_recentList, &QListWidget::itemClicked, this, [this](QListWidgetItem *item) {
        QString id = item->data(Qt::UserRole).toString();
        if (id.isEmpty())
            return;
        goModule(QStringLiteral("diary"));
        openNodeById(true, id);
    });
    v->addWidget(m_recentList, 1);

    auto *tip = new QLabel(QStringLiteral("数据只保存在本地这一个加密仓库里 · 换设备拷贝 Data 目录下的 .data 文件并用原账号密码登录即可"), page);
    tip->setObjectName("ovDate");
    v->addWidget(tip);
    auto *verLabel = new QLabel(AppVersion::fullLine(), page);
    verLabel->setObjectName("ovCap");
    v->addWidget(verLabel);
    return page;
}

// ============================================================ 编辑器工作区

QWidget *MainWindow::buildDiarySidebar()
{
    auto *side = new QWidget(this);
    side->setObjectName("sidebar");
    side->setMinimumWidth(180);
    side->setMaximumWidth(720);
    auto *v = new QVBoxLayout(side);
    v->setContentsMargins(10, 10, 10, 8);
    v->setSpacing(6);

    m_calendar = new CalendarPanel(side);
    v->addWidget(m_calendar);
    connect(m_calendar, &CalendarPanel::dateClicked, this, [this](const QDate &d) {
        newDiaryForDate(d, true);
    });

    auto *head = new QHBoxLayout();
    head->setSpacing(4);
    auto *lh = new QLabel(QStringLiteral("日记目录"), side);
    lh->setObjectName("listHead");
    head->addWidget(lh);
    head->addStretch(1);
    auto *nd = makeButton(QStringLiteral("＋日记"), "miniTool", QStringLiteral("新建日记（Ctrl+N）"), side);
    connect(nd, &QPushButton::clicked, this, [this]() { newDiaryForDate(QDate::currentDate(), true); });
    auto *nf = makeButton(QStringLiteral("＋子层"), "miniTool", QStringLiteral("在选中项下新建子层"), side);
    connect(nf, &QPushButton::clicked, this, [this]() {
        QString parentId = m_diary->root;
        if (m_diaryTree && m_diaryTree->currentItem()) {
            QString cid = m_diaryTree->currentItem()->data(0, Qt::UserRole).toString();
            if (!cid.isEmpty() && m_diary->get(cid))
                parentId = cid;
        }
        createChildNode(true, parentId, QStringLiteral("folder"));
    });
    m_sideToggleBtn = makeButton(QStringLiteral("«"), "sideToggle",
                                 QStringLiteral("收起左侧目录栏（可再次展开）"), side);
    connect(m_sideToggleBtn, &QPushButton::clicked, this, [this]() { toggleSidebarCollapsed(true); });
    head->addWidget(nd);
    head->addWidget(nf);
    head->addWidget(m_sideToggleBtn);
    v->addLayout(head);

    m_diaryFilter = new QLineEdit(side);
    m_diaryFilter->setObjectName("search");
    m_diaryFilter->setPlaceholderText(QStringLiteral("筛选日记（标题 / 内容）"));
    connect(m_diaryFilter, &QLineEdit::textChanged, this, [this]() {
        m_filterTimerDiary = true;
        if (m_filterTimer) {
            m_filterTimer->start();
        } else {
            rebuildTree(true);
            highlightEditorKeyword(m_diaryFilter->text().trimmed());
        }
    });
    v->addWidget(m_diaryFilter);

    m_diaryTree = new NodeTreeWidget(side);
    m_diaryTree->setObjectName("diaryTree");
    m_diaryTree->setDragPrefix(QStringLiteral("d"));
    m_diaryTree->setIndentation(14);
    m_diaryTreeDelegate = new KeywordHighlightDelegate(m_diaryTree);
    m_diaryTree->setItemDelegate(m_diaryTreeDelegate);
    m_diaryTree->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(m_diaryTree, &QTreeWidget::itemClicked, this, [this](QTreeWidgetItem *it, int) { onTreeClicked(true, it); });
    connect(m_diaryTree, &QTreeWidget::customContextMenuRequested, this, [this](const QPoint &p) { showTreeMenu(true, p); });
    connect(m_diaryTree, &NodeTreeWidget::nodesDropped, this,
            [this](const QStringList &ids, const QString &targetId) { handleTreeDrop(true, ids, targetId); });
    v->addWidget(m_diaryTree, 1);
    return side;
}

QWidget *MainWindow::buildDocSidebar()
{
    auto *side = new QWidget(this);
    side->setObjectName("sidebar");
    side->setMinimumWidth(180);
    side->setMaximumWidth(720);
    auto *v = new QVBoxLayout(side);
    v->setContentsMargins(10, 10, 10, 8);
    v->setSpacing(6);

    auto *head = new QHBoxLayout();
    head->setSpacing(4);
    auto *lh = new QLabel(QStringLiteral("文档库"), side);
    lh->setObjectName("listHead");
    head->addWidget(lh);
    head->addStretch(1);
    auto *nd = makeButton(QStringLiteral("＋文档"), "miniTool", QStringLiteral("新建文档（Ctrl+Shift+N）"), side);
    connect(nd, &QPushButton::clicked, this, [this]() { newDocAction(false); });
    auto *nf = makeButton(QStringLiteral("＋子层"), "miniTool", QStringLiteral("在选中项下新建子层"), side);
    connect(nf, &QPushButton::clicked, this, [this]() {
        QString parentId = m_doc->root;
        if (m_docTree && m_docTree->currentItem()) {
            QString cid = m_docTree->currentItem()->data(0, Qt::UserRole).toString();
            if (!cid.isEmpty() && m_doc->get(cid))
                parentId = cid;
        }
        createChildNode(false, parentId, QStringLiteral("folder"));
    });
    m_sideToggleBtn = makeButton(QStringLiteral("«"), "sideToggle",
                                 QStringLiteral("收起左侧目录栏（可再次展开）"), side);
    connect(m_sideToggleBtn, &QPushButton::clicked, this, [this]() { toggleSidebarCollapsed(true); });
    head->addWidget(nd);
    head->addWidget(nf);
    head->addWidget(m_sideToggleBtn);
    v->addLayout(head);

    m_docFilter = new QLineEdit(side);
    m_docFilter->setObjectName("search");
    m_docFilter->setPlaceholderText(QStringLiteral("筛选文档（标题 / 内容）"));
    connect(m_docFilter, &QLineEdit::textChanged, this, [this]() {
        m_filterTimerDiary = false;
        if (m_filterTimer) {
            m_filterTimer->start();
        } else {
            rebuildTree(false);
            highlightEditorKeyword(m_docFilter->text().trimmed());
        }
    });
    v->addWidget(m_docFilter);

    m_docTree = new NodeTreeWidget(side);
    m_docTree->setObjectName("docTree");
    m_docTree->setDragPrefix(QStringLiteral("c"));
    m_docTree->setIndentation(14);
    m_docTreeDelegate = new KeywordHighlightDelegate(m_docTree);
    m_docTree->setItemDelegate(m_docTreeDelegate);
    m_docTree->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(m_docTree, &QTreeWidget::itemClicked, this, [this](QTreeWidgetItem *it, int) { onTreeClicked(false, it); });
    connect(m_docTree, &QTreeWidget::customContextMenuRequested, this, [this](const QPoint &p) { showTreeMenu(false, p); });
    connect(m_docTree, &NodeTreeWidget::nodesDropped, this,
            [this](const QStringList &ids, const QString &targetId) { handleTreeDrop(false, ids, targetId); });
    v->addWidget(m_docTree, 1);

    auto *tip = new QLabel(QStringLiteral("支持导入 PDF / DOCX / XLSX / PPTX / RTF / ODT / EPUB / CSV / TXT / Markdown / HTML / 图片"), side);
    tip->setObjectName("hint");
    tip->setWordWrap(true);
    v->addWidget(tip);
    return side;
}

QWidget *MainWindow::buildEditorWorkspace()
{
    auto *page = new QWidget(this);
    auto *lay = new QHBoxLayout(page);
    lay->setContentsMargins(0, 0, 0, 0);
    lay->setSpacing(0);

    m_diarySidebar = buildDiarySidebar();
    m_docSidebar = buildDocSidebar();
    m_docSidebar->hide();

    m_sideSplitter = new QSplitter(Qt::Horizontal, page);
    m_sideSplitter->setObjectName("sideSplitter");
    m_sideSplitter->setHandleWidth(5);
    m_sideSplitter->setChildrenCollapsible(false);
    m_sideSplitter->addWidget(m_diarySidebar);
    m_sideSplitter->addWidget(m_docSidebar);
    connect(m_sideSplitter, &QSplitter::splitterMoved, this, &MainWindow::onSidebarSplitterMoved);

    auto *right = new QWidget(page);
    right->setMinimumWidth(0);
    auto *rv = new QVBoxLayout(right);
    rv->setContentsMargins(14, 2, 14, 6);
    rv->setSpacing(0);

    // 顶部信息条
    auto *header = new QWidget(right);
    header->setObjectName("editorToolbar");
    auto *hl = new QHBoxLayout(header);
    hl->setContentsMargins(8, 6, 6, 4);
    hl->setSpacing(8);
    m_prevDayBtn = makeButton(QStringLiteral("‹"), "nav", QStringLiteral("前一天"), header);
    m_nextDayBtn = makeButton(QStringLiteral("›"), "nav", QStringLiteral("后一天"), header);
    connect(m_prevDayBtn, &QPushButton::clicked, this, [this]() { gotoAdjacentDay(-1); });
    connect(m_nextDayBtn, &QPushButton::clicked, this, [this]() { gotoAdjacentDay(1); });
    m_dateTitle = new QLabel(QStringLiteral("未选择"), header);
    m_dateTitle->setObjectName("dateTitle");
    m_dateWeek = new QLabel(header);
    m_dateWeek->setObjectName("dateWeek");
    m_saveState = new QLabel(header);
    m_saveState->setObjectName("saveState");
    m_sideExpandBtn = makeButton(QStringLiteral("»"), "sideToggle",
                                 QStringLiteral("展开左侧目录栏"), header);
    m_sideExpandBtn->hide();
    connect(m_sideExpandBtn, &QPushButton::clicked, this, [this]() { toggleSidebarCollapsed(false); });
    m_previewBtn = makeButton(QStringLiteral("预览"), "modeBtn", QStringLiteral("切换预览 / 编辑（Ctrl+Shift+P）"), header);
    m_previewBtn->setCheckable(true);
    connect(m_previewBtn, &QPushButton::clicked, this, [this]() { togglePreview(); });
    m_exportBtn = makeButton(QStringLiteral("导出"), "modeBtn", QStringLiteral("导出当前文件…"), header);
    connect(m_exportBtn, &QPushButton::clicked, this, &MainWindow::exportCurrentDocDialog);
    hl->addWidget(m_prevDayBtn);
    hl->addWidget(m_nextDayBtn);
    hl->addWidget(m_dateTitle);
    hl->addWidget(m_dateWeek);
    hl->addStretch(1);
    hl->addWidget(m_saveState);
    hl->addWidget(m_sideExpandBtn);
    hl->addWidget(m_previewBtn);
    hl->addWidget(m_exportBtn);
    rv->addWidget(header);

    // 正文卡片区域
    auto *body = new QWidget(right);
    body->setObjectName("editorBody");
    auto *bv = new QVBoxLayout(body);
    bv->setContentsMargins(22, 14, 22, 8);
    bv->setSpacing(8);

    m_titleEdit = new QLineEdit(body);
    m_titleEdit->setObjectName("title");
    m_titleEdit->setPlaceholderText(QStringLiteral("标题（可选）"));
    connect(m_titleEdit, &QLineEdit::textChanged, this, [this]() { if (!m_loading) onMetaModified(); });
    bv->addWidget(m_titleEdit);

    // 日记元信息行：心情 / 标签
    m_metaRow = new QWidget(body);
    auto *ml = new QHBoxLayout(m_metaRow);
    ml->setContentsMargins(0, 0, 0, 0);
    ml->setSpacing(8);
    auto *moodLab = new QLabel(QStringLiteral("心情"), m_metaRow);
    moodLab->setObjectName("fieldLabel");
    m_moodCombo = new QComboBox(m_metaRow);
    m_moodCombo->setObjectName("fmtCombo");
    m_moodCombo->addItems(QStringList() << QStringLiteral("（无）") << QStringLiteral("开心") << QStringLiteral("平静")
                                        << QStringLiteral("期待") << QStringLiteral("难过") << QStringLiteral("生气")
                                        << QStringLiteral("疲惫"));
    connect(m_moodCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
        if (!m_loading) onMetaModified();
    });
    auto *tagsLab = new QLabel(QStringLiteral("标签"), m_metaRow);
    tagsLab->setObjectName("fieldLabel");
    m_tagsEdit = new QLineEdit(m_metaRow);
    m_tagsEdit->setObjectName("tags");
    m_tagsEdit->setPlaceholderText(QStringLiteral("用逗号分隔，例如：工作, 生活"));
    connect(m_tagsEdit, &QLineEdit::textChanged, this, [this]() { if (!m_loading) onMetaModified(); });
    ml->addWidget(moodLab);
    ml->addWidget(m_moodCombo);
    ml->addWidget(tagsLab);
    ml->addWidget(m_tagsEdit, 1);
    bv->addWidget(m_metaRow);

    // 富文本格式栏
    m_fmtBar = buildFormatBar(body);
    bv->addWidget(m_fmtBar);

    m_editor = new RichTextEdit(body);
    connect(m_editor, &QTextEdit::textChanged, this, [this]() {
        if (m_loading) return;
        onEditorModified();
        // 字数统计节流刷新：大文档下每次按键同步改 QLabel 文本会带来额外重排
        if (m_wordTimer)
            m_wordTimer->start();
        else
            updateWordCount();
    });
    connect(m_editor, &RichTextEdit::saveRequested, this, [this]() {
        flushSave();
        QString err;
        if (!commitVault(&err))
            message(QStringLiteral("保存失败"), err);
    });
    connect(m_editor, &RichTextEdit::tablePropertiesRequested, this, [this]() { tablePropertiesDialog(); });
    connect(m_editor, &RichTextEdit::mdCodeDecorationRequested, this, [this]() { decorateSelectionAsMarkdownCode(); });
    connect(m_editor, &QTextEdit::cursorPositionChanged, this, [this]() {
        // 拖选时每移动一个像素都会触发，节流到 45ms 合并刷新，避免选择卡顿
        if (!m_loading && m_fmtTimer) m_fmtTimer->start();
    });
    bv->addWidget(m_editor, 1);
    // 大文档打开时覆盖在编辑器上的加载提示（同步 setHtml 前先绘制，避免白屏无反馈）
    m_loadMask = new QLabel(m_editor);
    m_loadMask->setObjectName("loadMask");
    m_loadMask->setAlignment(Qt::AlignCenter);
    m_loadMask->setAttribute(Qt::WA_TransparentForMouseEvents, true);
    m_loadMask->hide();
    rv->addWidget(body, 1);

    // 底部字数 / 窗口缩放手柄
    auto *footer = new QWidget(right);
    auto *fl = new QHBoxLayout(footer);
    fl->setContentsMargins(8, 2, 2, 2);
    m_wordCount = new QLabel(QStringLiteral("0 字"), footer);
    m_wordCount->setObjectName("footer");
    fl->addWidget(m_wordCount);
    fl->addStretch(1);
    auto *grip = new QSizeGrip(footer);
    grip->setFixedSize(16, 16);
    fl->addWidget(grip, 0, Qt::AlignBottom | Qt::AlignRight);
    rv->addWidget(footer);

    m_sideSplitter->addWidget(right);
    // 仅真实鼠标拖动分隔条时记录用户自定义宽度，程序化布局不覆盖响应式逻辑
    for (int i = 0; i < m_sideSplitter->count() - 1; ++i)
        m_sideSplitter->handle(i)->installEventFilter(this);
    m_sideSplitter->setStretchFactor(0, 0);
    m_sideSplitter->setStretchFactor(1, 0);
    m_sideSplitter->setStretchFactor(2, 1);
    lay->addWidget(m_sideSplitter, 1);
    return page;
}

// ============================================================ 搜索页 / 设置页

void MainWindow::ensureSearchPage()
{
    if (m_searchPage || !m_stack)
        return;
    m_searchPage = buildSearchPage();
    QWidget *stub = m_stack->widget(2);
    m_stack->insertWidget(2, m_searchPage);
    if (stub) {
        m_stack->removeWidget(stub);
        stub->deleteLater();
    }
}

void MainWindow::ensureSettingsPage()
{
    if (m_settingsPage || !m_stack)
        return;
    m_settingsPage = buildSettingsPage();
    QWidget *stub = m_stack->widget(3);
    m_stack->insertWidget(3, m_settingsPage);
    if (stub) {
        m_stack->removeWidget(stub);
        stub->deleteLater();
    }
}

QWidget *MainWindow::buildSearchPage()
{
    auto *page = new QWidget(this);
    page->setObjectName("overview");
    auto *v = new QVBoxLayout(page);
    v->setContentsMargins(32, 24, 32, 24);
    v->setSpacing(10);

    auto *t = new QLabel(QStringLiteral("全文搜索"), page);
    t->setObjectName("ovTitle");
    v->addWidget(t);

    auto *row = new QHBoxLayout();
    m_searchEdit = new QLineEdit(page);
    m_searchEdit->setObjectName("search");
    m_searchEdit->setPlaceholderText(QStringLiteral("输入关键词，搜索日记与文档的标题和正文…"));
    m_searchEdit->setFixedHeight(38);
    connect(m_searchEdit, &QLineEdit::returnPressed, this, &MainWindow::doSearch);
    m_searchScope = new QComboBox(page);
    m_searchScope->addItems(QStringList() << QStringLiteral("全部") << QStringLiteral("仅日记") << QStringLiteral("仅文档"));
    m_searchScope->setFixedHeight(38);
    auto *btn = makeButton(QStringLiteral("搜 索"), "primary", QString(), page);
    btn->setFixedHeight(38);
    connect(btn, &QPushButton::clicked, this, &MainWindow::doSearch);
    row->addWidget(m_searchEdit, 1);
    row->addWidget(m_searchScope);
    row->addWidget(btn);
    v->addLayout(row);

    m_searchTip = new QLabel(QStringLiteral("支持标题与正文匹配，最多显示 200 条结果"), page);
    m_searchTip->setObjectName("hint");
    v->addWidget(m_searchTip);

    m_searchResults = new QListWidget(page);
    m_searchResults->setFocusPolicy(Qt::NoFocus);
    m_searchResultDelegate = new KeywordHighlightDelegate(m_searchResults);
    m_searchResults->setItemDelegate(m_searchResultDelegate);
    connect(m_searchResults, &QListWidget::itemClicked, this, [this](QListWidgetItem *item) {
        QString kind = item->data(Qt::UserRole).toString();
        QString id = item->data(Qt::UserRole + 1).toString();
        if (kind.isEmpty() || id.isEmpty())
            return;
        bool diary = (kind == QLatin1String("diary"));
        const int pos = item->data(Qt::UserRole + 2).toInt();
        const QString kw = m_searchKw;
        goModule(diary ? QStringLiteral("diary") : QStringLiteral("doc"));
        openNodeById(diary, id);
        highlightTreeKeyword(diary, kw);
        highlightEditorKeyword(kw, pos);
    });
    v->addWidget(m_searchResults, 1);
    return page;
}

QWidget *MainWindow::buildSettingsPage()
{
    auto *page = new QWidget(this);
    page->setObjectName("overview");
    auto *scroll = new QScrollArea(page);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    auto *inner = new QWidget(scroll);
    inner->setObjectName("overview");
    auto *v = new QVBoxLayout(inner);
    v->setContentsMargins(32, 24, 32, 24);
    v->setSpacing(14);

    auto *t = new QLabel(QStringLiteral("设置"), inner);
    t->setObjectName("ovTitle");
    v->addWidget(t);

    // 外观
    auto *lookCard = new QFrame(inner);
    lookCard->setObjectName("ovCard");
    auto *ll = new QVBoxLayout(lookCard);
    ll->setContentsMargins(18, 14, 18, 14);
    ll->setSpacing(10);
    auto *lt = new QLabel(QStringLiteral("外观"), lookCard);
    lt->setObjectName("ovSub");
    ll->addWidget(lt);
    auto *themeRow = new QHBoxLayout();
    themeRow->addWidget(new QLabel(QStringLiteral("界面风格"), lookCard));
    m_themeCombo = new QComboBox(lookCard);
    for (const auto &pair : Theme::list())
        m_themeCombo->addItem(pair.second, pair.first);
    connect(m_themeCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int idx) {
        if (m_themeCombo && m_themeCombo->property("loading").toBool())
            return;
        applyTheme(m_themeCombo->itemData(idx).toString(), true);
    });
    themeRow->addWidget(m_themeCombo);
    themeRow->addSpacing(16);
    themeRow->addWidget(new QLabel(QStringLiteral("界面字号"), lookCard));
    m_fontCombo = new QComboBox(lookCard);
    m_fontCombo->addItem(QStringLiteral("小（12px）"), 12);
    m_fontCombo->addItem(QStringLiteral("标准（13px）"), 13);
    m_fontCombo->addItem(QStringLiteral("大（15px）"), 15);
    m_fontCombo->addItem(QStringLiteral("特大（17px）"), 17);
    connect(m_fontCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int idx) {
        if (m_fontCombo && m_fontCombo->property("loading").toBool())
            return;
        applyFontSize(m_fontCombo->itemData(idx).toInt(), true);
    });
    themeRow->addWidget(m_fontCombo);
    themeRow->addStretch(1);
    ll->addLayout(themeRow);
    v->addWidget(lookCard);

    // 账号与安全
    auto *acctCard = new QFrame(inner);
    acctCard->setObjectName("ovCard");
    auto *al = new QVBoxLayout(acctCard);
    al->setContentsMargins(18, 14, 18, 14);
    al->setSpacing(10);
    auto *at = new QLabel(QStringLiteral("账号与安全"), acctCard);
    at->setObjectName("ovSub");
    al->addWidget(at);
    m_setAccount = new QLabel(acctCard);
    m_setAccount->setWordWrap(true);
    al->addWidget(m_setAccount);
    auto *btnRow = new QHBoxLayout();
    auto *bPwd = makeButton(QStringLiteral("修改登录密码"), "miniTool", QString(), acctCard);
    connect(bPwd, &QPushButton::clicked, this, &MainWindow::changePasswordDialog);
    auto *bAcc = makeButton(QStringLiteral("账号与密保"), "miniTool", QString(), acctCard);
    connect(bAcc, &QPushButton::clicked, this, &MainWindow::showAccountDialog);
    btnRow->addWidget(bPwd);
    btnRow->addWidget(bAcc);
    btnRow->addStretch(1);
    al->addLayout(btnRow);
    v->addWidget(acctCard);

    // 加密仓库
    auto *vaultCard = new QFrame(inner);
    vaultCard->setObjectName("ovCard");
    auto *vl = new QVBoxLayout(vaultCard);
    vl->setContentsMargins(18, 14, 18, 14);
    vl->setSpacing(10);
    auto *vt = new QLabel(QStringLiteral("加密仓库"), vaultCard);
    vt->setObjectName("ovSub");
    vl->addWidget(vt);
    m_setVault = new QLabel(vaultCard);
    m_setVault->setWordWrap(true);
    m_setVault->setTextInteractionFlags(Qt::TextSelectableByMouse);
    vl->addWidget(m_setVault);
    auto *vRow = new QHBoxLayout();
    auto *bExp = makeButton(QStringLiteral("加密导出副本…"), "miniTool", QString(), vaultCard);
    connect(bExp, &QPushButton::clicked, this, &MainWindow::exportEncryptedDialog);
    auto *bImp = makeButton(QStringLiteral("加密导入…"), "miniTool", QString(), vaultCard);
    connect(bImp, &QPushButton::clicked, this, &MainWindow::importEncryptedDialog);
    auto *bInfo = makeButton(QStringLiteral("仓库信息…"), "miniTool", QString(), vaultCard);
    connect(bInfo, &QPushButton::clicked, this, &MainWindow::showVaultInfo);
    auto *bCopy = makeButton(QStringLiteral("复制仓库副本…"), "miniTool", QString(), vaultCard);
    connect(bCopy, &QPushButton::clicked, this, &MainWindow::copyVaultDialog);
    auto *bDir = makeButton(QStringLiteral("打开所在文件夹"), "miniTool", QString(), vaultCard);
    connect(bDir, &QPushButton::clicked, this, [this]() {
        QDesktopServices::openUrl(QUrl::fromLocalFile(QFileInfo(m_paths.vaultPath).absolutePath()));
    });
    vRow->addWidget(bExp);
    vRow->addWidget(bImp);
    vRow->addWidget(bInfo);
    vRow->addWidget(bCopy);
    vRow->addWidget(bDir);
    vRow->addStretch(1);
    vl->addLayout(vRow);
    v->addWidget(vaultCard);

    // 关于
    auto *about = new QLabel(QStringLiteral("记事本 %1（C++/Qt5 原生版）· %2 · 单文件 AES-128 + HMAC-SHA256 加密仓库，与 Python 版数据格式完全兼容")
                                 .arg(QLatin1String(AppVersion::kVersion), AppVersion::fullLine()), inner);
    about->setObjectName("ovDate");
    v->addWidget(about);
    v->addStretch(1);

    scroll->setWidget(inner);
    auto *pl = new QVBoxLayout(page);
    pl->setContentsMargins(0, 0, 0, 0);
    pl->addWidget(scroll);
    return page;
}

// ============================================================ 主题 / 字体 / 配置

void MainWindow::loadUiConfig()
{
    QFile f(QDir(m_paths.workDir).filePath(QStringLiteral("界面配置.json")));
    if (f.open(QIODevice::ReadOnly)) {
        QJsonDocument doc = QJsonDocument::fromJson(f.readAll());
        if (doc.isObject()) {
            QJsonObject o = doc.object();
            QString t = o.value("theme").toString();
            if (Theme::exists(t))
                m_themeKey = t;
            const int ver = o.value("ui_version").toInt(1);
            int fs = o.value("font_size").toInt(13);
            if (ver < 2) {
                // 旧版（Python / 早期 C++）整体偏大 3px：迁移到新的紧凑基准
                fs = (fs < 12) ? 13 : qBound(12, fs - 3, 20);
                m_uiVersion = 2;
                m_uiConfigDirty = true;
            } else {
                m_uiVersion = ver;
            }
            m_fontSize = qBound(11, fs, 20);
            const int sw = o.value("sidebar_width").toInt(-1);
            if (sw >= 180 && sw <= 720) {
                m_sidebarWidth = sw;
                m_sidebarUserResized = true;
            }
            m_sidebarCollapsed = o.value("sidebar_collapsed").toBool();
        }
    }
}

void MainWindow::saveUiConfig()
{
    const QString path = QDir(m_paths.workDir).filePath(QStringLiteral("界面配置.json"));
    // 合并写入：保留 Python 版写入的 font_family 等未知字段
    QJsonObject o;
    {
        QFile in(path);
        if (in.open(QIODevice::ReadOnly)) {
            QJsonDocument doc = QJsonDocument::fromJson(in.readAll());
            if (doc.isObject())
                o = doc.object();
        }
    }
    o.insert("theme", m_themeKey);
    o.insert("font_size", m_fontSize);
    o.insert("ui_version", 2);
    o.insert("sidebar_width", m_sidebarWidth);
    o.insert("sidebar_user_resized", m_sidebarUserResized);
    o.insert("sidebar_collapsed", m_sidebarCollapsed);
    QSaveFile out(path);
    out.setDirectWriteFallback(true);
    if (out.open(QIODevice::WriteOnly)) {
        out.write(QJsonDocument(o).toJson(QJsonDocument::Indented));
        out.commit();
    }
}

void MainWindow::applyTheme(const QString &key, bool persist)
{
    if (!Theme::exists(key))
        return;
    m_themeKey = key;
    // 启动时先 applyTheme 再 applyFontSize：两者都会整份重建 QSS 并对全窗口重刷，
    // 实测各 ~90-150ms。这里记住上次生效的组合，参数没变就不再重复设置样式表。
    if (m_appliedStyleKey != key || m_appliedStyleFont != m_fontSize) {
        qApp->setStyleSheet(Theme::buildStyle(key, m_fontSize));
        m_appliedStyleKey = key;
        m_appliedStyleFont = m_fontSize;
    }
    if (m_themeCombo) {
        m_themeCombo->setProperty("loading", true);
        int idx = m_themeCombo->findData(key);
        if (idx >= 0) m_themeCombo->setCurrentIndex(idx);
        m_themeCombo->setProperty("loading", false);
    }
    if (persist) {
        saveUiConfig();
        if (m_vaultTimer && !m_vaultTimer->isActive())
            m_vaultTimer->start();
    }
    // 只有真的换了主题配色才需要重绘日期盘（QSS 由全局样式表驱动，无需逐按钮改属性）
    if (m_calendar && m_appliedCalendarTheme != key) {
        m_calendar->setSelectedDate(m_calendar->selectedDate());
        m_appliedCalendarTheme = key;
    }
}

void MainWindow::applyFontSize(int size, bool persist)
{
    m_fontSize = qBound(11, size, 20);
    // 以基准字号统一缩放整套样式，保持标题/正文/辅助文字的字号层次
    if (m_appliedStyleKey != m_themeKey || m_appliedStyleFont != m_fontSize) {
        qApp->setStyleSheet(Theme::buildStyle(m_themeKey, m_fontSize));
        m_appliedStyleKey = m_themeKey;
        m_appliedStyleFont = m_fontSize;
    }
    if (m_fontCombo) {
        m_fontCombo->setProperty("loading", true);
        int idx = m_fontCombo->findData(m_fontSize);
        if (idx >= 0) m_fontCombo->setCurrentIndex(idx);
        m_fontCombo->setProperty("loading", false);
    }
    if (persist) {
        saveUiConfig();
        if (m_vaultTimer && !m_vaultTimer->isActive())
            m_vaultTimer->start();
    }
}

void MainWindow::resizeEvent(QResizeEvent *event)
{
    QMainWindow::resizeEvent(event);
    applyResponsiveLayout();
}

bool MainWindow::eventFilter(QObject *obj, QEvent *ev)
{
    if (m_sideSplitter && obj->parent() == m_sideSplitter) {
        if (ev->type() == QEvent::MouseButtonPress
            && static_cast<QMouseEvent *>(ev)->button() == Qt::LeftButton) {
            m_splitterDragging = true;
        } else if (ev->type() == QEvent::MouseButtonRelease) {
            m_splitterDragging = false;
            QWidget *active = (m_module == QLatin1String("diary")) ? m_diarySidebar : m_docSidebar;
            if (active && active->isVisible()) {
                const int w = active->width();
                if (w >= 180 && w <= 720 && qAbs(w - m_sidebarWidth) > 2) {
                    m_sidebarWidth = w;
                    m_sidebarUserResized = true;
                    saveUiConfig();
                }
            }
        }
    }
    if (m_brushActive && m_editor) {
        // QTextEdit 的鼠标事件实际发往 viewport()，必须监听 viewport 才能收到释放事件
        if (obj == m_editor->viewport()) {
            if (ev->type() == QEvent::MouseButtonRelease
                && static_cast<QMouseEvent *>(ev)->button() == Qt::LeftButton) {
                // 延后到 Qt 完成选区更新后再应用格式
                QTimer::singleShot(0, this, [this]() { applyFormatBrush(); });
                return false;
            }
            if (ev->type() == QEvent::KeyPress && static_cast<QKeyEvent *>(ev)->key() == Qt::Key_Escape) {
                cancelFormatBrush();
                return true;
            }
        } else if (obj == m_editor && ev->type() == QEvent::KeyPress
                   && static_cast<QKeyEvent *>(ev)->key() == Qt::Key_Escape) {
            cancelFormatBrush();
            return true;
        }
    }
    return QMainWindow::eventFilter(obj, ev);
}

void MainWindow::applyResponsiveLayout()
{
    const int w = width();
    const int tier = w < 1020 ? 0 : (w < 1320 ? 1 : (w < 1700 ? 2 : 3));
    if (tier == m_layoutTier)
        return;
    m_layoutTier = tier;
    static const int kSide[] = {238, 254, 272, 300};
    static const int kNav[] = {54, 58, 62, 68};
    if (!m_sidebarUserResized)
        m_sidebarWidth = kSide[tier];
    m_navWidth = kNav[tier];
    if (m_navBar)
        m_navBar->setFixedWidth(m_navWidth);
    applySidebarWidth();
}

void MainWindow::applySidebarWidth()
{
    if (!m_sideSplitter || m_sidebarCollapsed || m_sideSplitter->width() <= 0)
        return;
    int activeIdx = -1;
    for (int i = 0; i < m_sideSplitter->count(); ++i) {
        QWidget *wd = m_sideSplitter->widget(i);
        if ((wd == m_diarySidebar || wd == m_docSidebar) && wd->isVisible()) {
            activeIdx = i;
            break;
        }
    }
    if (activeIdx < 0)
        return;
    const int total = m_sideSplitter->width();
    const int handles = m_sideSplitter->handleWidth() * (m_sideSplitter->count() - 1);
    const int w = qBound(180, m_sidebarWidth, qMax(180, total - handles - 240));
    QList<int> sizes;
    int rightIdx = -1;
    for (int i = 0; i < m_sideSplitter->count(); ++i) {
        QWidget *wd = m_sideSplitter->widget(i);
        if (wd == m_diarySidebar || wd == m_docSidebar) {
            sizes << (i == activeIdx ? w : 0);
        } else {
            rightIdx = i;
            sizes << 0;
        }
    }
    if (rightIdx >= 0)
        sizes[rightIdx] = qMax(240, total - handles - w);
    m_applyingSidebarWidth = true;
    m_sideSplitter->setSizes(sizes);
    m_applyingSidebarWidth = false;
}

void MainWindow::onSidebarSplitterMoved(int, int)
{
    if (!m_sideSplitter || m_sidebarCollapsed || m_applyingSidebarWidth || !m_splitterDragging)
        return;
    QWidget *active = (m_module == QLatin1String("diary")) ? m_diarySidebar : m_docSidebar;
    if (!active || !active->isVisible())
        return;
    const int w = active->width();
    if (w >= 180 && w <= 720 && qAbs(w - m_sidebarWidth) > 2) {
        m_sidebarWidth = w;
        m_sidebarUserResized = true;
        saveUiConfig();
    }
}

void MainWindow::toggleSidebarCollapsed(bool collapsed, bool persist)
{
    m_sidebarCollapsed = collapsed;
    const bool inEditor = (m_module == QLatin1String("diary") || m_module == QLatin1String("doc"));
    if (m_diarySidebar)
        m_diarySidebar->setVisible(!collapsed && inEditor && m_module == QLatin1String("diary"));
    if (m_docSidebar)
        m_docSidebar->setVisible(!collapsed && inEditor && m_module == QLatin1String("doc"));
    if (m_sideExpandBtn)
        m_sideExpandBtn->setVisible(collapsed && inEditor);
    if (!collapsed)
        applySidebarWidth();
    if (persist)
        saveUiConfig();
}

// ============================================================ 导航

void MainWindow::updateNavButtons()
{
    QString mod = m_module;
    if (mod == QLatin1String("doc") || mod == QLatin1String("diary"))
        mod = m_module;
    for (QPushButton *b : m_navButtons) {
        if (b->property("module").toString() == mod)
            b->setChecked(true);
    }
}

void MainWindow::goModule(const QString &module)
{
    QString mod = module;
    if (mod == QLatin1String("home") || mod == QLatin1String("settings")
        || mod == QLatin1String("search") || mod == QLatin1String("doc") || mod == QLatin1String("diary")) {
        // ok
    } else {
        mod = QStringLiteral("home");
    }
    // 离开编辑器前先落盘当前内容
    if (m_module == QLatin1String("diary") || m_module == QLatin1String("doc")) {
        if (!m_loading)
            flushSave();
    }
    QString prev = m_module;
    m_module = mod;
    updateNavButtons();

    if (mod == QLatin1String("home")) {
        m_stack->setCurrentIndex(0);
        refreshStats();
        refreshHomeDate();
    } else if (mod == QLatin1String("diary")) {
        m_stack->setCurrentIndex(1);
        toggleSidebarCollapsed(m_sidebarCollapsed, false);
        m_metaRow->show();
        // 重复切回日记页（例如从首页点「查看全部」）时目录树与日历标记并未变化，
        // 原实现每次 rebuildTree + 全量日期解析要 ~110ms；已就绪就跳过。
        if (prev != mod || !m_diaryTreeReady) {
            rebuildTree(true);
        }
        refreshCalendarMarks();
        TreeNode *node = m_diary->get(m_currentDiaryId);
        if (!node || node->kind != QLatin1String("diary")) {
            // 选最近的日记；没有则选今天
            QString pick;
            QVector<TreeNode *> all = m_diary->allDescendants(m_diary->root);
            for (TreeNode *n : all) {
                if (n->kind == QLatin1String("diary") && (pick.isEmpty() || n->name > pick))
                    pick = n->name;
            }
            node = nullptr;
            if (!pick.isEmpty()) {
                for (TreeNode *n : all) {
                    if (n->kind == QLatin1String("diary") && n->name == pick) { node = n; break; }
                }
            }
            if (node)
                openNodeById(true, node->id);
            else
                newDiaryForDate(QDate::currentDate(), true);
        } else {
            openNodeById(true, node->id);
        }
    } else if (mod == QLatin1String("doc")) {
        m_stack->setCurrentIndex(1);
        toggleSidebarCollapsed(m_sidebarCollapsed, false);
        m_metaRow->hide();
        if (prev != mod || !m_docTreeReady) {
            rebuildTree(false);
        }
        TreeNode *node = m_doc->get(m_currentDocId);
        if (node && node->kind == QLatin1String("doc")) {
            openNodeById(false, node->id);
        } else {
            // 选第一个文档；没有则新建
            TreeNode *pick = nullptr;
            for (TreeNode *n : m_doc->allDescendants(m_doc->root)) {
                if (n->kind == QLatin1String("doc")) { pick = n; break; }
            }
            if (pick)
                openNodeById(false, pick->id);
            else
                clearEditor();
        }
    } else if (mod == QLatin1String("search")) {
        ensureSearchPage();
        m_stack->setCurrentIndex(2);
        if (m_searchEdit) {
            m_searchEdit->setFocus();
            m_searchEdit->selectAll();
        }
    } else if (mod == QLatin1String("settings")) {
        ensureSettingsPage();
        m_stack->setCurrentIndex(3);
        if (m_setAccount) {
            m_setAccount->setText(QStringLiteral("用户名：%1　　密保问题：%2　　"
                                                 "账号与仓库的解锁密码相同（登录密码即加密密钥）")
                                      .arg(m_account.value("username").toString(),
                                           m_account.value("question").toString()));
        }
        if (m_setVault) {
            VaultInfo vi = Vault::info(m_paths.vaultPath);
            int backups = Vault::listBackups(m_paths.vaultPath).size();
            m_setVault->setText(QStringLiteral("位置：%1\n体积：%2　　修改时间：%3　　自动备份：%4 份（关闭窗口时备份一次，保留最近 3 份，位于同级 Backup 目录）\n"
                                               "加密：PBKDF2-HMAC-SHA256（20 万次）派生密钥 + AES-128-CBC + HMAC-SHA256")
                                    .arg(QDir::toNativeSeparators(vi.path), vi.sizeText, vi.mtimeText).arg(backups));
        }
        if (m_themeCombo) {
            m_themeCombo->setProperty("loading", true);
            int idx = m_themeCombo->findData(m_themeKey);
            if (idx >= 0) m_themeCombo->setCurrentIndex(idx);
            m_themeCombo->setProperty("loading", false);
        }
        if (m_fontCombo) {
            m_fontCombo->setProperty("loading", true);
            int idx = m_fontCombo->findData(m_fontSize);
            if (idx >= 0) m_fontCombo->setCurrentIndex(idx);
            m_fontCombo->setProperty("loading", false);
        }
    }
    if (prev != mod)
        m_editingNode = m_editingNode && (mod == QLatin1String("diary") || mod == QLatin1String("doc"));
    if (m_titleBar) {
        QString name = AppVersion::title();
        if (mod == QLatin1String("diary")) name += QStringLiteral(" - 日记");
        else if (mod == QLatin1String("doc")) name += QStringLiteral(" - 文档");
        else if (mod == QLatin1String("home")) name += QStringLiteral(" - 首页");
        else if (mod == QLatin1String("search")) name += QStringLiteral(" - 搜索");
        else if (mod == QLatin1String("settings")) name += QStringLiteral(" - 设置");
        m_titleBar->setTitle(name);
    }
}

void MainWindow::refreshHomeDate()
{
    if (!m_homeDate)
        return;
    const QDate d = QDate::currentDate();
    static const char *wd[] = {"星期一", "星期二", "星期三", "星期四", "星期五", "星期六", "星期日"};
    m_homeDate->setText(QStringLiteral("%1年%2月%3日  %4 · 所有日记与文档都加密保存在本地")
                            .arg(d.year()).arg(d.month()).arg(d.day())
                            .arg(QString::fromUtf8(wd[qBound(0, d.dayOfWeek() - 1, 6)])));
}

// ============================================================ 统计

void MainWindow::refreshAllViews()
{
    refreshStats();
    refreshHomeDate();
    refreshCalendarMarks();
    updateNavButtons();
}

void MainWindow::refreshStats()
{
    if (!m_diary || !m_doc)
        return;
    int diaryCount = 0, docCount = 0;
    qint64 words = 0;
    for (const TreeNode &n : m_diary->nodes) {
        if (n.kind == QLatin1String("diary")) {
            ++diaryCount;
            words += n.contentLen;
        }
    }
    for (const TreeNode &n : m_doc->nodes) {
        if (n.kind == QLatin1String("doc")) {
            ++docCount;
            words += n.contentLen;
        }
    }
    if (m_statDiary) m_statDiary->setText(QString::number(diaryCount));
    if (m_statDoc) m_statDoc->setText(QString::number(docCount));
    if (m_statWords) m_statWords->setText(QString::number(words));
    if (m_statVault) {
        QFileInfo vi(m_paths.vaultPath);
        m_statVault->setText(vi.exists() ? Vault::humanSize(vi.size()) : QStringLiteral("—"));
    }
    if (m_homeTitle && m_account.contains("username"))
        m_homeTitle->setText(QStringLiteral("你好，%1").arg(m_account.value("username").toString()));

    // 最近日记（按日期倒序前 8 条）
    if (m_recentList) {
        m_recentList->clear();
        QVector<TreeNode *> list;
        for (TreeNode &n : m_diary->nodes) {
            if (n.kind == QLatin1String("diary"))
                list.append(&n);
        }
        std::sort(list.begin(), list.end(), [](TreeNode *a, TreeNode *b) {
            return a->name > b->name;
        });
        for (int i = 0; i < list.size() && i < 8; ++i) {
            TreeNode *n = list.at(i);
            // 只截取开头部分做摘要：大文档正文可达数 MB，全文 simplified 会在每次回首页时卡顿
            QString content = n->data.value("content").toString().left(160).simplified();
            if (content.size() > 60)
                content = content.left(60) + QStringLiteral("…");
            auto *item = new QListWidgetItem(QStringLiteral("📅 %1　%2").arg(n->name, content), m_recentList);
            item->setData(Qt::UserRole, n->id);
        }
        if (m_recentList->count() == 0) {
            auto *item = new QListWidgetItem(QStringLiteral("还没有日记，点击右上角「写今天的日记」开始记录。"), m_recentList);
            item->setFlags(Qt::NoItemFlags);
        }
    }
}

void MainWindow::refreshCalendarMarks()
{
    if (!m_calendar || !m_diary)
        return;
    QSet<QString> marks;
    marks.reserve(m_diary->nodes.size() / 2);
    for (const TreeNode &n : m_diary->nodes) {
        // 用节点自带的日期缓存（加载/改名时已解析一次），不再每次切页都做几千次 QDate::fromString
        if (n.kind == QLatin1String("diary") && n.dateValid)
            marks.insert(n.name);
    }
    m_calendar->setMarkedDates(marks);
}

void MainWindow::updateWordCount()
{
    if (!m_wordCount || !m_editor)
        return;
    // characterCount 为 O(1) 计数；toPlainText() 每次整篇拷贝，长文输入/选择时会明显卡顿
    QTextDocument *doc = m_editor->document();
    int n = doc ? qMax(0, doc->characterCount() - 1) : 0;
    m_wordCount->setText(QStringLiteral("%1 字").arg(n));
}
