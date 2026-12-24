#include "authdialog.h"
#include "vault.h"
#include "version.h"

#include <QComboBox>
#include <QDateTime>
#include <QDir>
#include <QEvent>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFrame>
#include <QGuiApplication>
#include <QLayout>
#include <QHBoxLayout>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPushButton>
#include <QScreen>
#include <QSaveFile>
#include <QStackedWidget>
#include <QStyle>
#include <QVBoxLayout>

namespace {

const char *kAuthStyle = R"QSS(
QDialog{background:#eef3fa;}
#authBar{background:#ffffff;border-bottom:1px solid #e3eaf3;}
#authLogo{background:#c0392b;color:#ffffff;border-radius:5px;font-size:13px;font-weight:700;}
#barTitle{font-size:13px;font-weight:600;color:#1b3a52;}
QPushButton#barClose{border:none;background:transparent;color:#7b8a9c;font-size:14px;border-radius:5px;}
QPushButton#barClose:hover{background:#fdecea;color:#c0392b;}
#authBg{background:qlineargradient(x1:0,y1:0,x2:1,y2:1,stop:0 #f2f6fc,stop:0.55 #e4edf8,stop:1 #d8e5f3);}
#card{background:#ffffff;border:1px solid #d9e3ef;border-radius:12px;}
#brand{font-size:20px;font-weight:700;color:#1b3a52;letter-spacing:2px;}
#sub{font-size:12px;color:#7b8a9c;}
#hint{font-size:11px;color:#8494a7;}
#field{font-size:13px;padding:5px 10px;border:1px solid #d5deea;border-radius:7px;
    background:#fbfcfe;color:#243445;min-height:16px;}
#field:focus{border-color:#5a90d6;background:#ffffff;}
#field::placeholder{color:#a5b1c0;}
QPushButton#primary{background:#316ac5;color:#ffffff;border:none;border-radius:7px;
    padding:6px 16px;font-size:14px;font-weight:600;}
QPushButton#primary:hover{background:#2a5cb0;}
QPushButton#primary:pressed{background:#234f9c;}
QPushButton#ghost{background:#f4f8fd;border:1px solid #cfdcec;border-radius:7px;
    padding:5px 12px;font-size:12px;color:#316ac5;}
QPushButton#ghost:hover{background:#e8f1fc;border-color:#9fbde6;}
QPushButton#link{border:none;background:transparent;color:#316ac5;font-size:12px;padding:2px 2px;}
QPushButton#link:hover{color:#1f4b8f;text-decoration:underline;}
#err{color:#c0392b;font-size:11px;min-height:14px;}
#ok{color:#2f8a5b;font-size:11px;min-height:14px;}
#line{color:#e3eaf3;background:#e3eaf3;max-height:1px;border:none;}
#vaultHint{font-size:11px;color:#7d8ea3;background:#f3f7fc;border:1px solid #e0e9f3;
    border-radius:5px;padding:4px 8px;}
QLabel#qBox{color:#3c4a5a;font-size:12px;font-weight:600;background:#f5f8fc;
    border:1px solid #dfe8f2;border-radius:7px;padding:6px 10px;}
QComboBox#field{padding:5px 10px;}
QComboBox QAbstractItemView{background:#ffffff;color:#243445;selection-background-color:#316ac5;
    selection-color:#ffffff;border:1px solid #d5deea;}
)QSS";

QLineEdit *makeField(const QString &placeholder, bool password = false, QWidget *parent = nullptr)
{
    auto *e = new QLineEdit(parent);
    e->setObjectName("field");
    e->setPlaceholderText(placeholder);
    if (password)
        e->setEchoMode(QLineEdit::Password);
    return e;
}

QLabel *makeLabel(const QString &text, const QString &name, QWidget *parent = nullptr)
{
    auto *l = new QLabel(text, parent);
    l->setObjectName(name);
    if (name == "err" || name == "ok" || name == "hint")
        l->setWordWrap(true);
    return l;
}

} // namespace

