#ifndef NOTEPAD_AUTHDIALOG_H
#define NOTEPAD_AUTHDIALOG_H

#include <QDialog>
#include <QJsonObject>
#include <QPoint>
#include <QString>

class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QStackedWidget;

// 登录 / 注册 / 密保找回 三合一窗口。
// 只做账号认证与仓库选择；仓库解锁与数据还原由 main 流程完成。
class AuthDialog : public QDialog {
    Q_OBJECT
public:
    AuthDialog(const QString &workDir, const QString &iniPath, const QString &dataDir,
               const QString &vaultPath, QWidget *parent = nullptr);

    QString username() const;
    QString password() const;
    QString vaultPath() const { return m_vaultPath; }
    bool isNewAccount() const { return m_newAccount; }
    QJsonObject account() const { return m_account; }
    // 需要由外部把 account 写入工作目录（注册 / 跨设备恢复 / 改密后）
    bool accountDirty() const { return m_accountDirty; }
    QString defaultNewVaultPath() const;

    void setVaultPath(const QString &path);
    void showError(const QString &msg);

protected:
    bool eventFilter(QObject *obj, QEvent *ev) override;

private slots:
    void onLogin();
    void onRegister();
    void onRecover();
    void onSwitchVault();
    void onCreateVault();
    void onRecoverQuestionChanged();

private:
    QWidget *buildLoginPage();
    QWidget *buildRegisterPage();
    QWidget *buildRecoverPage();
    void loadLocalAccount();
    void switchPage(int index);
    void setPageError(QLabel *label, const QString &msg, bool ok = false);
    void updateVaultHint();
    void fitToContent();

    QPoint m_dragPos;
    QString m_workDir, m_iniPath, m_dataDir;
    QString m_vaultPath;
    QJsonObject m_account;
    bool m_hasAccount = false;
    bool m_newAccount = false;
    bool m_accountDirty = false;
    QString m_username, m_password;

    QStackedWidget *m_stack = nullptr;
    // 登录页
    QLineEdit *m_loginUser = nullptr;
    QLineEdit *m_loginPass = nullptr;
    QLabel *m_loginErr = nullptr;
    QLabel *m_vaultHint = nullptr;
    QPushButton *m_loginBtn = nullptr;
    QPushButton *m_registerLink = nullptr;   // 无账号时显示「创建账号」
    // 注册页
    QLineEdit *m_regUser = nullptr;
    QLineEdit *m_regPass = nullptr;
    QLineEdit *m_regPass2 = nullptr;
    QComboBox *m_regQuestion = nullptr;
    QLineEdit *m_regQuestionCustom = nullptr;
    QLineEdit *m_regAnswer = nullptr;
    QLabel *m_regErr = nullptr;
    // 找回页
    QLabel *m_recQuestion = nullptr;
    QLineEdit *m_recAnswer = nullptr;
    QLineEdit *m_recOld = nullptr;
    QLineEdit *m_recNew = nullptr;
    QLineEdit *m_recNew2 = nullptr;
    QLabel *m_recErr = nullptr;
};

#endif // NOTEPAD_AUTHDIALOG_H
