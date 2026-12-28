#ifndef NOTEPAD_MAINWINDOW_H
#define NOTEPAD_MAINWINDOW_H

#include <QJsonObject>
#include <QList>
#include <QMainWindow>
#include <QPointer>
#include <QSharedPointer>
#include <QString>
#include <QTextCharFormat>

class QComboBox;
class QObject;
class QThread;
class QLabel;
class QLineEdit;
class QListWidget;
class QMenu;
class QPushButton;
class QSplitter;
class QStackedWidget;
class QSystemTrayIcon;
class QTimer;
class QTreeWidget;
class QTreeWidgetItem;
class QVBoxLayout;
class CalendarPanel;
class KeywordHighlightDelegate;
class NodeTreeWidget;
class RichTextEdit;
class TitleBar;
class TreeStore;
struct TreeNode;
class QTextCharFormat;
class QResizeEvent;

struct AppPaths {
    QString appDir;      // 程序所在目录（Config.ini、Data、Skins）
    QString dataDir;     // 加密仓库目录（appDir/Data）
    QString workDir;     // 运行时明文工作目录（安装目录之外，退出时清除）
    QString iniPath;     // Config.ini
    QString vaultPath;   // 当前加密仓库 .data
};

// 表格属性（宽度 / 高度 / 边框磅值与样式 / 内边距），单位：宽度百分比或 px、行高 px、边框 pt
struct TableStyleProps {
    bool percentWidth = true;
    double widthValue = 100;      // 百分比 % 或固定像素 px
    double borderPt = 1.0;        // 边框磅值（pt），0 = 无边框
    QString borderColor = QStringLiteral("#808080");
    int borderStyle = 3;          // QTextFrameFormat::BorderStyle
    double cellPaddingPx = 4;     // 单元格内边距 px
    double minRowHeightPx = 0;    // 行高 px，0 = 自动
    bool fixedRowHeight = false;  // true = 固定行高，false = 最小行高
};

class MainWindow;

// 主窗口生命周期令牌：后台线程通过它安全判断窗口是否已销毁，
// 避免窗口析构后仍回调已释放的 MainWindow（退出/切换时的崩溃源）
struct MainWindowLife {
    MainWindow *win = nullptr;
    bool alive = true;
};

class MainWindow : public QMainWindow {
    Q_OBJECT
public:
    MainWindow(const AppPaths &paths, const QJsonObject &account,
               const QString &password, QWidget *parent = nullptr);
    ~MainWindow() override;