AuthDialog::AuthDialog(const QString &workDir, const QString &iniPath, const QString &dataDir,
                       const QString &vaultPath, QWidget *parent)
    : QDialog(parent), m_workDir(workDir), m_iniPath(iniPath), m_dataDir(dataDir),
      m_vaultPath(vaultPath)
{
    setWindowFlags(Qt::Dialog | Qt::FramelessWindowHint);
    setWindowTitle(AppVersion::title());
    setStyleSheet(QString::fromUtf8(kAuthStyle));
    // 紧凑布局：自定义窄标题栏 + 内容自适应高度，去掉系统标题栏与多余顶部留白
    setFixedWidth(440);

    auto *outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setSpacing(0);

    auto *bar = new QWidget(this);
    bar->setObjectName("authBar");
    bar->setFixedHeight(36);
    auto *bl = new QHBoxLayout(bar);
    bl->setContentsMargins(12, 0, 8, 0);
    bl->setSpacing(8);
    auto *logo = new QLabel(QStringLiteral("记"), bar);
    logo->setObjectName("authLogo");
    logo->setFixedSize(22, 22);
    logo->setAlignment(Qt::AlignCenter);
    bl->addWidget(logo);
    auto *barTitle = new QLabel(AppVersion::title(), bar);
    barTitle->setObjectName("barTitle");
    bl->addWidget(barTitle);
    bl->addStretch(1);
    auto *barVer = new QLabel(QStringLiteral("更新 %1").arg(QLatin1String(AppVersion::kUpdateDate)), bar);
    barVer->setObjectName("sub");
    bl->addWidget(barVer);
    auto *closeBtn = new QPushButton(QStringLiteral("✕"), bar);
    closeBtn->setObjectName("barClose");
    closeBtn->setFixedSize(28, 28);
    closeBtn->setCursor(Qt::PointingHandCursor);
    closeBtn->setToolTip(QStringLiteral("关闭"));
    connect(closeBtn, &QPushButton::clicked, this, &QDialog::reject);
    bl->addWidget(closeBtn);
    outer->addWidget(bar);
    bar->installEventFilter(this);

    auto *bg = new QWidget(this);
    bg->setObjectName("authBg");
    outer->addWidget(bg);
    auto *bgLay = new QVBoxLayout(bg);
    bgLay->setContentsMargins(8, 8, 8, 8);

    auto *card = new QWidget(bg);
    card->setObjectName("card");
    bgLay->addWidget(card);
    auto *cardLay = new QVBoxLayout(card);
    cardLay->setContentsMargins(18, 10, 18, 10);
    cardLay->setSpacing(4);

    auto *brand = new QLabel(QStringLiteral("记 事 本"), card);
    brand->setObjectName("brand");
    brand->setAlignment(Qt::AlignCenter);
    cardLay->addWidget(brand);
    auto *sub = new QLabel(QStringLiteral("安全加密 · 日记与文档管理 · %1").arg(QLatin1String(AppVersion::kVersion)), card);
    sub->setObjectName("sub");
    sub->setAlignment(Qt::AlignCenter);
    cardLay->addWidget(sub);

    m_vaultHint = new QLabel(card);
    m_vaultHint->setObjectName("vaultHint");
    m_vaultHint->setWordWrap(true);
    cardLay->addWidget(m_vaultHint);

    m_stack = new QStackedWidget(card);
    m_stack->addWidget(buildLoginPage());
    m_stack->addWidget(buildRegisterPage());
    m_stack->addWidget(buildRecoverPage());
    cardLay->addWidget(m_stack, 1);

    loadLocalAccount();
    updateVaultHint();
    // 首次使用（无账号且无仓库）直接进入注册页
    if (!m_hasAccount && !(QFileInfo::exists(m_vaultPath) && Vault::isVault(m_vaultPath)))
        switchPage(1);
    else
        switchPage(0);
}

void AuthDialog::fitToContent()
{
    if (!m_stack || !m_stack->currentWidget())
        return;
    // 按当前页内容高度 + 固定框架高度自适应，避免切换到较短的登录页后仍留大片空白
    int contentH = -1;
    if (QLayout *cl = m_stack->currentWidget()->layout())
        contentH = cl->sizeHint().height();
    if (contentH < 120)
        contentH = m_stack->currentWidget()->sizeHint().height();
    const int frameH = 36 /* 顶部条 */ + 16 /* 背景边距 */ + 20 /* 卡片边距 */
                       + 28 /* 品牌 */ + 18 /* 副标题 */ + 40 /* 仓库提示 */ + 16 /* 间距 */;
    int h = frameH + qMax(120, contentH);
    if (QScreen *scr = QGuiApplication::primaryScreen())
        h = qMin(h, scr->availableGeometry().height() - 24);
    setFixedHeight(qMax(320, h));
    if (QScreen *scr = QGuiApplication::primaryScreen()) {
        QRect av = scr->availableGeometry();
        move(av.x() + (av.width() - width()) / 2, av.y() + (av.height() - height()) / 2);
    }
}

bool AuthDialog::eventFilter(QObject *obj, QEvent *ev)
{
    if (obj && obj->objectName() == QLatin1String("authBar")) {
        if (ev->type() == QEvent::MouseButtonPress) {
            auto *me = static_cast<QMouseEvent *>(ev);
            if (me->button() == Qt::LeftButton) {
                m_dragPos = me->globalPos() - frameGeometry().topLeft();
                return true;
            }
        } else if (ev->type() == QEvent::MouseMove) {
            auto *me = static_cast<QMouseEvent *>(ev);
            if (me->buttons() & Qt::LeftButton) {
                move(me->globalPos() - m_dragPos);
                return true;
            }
        }
    }
    return QDialog::eventFilter(obj, ev);
}

void AuthDialog::loadLocalAccount()
{
    m_hasAccount = false;
    m_account = QJsonObject();
    QFile f(QDir(m_workDir).filePath("account.json"));
    if (f.open(QIODevice::ReadOnly)) {
        QJsonDocument doc = QJsonDocument::fromJson(f.readAll());
        if (doc.isObject() && !doc.object().isEmpty()) {
            m_account = doc.object();
            m_hasAccount = m_account.value("username").toString().size() > 0;
        }
    }
}

QString AuthDialog::username() const { return m_username; }
QString AuthDialog::password() const { return m_password; }

QString AuthDialog::defaultNewVaultPath() const
{
    QString base = QDir(m_dataDir).filePath(QString::fromUtf8(Vault::kBaseName));
    if (!QFileInfo::exists(base))
        return base;
    return QDir(m_dataDir).filePath(QString("我的记事本_%1.data")
                                        .arg(QDateTime::currentDateTime().toString("yyyyMMdd_HHmmss")));
}

void AuthDialog::setVaultPath(const QString &path)
{
    m_vaultPath = path;
    updateVaultHint();
}

void AuthDialog::updateVaultHint()
{
    if (!m_vaultHint)
        return;
    if (m_vaultPath.isEmpty()) {
        m_vaultHint->setText(QStringLiteral("尚未选择加密仓库：首次登录后将自动创建"));
        return;
    }
    if (m_vaultPath.startsWith("NEW:")) {
        m_vaultHint->setText(QStringLiteral("将创建新仓库：%1").arg(QDir::toNativeSeparators(m_vaultPath.mid(4))));
        return;
    }
    if (QFileInfo::exists(m_vaultPath) && Vault::isVault(m_vaultPath)) {
        VaultInfo info = Vault::info(m_vaultPath);
        m_vaultHint->setText(QStringLiteral("加密仓库：%1  （%2，%3）")
                                 .arg(QDir::toNativeSeparators(m_vaultPath), info.sizeText, info.mtimeText));
    } else if (QFileInfo::exists(m_vaultPath)) {
        m_vaultHint->setText(QStringLiteral("注意：%1 不是有效的加密仓库文件").arg(QDir::toNativeSeparators(m_vaultPath)));
    } else {
        m_vaultHint->setText(QStringLiteral("将创建新仓库：%1").arg(QDir::toNativeSeparators(m_vaultPath)));
    }
}