    // 退出前：保存当前内容 → 加密写回仓库 → 清除明文
    void shutdown();

protected:
    void closeEvent(QCloseEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    bool eventFilter(QObject *obj, QEvent *ev) override;

private:
    // ---------------- 界面构建
    void buildUi();
    void applyResponsiveLayout();
    void buildMenuBar(QVBoxLayout *rootLay);
    QWidget *buildHomePage();
    QWidget *buildEditorWorkspace();
    QWidget *buildSearchPage();
    QWidget *buildSettingsPage();
    // 搜索页 / 设置页首次进入时再构建：启动时不必为不可见页面创建控件并参与 QSS polish，
    // 实测可省约 60~70ms
    void ensureSearchPage();
    void ensureSettingsPage();
    QWidget *buildDiarySidebar();
    QWidget *buildDocSidebar();
    QWidget *buildFormatBar(QWidget *parent);
    QWidget *buildEditorHeader(QWidget *parent);

    // ---------------- 主题与配置
    void loadUiConfig();
    void saveUiConfig();
    void applyTheme(const QString &key, bool persist = true);
    void applyFontSize(int size, bool persist = true);

    // ---------------- 数据与保存
    void loadStores();
    void scheduleSave();
    void onEditorModified();
    void onMetaModified();
    void saveCurrentNode();
    void saveCurrentNodeForPreview();
    bool flushSave();
    bool commitVault(QString *message = nullptr, bool clearPlain = false);
    bool commitVaultSync(QString *message = nullptr, bool clearPlain = false);
    void onVaultWritten(bool ok, const QString &err, bool clearPlain, bool backupAfter);
    void showLoadMask(const QString &text);
    void hideLoadMask();
    void showTransientHint(const QString &text);
    void refreshAllViews();
    void refreshStats();
    void refreshCalendarMarks();
    void updateEditorHeader();
    void updateWordCount();
    void refreshHomeDate();
    void optimizeStoredData();          // 启动整理：压缩超大 HTML、外置超大内嵌附件（兼容旧数据）

    // ---------------- 导航
    void goModule(const QString &module);
    void updateNavButtons();
    void gotoAdjacentDay(int delta);
    void toggleFocusFullscreen();
    void lockToTray();
    void quitApp();
    void expandActiveTree(bool expand);
    void refreshCurrentView();
    void applySidebarWidth();
    void toggleSidebarCollapsed(bool collapsed = true, bool persist = true);
    void onSidebarSplitterMoved(int pos, int index);

    // ---------------- 树
    void rebuildTree(bool diary);
    void fillTreeItem(QTreeWidgetItem *parentItem, TreeStore *store, const QString &parentId,
                      bool diary, const QString &selectedId, const QString &expandedFilter = QString());
    void openNodeById(bool diary, const QString &nodeId);
    void onTreeClicked(bool diary, QTreeWidgetItem *item);
    QMenu *buildTreeMenu(bool diary, const QPoint &pos);
    void showTreeMenu(bool diary, const QPoint &pos);
    void handleTreeDrop(bool diary, const QStringList &nodeIds, const QString &targetId);
    QString pickDirectoryDialog(bool diary, const QString &excludeId);
    void newDiaryForDate(const QDate &date, bool openIt);
    void newDiaryAction();
    void newDocAction(bool folder);
    void createChildNode(bool diary, const QString &parentId, const QString &kind);
    void selectTreeNode(bool diary, const QString &nodeId);
    void renameNode(bool diary, const QString &nodeId);
    void deleteNode(bool diary, const QString &nodeId);
    void moveNodeDialog(bool diary, const QString &nodeId);
    void exportNodeDialog(bool diary, const QString &nodeId);
    void exportFolderTreeDialog();
    void exportFolderDialog(bool diary, const QString &nodeId);
    void exportFolderTree(bool diary, const QString &nodeId, const QString &outRootDir);
    void exportCurrentDocImages();
    void cleanOrphanImages();
    void cleanEmbeddedFiles();

    // ---------------- 编辑器
    void openNode(bool diary, TreeNode *node);
    void clearEditor();
    void setEditorReadonly(bool readonly, bool preview);
    void togglePreview();
    void enterMarkdownPreview();
    void leaveMarkdownPreview();
    void applyCharFormat(const QTextCharFormat &fmt);
    void formatBold();
    void formatItalic();
    void formatUnderline();
    void chooseTextColor();
    void chooseBgColor();
    void clearFormat();
    void applyFontSizeToSelection(int px);
    void insertImageDialog();
    void insertTableDialog();
    void tablePropertiesDialog();
    bool applyTableStyle(const TableStyleProps &props);
    void insertCodeBlockAction();
    void insertMarkdownTemplate();
    void decorateSelectionAsMarkdownCode();
    void insertAtCursor(const QString &plain, const QString &html = QString());
    void updateFormatButtons();
    void toggleFormatBrush(bool sticky = false);
    void pickFormatBrush();
    void applyFormatBrush();
    void cancelFormatBrush();
    bool applyMarkdownInline(const QString &prefix, const QString &suffix);
    void toggleMarkdownMode();
    void pasteImageFromClipboard();
    void printCurrentDocument();

    // ---------------- 搜索
    void doSearch();
    void onSearchChunk();
    void addSearchResult(bool diary, TreeNode *node, int startPos, int len,
                         const QString &snippet = QString());
    void applySearchHighlight();
    void highlightTreeKeyword(bool diary, const QString &kw);
    void highlightEditorKeyword(const QString &kw, int preferredPos = -1);
    void clearEditorHighlight();

    // ---------------- 导入导出与仓库
    QString prepareImportTarget(bool diary, const QString &targetId, bool *targetIsFile = nullptr);
    QString ensureImportSubLayer(bool diary, const QString &parentId, const QString &preferredName);
    void importFilesDialog();
    void importFilesDialog(bool diary, const QString &targetId);
    void importFolderDialog();
    void importFolderDialog(bool diary, const QString &targetId);
    void exportCurrentDocDialog();
    void exportNodeToFile(bool diary, const QString &nodeId, const QString &fmt,
                          const QString &savePath = QString());
    void exportEncryptedDialog();
    void importEncryptedDialog();
    void showVaultInfo();
    void changePasswordDialog();
    void showAccountDialog();
    void copyVaultDialog();

    // ---------------- 工具
    TreeStore *storeFor(bool diary) const;
    TreeNode *currentNode() const;
    bool activeIsDiary() const { return m_module != QStringLiteral("doc"); }
    const TreeStore *activeStore() const;
    QString plainTextOf(const QJsonObject &data) const;
    QString safeFileName(const QString &name) const;
    void message(const QString &title, const QString &text);
    bool confirm(const QString &title, const QString &text);

    // ---------------- 成员
    AppPaths m_paths;
    QJsonObject m_account;
    QString m_password;

    QString m_module = QStringLiteral("home");   // home / diary / doc / search / settings
    QString m_themeKey = QStringLiteral("classic");
    int m_fontSize = 13;
    // 已生效的样式组合：避免 applyTheme / applyFontSize 对同一套参数重复构建并重刷 QSS
    QString m_appliedStyleKey;
    int m_appliedStyleFont = -1;
    QString m_appliedCalendarTheme;
    int m_uiVersion = 1;             // 界面配置版本（旧版字号迁移用）
    bool m_uiConfigDirty = false;

    TreeStore *m_diary = nullptr;
    TreeStore *m_doc = nullptr;
    QString m_currentDiaryId;
    QString m_currentDocId;
    QString m_editNodeId;            // 编辑器当前承载内容的节点
    bool m_editNodeIsDiary = true;

    bool m_loading = false;
    bool m_mdMode = false;       // 当前节点是 Markdown 源码
    bool m_previewing = false;   // 预览态（只读）
    bool m_shutdownDone = false;
    bool m_focusFs = false;      // 专注全屏（隐藏标题栏/菜单/导航/侧栏）
    bool m_reallyQuit = false;   // 托盘「退出程序」/ 文件→退出 才真正结束进程
    bool m_editingNode = false;
    bool m_dirty = false;               // 编辑器/title/标签是否确有未保存修改
    bool m_contentDirty = false;        // 仅正文发生修改时才重新序列化 toHtml/toPlainText
    int m_pendingBold = -1, m_pendingItalic = -1, m_pendingUnderline = -1;

    QTimer *m_saveTimer = nullptr;
    QTimer *m_vaultTimer = nullptr;
    // 目录树是否已与当前数据同步：goModule 重复进入同一模块时跳过 rebuildTree
    bool m_diaryTreeReady = false;
    bool m_docTreeReady = false;
    QTimer *m_hintTimer = nullptr;
    QTimer *m_fmtTimer = nullptr;   // 格式按钮状态节流刷新，避免拖选时每像素刷新
    QTimer *m_wordTimer = nullptr;  // 字数/状态栏节流刷新，避免每次按键重排
    QTimer *m_filterTimer = nullptr; // 侧栏筛选防抖，避免输入每个字符都整树重建
    bool m_filterTimerDiary = true;

    // 异步加密写回：避免 PBKDF2 阻塞 UI 线程导致点击迟钝
    QPointer<QThread> m_vaultThread;
    QObject *m_vaultWorker = nullptr;
    bool m_vaultBusy = false;
    bool m_vaultPending = false;
    bool m_vaultClearPending = false;
    bool m_backupAfterVault = false;   // 关闭窗口：本次加密写回完成后生成一份备份（仅保留最近 3 份）
    bool m_vaultLastOk = true;
    QString m_vaultLastError;
    QSharedPointer<MainWindowLife> m_life;

    // 外框
    TitleBar *m_titleBar = nullptr;
    QWidget *m_menuBar = nullptr;
    QWidget *m_navBar = nullptr;
    QStackedWidget *m_stack = nullptr;
    // 延迟构建的页面（首次进入对应模块时创建）
    QWidget *m_searchPage = nullptr;
    QWidget *m_settingsPage = nullptr;
    QList<QWidget *> m_fsHidden;
    QVector<QPushButton *> m_navButtons;
    QVector<QPushButton *> m_menuButtons;

    // 首页
    QLabel *m_homeTitle = nullptr;
    QLabel *m_homeDate = nullptr;
    QLabel *m_statDiary = nullptr;
    QLabel *m_statDoc = nullptr;
    QLabel *m_statWords = nullptr;
    QLabel *m_statVault = nullptr;
    QListWidget *m_recentList = nullptr;

    // 编辑工作区
    QWidget *m_diarySidebar = nullptr;
    QWidget *m_docSidebar = nullptr;
    QSplitter *m_sideSplitter = nullptr;
    QPushButton *m_sideToggleBtn = nullptr;
    QPushButton *m_sideExpandBtn = nullptr;
    CalendarPanel *m_calendar = nullptr;
    NodeTreeWidget *m_diaryTree = nullptr;
    NodeTreeWidget *m_docTree = nullptr;
    KeywordHighlightDelegate *m_diaryTreeDelegate = nullptr;
    KeywordHighlightDelegate *m_docTreeDelegate = nullptr;
    QLineEdit *m_diaryFilter = nullptr;
    QLineEdit *m_docFilter = nullptr;

    QLabel *m_dateTitle = nullptr;
    QLabel *m_dateWeek = nullptr;
    QLabel *m_saveState = nullptr;
    QLabel *m_wordCount = nullptr;
    QWidget *m_fmtBar = nullptr;
    QPushButton *m_boldBtn = nullptr;
    QPushButton *m_italicBtn = nullptr;
    QPushButton *m_underlineBtn = nullptr;
    QPushButton *m_mdBtn = nullptr;
    QPushButton *m_previewBtn = nullptr;
    QPushButton *m_brushBtn = nullptr;
    QComboBox *m_sizeCombo = nullptr;
    QTextCharFormat m_brushFormat;
    bool m_brushActive = false;
    bool m_brushSticky = false;
    QString m_brushMdPrefix, m_brushMdSuffix;

    QLineEdit *m_titleEdit = nullptr;
    QWidget *m_metaRow = nullptr;
    QComboBox *m_moodCombo = nullptr;
    QLineEdit *m_tagsEdit = nullptr;
    QPushButton *m_prevDayBtn = nullptr;
    QPushButton *m_nextDayBtn = nullptr;
    QPushButton *m_exportBtn = nullptr;
    RichTextEdit *m_editor = nullptr;
    QLabel *m_loadMask = nullptr;      // 大文档加载遮罩（异步刷新提示）

    // 搜索页
    QLineEdit *m_searchEdit = nullptr;
    QComboBox *m_searchScope = nullptr;
    QListWidget *m_searchResults = nullptr;
    KeywordHighlightDelegate *m_searchResultDelegate = nullptr;
    QLabel *m_searchTip = nullptr;
    QTimer *m_searchTimer = nullptr;   // 分块异步搜索，防止大文件全文扫描卡死 UI
    QString m_searchKw;
    int m_searchScopeIdx = 0;
    int m_searchCount = 0;
    qint64 m_searchToken = 0;
    QStringList m_searchQueue;         // "d:<id>" / "c:<id>"
    int m_searchCursor = 0;

    // 设置页
    QLabel *m_setAccount = nullptr;
    QLabel *m_setVault = nullptr;
    QLabel *m_setThemeInfo = nullptr;
    QComboBox *m_themeCombo = nullptr;
    QComboBox *m_fontCombo = nullptr;

    // 响应式尺寸（随窗口宽度调整；用户拖拽后保留自定义宽度）
    int m_sidebarWidth = 272;
    int m_navWidth = 60;
    int m_layoutTier = -1;
    bool m_sidebarUserResized = false;
    bool m_sidebarCollapsed = false;
    bool m_applyingSidebarWidth = false;
    bool m_splitterDragging = false;

    // 检索命中高亮
    QString m_highlightKw;
    int m_highlightPos = -1;

    QSystemTrayIcon *m_tray = nullptr;
};

#endif // NOTEPAD_MAINWINDOW_H