void AuthDialog::switchPage(int index)
{
    m_stack->setCurrentIndex(index);
    m_stack->currentWidget()->adjustSize();
    if (index == 1 && m_regUser) {
        if (m_hasAccount) {
            // 同一设备已有账号：不重复注册
        }
        m_regUser->setFocus();
    } else if (index == 0 && m_loginPass) {
        if (m_hasAccount) {
            m_loginUser->setText(m_account.value("username").toString());
        } else if (m_loginUser->text().trimmed().isEmpty()) {
            // 升级 / 重装后本地还没有 account.json：用 Config.ini 记住的上次用户名预填，只需输入密码
            QString last = Vault::readIniValue(m_iniPath, QStringLiteral("Vault"), QStringLiteral("last_user"));
            if (!last.isEmpty())
                m_loginUser->setText(last);
        }
        m_loginPass->clear();
        m_loginPass->setFocus();
    }
    fitToContent();
}

void AuthDialog::setPageError(QLabel *label, const QString &msg, bool ok)
{
    if (!label)
        return;
    label->setObjectName(ok ? "ok" : "err");
    label->style()->unpolish(label);
    label->style()->polish(label);
    label->setText(msg);
}

void AuthDialog::showError(const QString &msg)
{
    switchPage(0);
    setPageError(m_loginErr, msg);
}

// ---------------------------------------------------------------- 登录页

QWidget *AuthDialog::buildLoginPage()
{
    auto *page = new QWidget(this);
    auto *v = new QVBoxLayout(page);
    v->setContentsMargins(0, 2, 0, 0);
    v->setSpacing(5);

    m_loginUser = makeField(QStringLiteral("用户名"), false, page);
    m_loginPass = makeField(QStringLiteral("登录密码"), true, page);
    m_loginErr = makeLabel(QString(), "err", page);
    m_loginBtn = new QPushButton(QStringLiteral("登 录"), page);
    m_loginBtn->setObjectName("primary");
    m_loginBtn->setDefault(true);
    m_loginBtn->setCursor(Qt::PointingHandCursor);

    auto *links1 = new QHBoxLayout();
    links1->setSpacing(2);
    auto *forgot = new QPushButton(QStringLiteral("忘记密码？"), page);
    forgot->setObjectName("link");
    forgot->setCursor(Qt::PointingHandCursor);
    links1->addWidget(forgot);
    links1->addStretch(1);
    m_registerLink = new QPushButton(QStringLiteral("注册新账号"), page);
    m_registerLink->setObjectName("link");
    m_registerLink->setCursor(Qt::PointingHandCursor);
    links1->addWidget(m_registerLink);

    auto *sep = new QFrame(page);
    sep->setObjectName("line");
    sep->setFrameShape(QFrame::HLine);

    auto *links2 = new QHBoxLayout();
    links2->setSpacing(4);
    auto *switchBtn = new QPushButton(QStringLiteral("切换仓库…"), page);
    switchBtn->setObjectName("ghost");
    switchBtn->setCursor(Qt::PointingHandCursor);
    auto *newBtn = new QPushButton(QStringLiteral("新建仓库…"), page);
    newBtn->setObjectName("ghost");
    newBtn->setCursor(Qt::PointingHandCursor);
    links2->addWidget(switchBtn);
    links2->addWidget(newBtn);

    v->addWidget(m_loginUser);
    v->addWidget(m_loginPass);
    v->addWidget(m_loginErr);
    v->addWidget(m_loginBtn);
    v->addLayout(links1);
    v->addSpacing(1);
    v->addWidget(sep);
    v->addLayout(links2);
    auto *tip = makeLabel(QStringLiteral("数据全部加密保存在一个 .data 仓库文件中，换设备拷贝该文件即可。"), "hint", page);
    v->addWidget(tip);

    connect(m_loginBtn, &QPushButton::clicked, this, &AuthDialog::onLogin);
    connect(m_loginPass, &QLineEdit::returnPressed, this, &AuthDialog::onLogin);
    connect(forgot, &QPushButton::clicked, this, [this]() {
        if (!m_hasAccount) {
            QMessageBox::information(this, QStringLiteral("提示"), QStringLiteral("尚未创建账号，无法找回密码"));
            return;
        }
        m_recQuestion->setText(m_account.value("question").toString());
        m_recAnswer->clear();
        m_recOld->clear();
        m_recNew->clear();
        m_recNew2->clear();
        m_recErr->clear();
        switchPage(2);
    });
    connect(m_registerLink, &QPushButton::clicked, this, [this]() {
        if (m_hasAccount) {
            QMessageBox::information(this, QStringLiteral("提示"),
                                     QStringLiteral("本机已有账号「%1」。如需新账号，请新建仓库后切换。")
                                         .arg(m_account.value("username").toString()));
            return;
        }
        m_regErr->clear();
        switchPage(1);
    });
    connect(switchBtn, &QPushButton::clicked, this, &AuthDialog::onSwitchVault);
    connect(newBtn, &QPushButton::clicked, this, &AuthDialog::onCreateVault);
    return page;
}

void AuthDialog::onLogin()
{
    QString user = m_loginUser->text().trimmed();
    QString pass = m_loginPass->text();
    if (user.isEmpty()) {
        setPageError(m_loginErr, QStringLiteral("请输入用户名"));
        m_loginUser->setFocus();
        return;
    }
    if (pass.isEmpty()) {
        setPageError(m_loginErr, QStringLiteral("请输入登录密码"));
        m_loginPass->setFocus();
        return;
    }
    if (m_hasAccount) {
        QString stored = m_account.value("username").toString();
        if (user != stored) {
            // 可能是另一个账号的仓库：允许交给主流程去解锁并校验仓库内账号
            if (QFileInfo::exists(m_vaultPath) && Vault::isVault(m_vaultPath)) {
                m_username = user;
                m_password = pass;
                m_newAccount = false;
                accept();
                return;
            }
            setPageError(m_loginErr, QStringLiteral("用户名或密码错误"));
            m_loginPass->selectAll();
            m_loginPass->setFocus();
            return;
        }
        if (!Account::verifyPassword(m_account, pass)) {
            setPageError(m_loginErr, QStringLiteral("密码错误，请重新输入"));
            m_loginPass->selectAll();
            m_loginPass->setFocus();
            return;
        }
        m_username = user;
        m_password = pass;
        m_newAccount = false;
        accept();
        return;
    }
    // 本机没有账号文件：只有当存在加密仓库时，才允许把输入交给主流程去解锁仓库并恢复账号
    if (QFileInfo::exists(m_vaultPath) && Vault::isVault(m_vaultPath)) {
        m_username = user;
        m_password = pass;
        m_newAccount = false;
        accept();
        return;
    }
    setPageError(m_loginErr, QStringLiteral("尚未创建账号，请先注册"));
}

// ---------------------------------------------------------------- 注册页

QWidget *AuthDialog::buildRegisterPage()
{
    auto *page = new QWidget(this);
    auto *v = new QVBoxLayout(page);
    v->setContentsMargins(0, 2, 0, 0);
    v->setSpacing(5);

    m_regUser = makeField(QStringLiteral("用户名"), false, page);
    m_regPass = makeField(QStringLiteral("设置登录密码（至少 6 位）"), true, page);
    m_regPass2 = makeField(QStringLiteral("再次输入密码"), true, page);

    m_regQuestion = new QComboBox(page);
    m_regQuestion->setObjectName("field");
    m_regQuestion->addItems(Account::securityQuestions());
    m_regQuestionCustom = makeField(QStringLiteral("请输入自定义密保问题"), false, page);
    m_regQuestionCustom->hide();
    m_regAnswer = makeField(QStringLiteral("密保答案（用于找回密码）"), false, page);
    m_regErr = makeLabel(QString(), "err", page);

    auto *btn = new QPushButton(QStringLiteral("创建账号并开始使用"), page);
    btn->setObjectName("primary");
    btn->setCursor(Qt::PointingHandCursor);
    auto *back = new QPushButton(QStringLiteral("已有账号？返回登录"), page);
    back->setObjectName("link");
    back->setCursor(Qt::PointingHandCursor);

    v->addWidget(m_regUser);
    v->addWidget(m_regPass);
    v->addWidget(m_regPass2);
    v->addWidget(m_regQuestion);
    v->addWidget(m_regQuestionCustom);
    v->addWidget(m_regAnswer);
    v->addWidget(m_regErr);
    v->addWidget(btn);
    v->addWidget(back, 0, Qt::AlignCenter);
    v->addWidget(makeLabel(QStringLiteral("首次使用：请创建账号并牢记密码与密保答案，二者都只存加盐哈希。"), "hint", page));

    connect(m_regQuestion, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int idx) {
        bool custom = (idx == m_regQuestion->count() - 1);
        m_regQuestionCustom->setVisible(custom);
        if (custom)
            m_regQuestionCustom->setFocus();
    });
    connect(btn, &QPushButton::clicked, this, &AuthDialog::onRegister);
    connect(m_regPass2, &QLineEdit::returnPressed, this, &AuthDialog::onRegister);
    connect(back, &QPushButton::clicked, this, [this]() {
        if (!m_hasAccount && !QFileInfo::exists(m_vaultPath)) {
            setPageError(m_regErr, QStringLiteral("首次使用请先创建账号"));
            return;
        }
        switchPage(0);
    });
    return page;
}

void AuthDialog::onRegister()
{
    if (m_hasAccount) {
        setPageError(m_regErr, QStringLiteral("本机已有账号，请直接登录"));
        return;
    }
    QString user = m_regUser->text().trimmed();
    QString pass = m_regPass->text();
    QString pass2 = m_regPass2->text();
    bool custom = m_regQuestion->currentIndex() == m_regQuestion->count() - 1;
    QString question = custom ? m_regQuestionCustom->text().trimmed() : m_regQuestion->currentText();
    QString answer = m_regAnswer->text();
    if (user.isEmpty()) {
        setPageError(m_regErr, QStringLiteral("请输入用户名"));
        m_regUser->setFocus();
        return;
    }
    if (pass.size() < 6) {
        setPageError(m_regErr, QStringLiteral("密码至少 6 位"));
        m_regPass->setFocus();
        return;
    }
    if (pass != pass2) {
        setPageError(m_regErr, QStringLiteral("两次输入的密码不一致"));
        m_regPass2->selectAll();
        m_regPass2->setFocus();
        return;
    }
    if (question.isEmpty()) {
        setPageError(m_regErr, QStringLiteral("请设置密保问题"));
        m_regQuestion->setFocus();
        return;
    }
    if (answer.trimmed().isEmpty()) {
        setPageError(m_regErr, QStringLiteral("请填写密保答案"));
        m_regAnswer->setFocus();
        return;
    }

    m_account = Account::make(user, pass, question, answer);
    QSaveFile out(QDir(m_workDir).filePath("account.json"));
    out.setDirectWriteFallback(true);
    if (!out.open(QIODevice::WriteOnly)) {
        setPageError(m_regErr, QStringLiteral("无法保存账号：%1").arg(out.errorString()));
        return;
    }
    out.write(QJsonDocument(m_account).toJson(QJsonDocument::Indented));
    if (!out.commit()) {
        setPageError(m_regErr, QStringLiteral("保存账号失败"));
        return;
    }
    m_hasAccount = true;
    m_accountDirty = true;
    m_newAccount = true;
    m_username = user;
    m_password = pass;

    // 仓库：如果当前指向的仓库已存在（属于别的账号），自动新建一个
    if (m_vaultPath.startsWith("NEW:"))
        m_vaultPath = m_vaultPath.mid(4);
    if (m_vaultPath.isEmpty() || QFileInfo::exists(m_vaultPath))
        m_vaultPath = defaultNewVaultPath();
    Vault::writeIniVaultPath(m_iniPath, m_vaultPath, user);
    accept();
}

// ---------------------------------------------------------------- 找回页

QWidget *AuthDialog::buildRecoverPage()
{
    auto *page = new QWidget(this);
    auto *v = new QVBoxLayout(page);
    v->setContentsMargins(0, 2, 0, 0);
    v->setSpacing(5);

    auto *qTip = makeLabel(QStringLiteral("您的密保问题："), "hint", page);
    m_recQuestion = new QLabel(page);
    m_recQuestion->setObjectName("qBox");
    m_recQuestion->setWordWrap(true);
    m_recAnswer = makeField(QStringLiteral("请输入密保答案"), false, page);
    m_recErr = makeLabel(QString(), "err", page);
    auto *sep = new QFrame(page);
    sep->setObjectName("line");
    sep->setFrameShape(QFrame::HLine);
    auto *setTip = makeLabel(QStringLiteral("验证通过后设置新密码（加密仓库需用原密码重新加密）"), "hint", page);
    m_recOld = makeField(QStringLiteral("原密码（已启用加密仓库时必填）"), true, page);
    m_recNew = makeField(QStringLiteral("新密码（至少 6 位）"), true, page);
    m_recNew2 = makeField(QStringLiteral("再次输入新密码"), true, page);
    auto *btn = new QPushButton(QStringLiteral("重置密码"), page);
    btn->setObjectName("primary");
    btn->setCursor(Qt::PointingHandCursor);
    auto *back = new QPushButton(QStringLiteral("返回登录"), page);
    back->setObjectName("link");
    back->setCursor(Qt::PointingHandCursor);

    v->addWidget(qTip);
    v->addWidget(m_recQuestion);
    v->addWidget(m_recAnswer);
    v->addWidget(m_recErr);
    v->addWidget(sep);
    v->addWidget(setTip);
    v->addWidget(m_recOld);
    v->addWidget(m_recNew);
    v->addWidget(m_recNew2);
    v->addWidget(btn);
    v->addWidget(back, 0, Qt::AlignCenter);

    connect(btn, &QPushButton::clicked, this, &AuthDialog::onRecover);
    connect(m_recNew2, &QLineEdit::returnPressed, this, &AuthDialog::onRecover);
    connect(back, &QPushButton::clicked, this, [this]() { switchPage(0); });
    return page;
}

void AuthDialog::onRecoverQuestionChanged()
{
    m_recQuestion->setText(m_account.value("question").toString());
}

void AuthDialog::onRecover()
{
    if (!m_hasAccount) {
        setPageError(m_recErr, QStringLiteral("尚未创建账号"));
        return;
    }
    QString ans = m_recAnswer->text();
    if (ans.trimmed().isEmpty()) {
        setPageError(m_recErr, QStringLiteral("请先回答密保问题"));
        m_recAnswer->setFocus();
        return;
    }
    if (!Account::verifyAnswer(m_account, ans)) {
        setPageError(m_recErr, QStringLiteral("密保答案错误"));
        m_recAnswer->selectAll();
        m_recAnswer->setFocus();
        return;
    }
    QString p1 = m_recNew->text(), p2 = m_recNew2->text();
    if (p1.size() < 6) {
        setPageError(m_recErr, QStringLiteral("新密码至少 6 位"));
        m_recNew->setFocus();
        return;
    }
    if (p1 != p2) {
        setPageError(m_recErr, QStringLiteral("两次输入的新密码不一致"));
        m_recNew2->selectAll();
        m_recNew2->setFocus();
        return;
    }

    bool hasVault = QFileInfo::exists(m_vaultPath) && Vault::isVault(m_vaultPath);
    QString oldPwd = m_recOld->text();
    QJsonObject payload;
    if (hasVault) {
        if (oldPwd.isEmpty()) {
            setPageError(m_recErr, QStringLiteral("请输入原密码：加密仓库需要用原密码重新加密"));
            m_recOld->setFocus();
            return;
        }
        QString err;
        if (!Vault::load(m_vaultPath, oldPwd, &payload, &err)) {
            setPageError(m_recErr, QStringLiteral("原密码错误，无法重新加密仓库"));
            m_recOld->selectAll();
            m_recOld->setFocus();
            return;
        }
    }

    QJsonObject newAcc = Account::make(m_account.value("username").toString(), p1,
                                       m_account.value("question").toString(), ans);
    newAcc.insert("createdAt", m_account.value("createdAt").toDouble());
    // 保存新账号
    {
        QSaveFile out(QDir(m_workDir).filePath("account.json"));
        out.setDirectWriteFallback(true);
        if (!out.open(QIODevice::WriteOnly)) {
            setPageError(m_recErr, QStringLiteral("保存账号失败：%1").arg(out.errorString()));
            return;
        }
        out.write(QJsonDocument(newAcc).toJson(QJsonDocument::Indented));
        if (!out.commit()) {
            setPageError(m_recErr, QStringLiteral("保存账号失败"));
            return;
        }
    }
    if (hasVault) {
        QJsonObject files = payload.value("files").toObject();
        files.insert("account.json", QString::fromUtf8(QJsonDocument(newAcc).toJson(QJsonDocument::Indented)));
        payload.insert("files", files);
        QString err;
        Vault::autoBackup(m_vaultPath, 3);   // 重置密码重加密前保留旧仓库快照
        if (!Vault::save(payload, p1, m_vaultPath, &err)) {
            // 回滚账号文件
            QSaveFile out(QDir(m_workDir).filePath("account.json"));
            if (out.open(QIODevice::WriteOnly)) {
                out.write(QJsonDocument(m_account).toJson(QJsonDocument::Indented));
                out.commit();
            }
            setPageError(m_recErr, QStringLiteral("仓库重新加密失败：%1").arg(err));
            return;
        }
    }
    m_account = newAcc;
    m_accountDirty = true;
    QMessageBox::information(this, QStringLiteral("成功"), QStringLiteral("密码已重置，请用新密码登录。"));
    switchPage(0);
}

// ---------------------------------------------------------------- 仓库选择

void AuthDialog::onSwitchVault()
{
    QString startDir = m_dataDir;
    QString path = QFileDialog::getOpenFileName(this, QStringLiteral("选择加密仓库文件"), startDir,
                                                QStringLiteral("加密仓库 (*.data);;所有文件 (*.*)"));
    if (path.isEmpty())
        return;
    if (!Vault::isVault(path)) {
        QMessageBox::warning(this, QStringLiteral("提示"),
                             QStringLiteral("所选文件不是有效的记事本加密仓库（.data）。"));
        return;
    }
    m_vaultPath = path;
    Vault::writeIniVaultPath(m_iniPath, path, QString());     // 不改动 last_user
    updateVaultHint();
    if (m_hasAccount)
        setPageError(m_loginErr, QStringLiteral("已切换仓库，请输入该仓库对应的账号密码登录"));
    else
        setPageError(m_loginErr, QStringLiteral("请输入该仓库原用户的用户名与密码进行解锁"));
    m_loginPass->clear();
    m_loginPass->setFocus();
}

void AuthDialog::onCreateVault()
{
    QString dir = m_dataDir;
    QString path = QFileDialog::getSaveFileName(this, QStringLiteral("新建加密仓库"),
                                                QDir(dir).filePath(QString::fromUtf8(Vault::kBaseName)),
                                                QStringLiteral("加密仓库 (*.data)"));
    if (path.isEmpty())
        return;
    if (!path.endsWith(".data", Qt::CaseInsensitive))
        path += ".data";
    if (QFileInfo::exists(path)) {
        if (QMessageBox::question(this, QStringLiteral("提示"),
                                  QStringLiteral("该文件已存在，是否覆盖为新的空仓库？\n%1")
                                      .arg(QDir::toNativeSeparators(path)))
            != QMessageBox::Yes)
            return;
        QFile::remove(path);
    }
    m_vaultPath = path;
    Vault::writeIniVaultPath(m_iniPath, path, QString());
    updateVaultHint();
    if (!m_hasAccount) {
        switchPage(1);
    } else {
        // 新仓库将用登录密码加密（文件尚不存在，主流程登录时创建空仓库）
        setPageError(m_loginErr, QStringLiteral("新仓库已就绪：登录后会用该密码加密创建"));
        m_loginPass->clear();
        m_loginPass->setFocus();
    }
}

