#include "authdialog.h"
#include "mainwindow.h"
#include "vault.h"
#include "theme.h"
#include "images.h"

#include <QApplication>
#include <QGuiApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFont>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalServer>
#include <QLocalSocket>
#include <QMessageBox>
#include <QProgressDialog>
#include <QSaveFile>
#include <QSharedMemory>
#include <QStyleFactory>
#include <cstdio>
#include <memory>

namespace {

bool writeFileAtomic(const QString &path, const QByteArray &data)
{
    QSaveFile out(path);
    out.setDirectWriteFallback(true);
    if (!out.open(QIODevice::WriteOnly))
        return false;
    out.write(data);
    return out.commit();
}

bool dirWritable(const QString &dir)
{
    QFile probe(QDir(dir).filePath(QStringLiteral(".__write_test__")));
    if (!probe.open(QIODevice::WriteOnly))
        return false;
    probe.write("");
    probe.close();
    probe.remove();
    return true;
}

QString dataDirOf(const QString &appDir)
{
    if (dirWritable(appDir)) {
        QString d = QDir(appDir).filePath("Data");
        QDir().mkpath(d);
        return d;
    }
    QString base = QDir(qEnvironmentVariable("APPDATA", QDir::homePath())).filePath(QStringLiteral("日记本"));
    QString d = QDir(base).filePath("Data");
    QDir().mkpath(d);
    return d;
}

QString workDirOf()
{
    QString base = qEnvironmentVariable("LOCALAPPDATA");
    if (base.isEmpty())
        base = QDir::tempPath();
    QString w = QDir(base).filePath("MyEdairy/Work");
    QDir().mkpath(w);
    return QDir(w).absolutePath();
}

} // namespace

int main(int argc, char *argv[])
{
    QCoreApplication::setAttribute(Qt::AA_EnableHighDpiScaling, true);
    QCoreApplication::setAttribute(Qt::AA_UseHighDpiPixmaps, true);
#if QT_VERSION >= QT_VERSION_CHECK(5, 14, 0)
    // 125% / 150% 等非整数缩放系统上保留真实比例，而不是取整导致界面忽大忽小
    QGuiApplication::setHighDpiScaleFactorRoundingPolicy(
        Qt::HighDpiScaleFactorRoundingPolicy::PassThrough);
#endif
    QApplication app(argc, argv);
    app.setApplicationName(QStringLiteral("NotepadCpp"));
    app.setStyle(QStyleFactory::create("Fusion"));

    const QString appDir = QCoreApplication::applicationDirPath();
    app.setWindowIcon(QIcon(QDir(appDir).filePath("app.ico")));
    QFont appFont(QStringLiteral("Microsoft YaHei"));
    appFont.setPixelSize(13);
    appFont.setWeight(QFont::Normal);
    app.setFont(appFont);

    const QString dataDir = dataDirOf(appDir);
    const QString workDir = workDirOf();
    const QString iniPath = QDir(appDir).filePath("Config.ini");

    // 允许通过命令行 / .data 文件关联指定仓库
    QString argVault;
    if (app.arguments().size() > 1) {
        QString a = app.arguments().at(1);
        if (QFileInfo(a).isFile() && Vault::isVault(a))
            argVault = QFileInfo(a).absoluteFilePath();
    }

    // ---------------- 单实例（由第一个实例持有共享内存并监听本地套接字）
    const QString kShmKey = QStringLiteral("NotepadCpp_MyEdairy_Single_v3");
    const QString kIpcName = QStringLiteral("NotepadCpp_MyEdairy_IPC_v3");
    QSharedMemory shm(kShmKey);
    if (!shm.create(1)) {
        QLocalSocket sock;
        sock.connectToServer(kIpcName);
        if (sock.waitForConnected(300)) {
            sock.write("SHOW");
            sock.flush();
            sock.waitForBytesWritten(300);
        }
        return 0;
    }
    QLocalServer ipcServer;
    QLocalServer::removeServer(kIpcName);
    ipcServer.listen(kIpcName);

    Images::setBaseDir(workDir);

    // ---------------- 仓库路径
    QString vaultPath = Vault::readIniValue(iniPath, QStringLiteral("Vault"), QStringLiteral("path"));
    if (vaultPath.isEmpty() || !QFileInfo::exists(vaultPath)) {
        if (vaultPath.isEmpty())
            vaultPath = QDir(dataDir).filePath(QString::fromUtf8(Vault::kBaseName));
    }
    if (!argVault.isEmpty()) {
        vaultPath = argVault;
        Vault::writeIniVaultPath(iniPath, vaultPath, QString());
    }

    // ---------------- 登录 / 解锁（失败时回到登录窗口并显示原因）
    QJsonObject account;
    QString password;
    QString vaultPathFinal;
    QJsonObject payload;
    QString lastError;

    // 解锁 / 还原大仓库期间显示进度，避免登录窗口关闭后主界面迟迟不出、用户以为程序卡死
    std::unique_ptr<QProgressDialog> splash;
    auto ensureSplash = [&](const QString &text) {
        if (!splash) {
            splash.reset(new QProgressDialog(text, QString(), 0, 100));
            // 去掉关闭按钮与帮助按钮：解锁/还原期间不允许误关导致状态不明
            splash->setWindowFlags(Qt::Dialog | Qt::CustomizeWindowHint | Qt::WindowTitleHint);
            splash->setWindowTitle(QStringLiteral("记事本"));
            splash->setCancelButton(nullptr);
            splash->setMinimumDuration(0);
            splash->setAutoClose(false);
            splash->setAutoReset(false);
            splash->setWindowModality(Qt::ApplicationModal);
            splash->setMinimumWidth(420);
            splash->setValue(0);
            splash->show();
        } else {
            splash->setLabelText(text);
            splash->setValue(0);
        }
        splash->setValue(1);
        QApplication::processEvents(QEventLoop::ExcludeUserInputEvents);
    };
    auto splashProgress = [&](double p) {
        if (!splash)
            return;
        splash->setValue(qBound(1, int(p * 100.0), 100));
        QApplication::processEvents(QEventLoop::ExcludeUserInputEvents);
    };
    auto closeSplash = [&]() {
        if (splash) {
            splash->close();
            splash.reset();
        }
    };

    for (;;) {
        AuthDialog dlg(workDir, iniPath, dataDir, vaultPath);
        if (!lastError.isEmpty())
            dlg.showError(lastError);
        if (dlg.exec() != QDialog::Accepted)
            return 0;

        vaultPath = dlg.vaultPath();
        password = dlg.password();
        const QString username = dlg.username();
        lastError.clear();

        if (QFileInfo::exists(vaultPath) && !Vault::isVault(vaultPath)) {
            lastError = QStringLiteral("所选路径已存在且不是记事本加密仓库：%1")
                            .arg(QDir::toNativeSeparators(vaultPath));
            continue;
        }
        const bool vaultExists = QFileInfo::exists(vaultPath) && Vault::isVault(vaultPath);

        if (vaultExists) {
            QString err;
            payload = QJsonObject();
            ensureSplash(QStringLiteral("正在解锁加密仓库…"));
            if (!Vault::load(vaultPath, password, &payload, &err, splashProgress)) {
                lastError = QStringLiteral("解锁失败：%1").arg(err);
                closeSplash();
                continue;
            }
            // 用仓库内的账号信息校验本次登录（跨设备 / 切换仓库场景）
            QJsonObject files = payload.value("files").toObject();
            QJsonObject accFromVault;
            QString accText = files.value("account.json").toString();
            if (!accText.isEmpty())
                accFromVault = QJsonDocument::fromJson(accText.toUtf8()).object();
            if (accFromVault.isEmpty()) {
                lastError = QStringLiteral("仓库缺少账号信息，无法验证登录");
                closeSplash();
                continue;
            }
            if (accFromVault.value("username").toString() != username
                || !Account::verifyPassword(accFromVault, password)) {
                lastError = QStringLiteral("用户名或密码错误，请重新输入");
                closeSplash();
                continue;
            }
            account = accFromVault;
            writeFileAtomic(QDir(workDir).filePath("account.json"),
                            QJsonDocument(account).toJson(QJsonDocument::Indented));
            Vault::writeIniVaultPath(iniPath, vaultPath, username);
            vaultPathFinal = vaultPath;
            break;
        }

        // 新建仓库：必须已经在注册页创建了账号
        QJsonObject acc = dlg.account();
        if (acc.isEmpty()) {
            lastError = QStringLiteral("尚未创建账号：请先注册账号后再登录");
            continue;
        }
        QJsonObject files;
        files.insert("account.json", QString::fromUtf8(QJsonDocument(acc).toJson(QJsonDocument::Indented)));
        payload = QJsonObject();
        qint64 now = QDateTime::currentMSecsSinceEpoch();
        payload.insert("app", QStringLiteral("记事本"));
        payload.insert("format", QStringLiteral("vault-1"));
        payload.insert("createdAt", (double)now);
        payload.insert("updatedAt", (double)now);
        payload.insert("files", files);
        QJsonObject dirs;
        dirs.insert("原文件", QJsonObject());
        dirs.insert("图片", QJsonObject());
        payload.insert("dirs", dirs);
        QString err;
        ensureSplash(QStringLiteral("正在创建加密仓库…"));
        if (!Vault::save(payload, password, vaultPath, &err)) {
            lastError = QStringLiteral("创建加密仓库失败：%1").arg(err);
            closeSplash();
            continue;
        }
        account = acc;
        writeFileAtomic(QDir(workDir).filePath("account.json"),
                        QJsonDocument(account).toJson(QJsonDocument::Indented));
        Vault::writeIniVaultPath(iniPath, vaultPath, acc.value("username").toString());
        vaultPathFinal = vaultPath;
        break;
    }

    // ---------------- 还原明文到工作目录（先清理上次残留）
    ensureSplash(QStringLiteral("正在还原数据到工作目录…"));
    for (const QString &name : Vault::dataFiles()) {
        if (name == QLatin1String("account.json"))
            continue;
        QFile::remove(QDir(workDir).filePath(name));
    }
    for (const QString &d : Vault::dataDirs()) {
        QDir dp(QDir(workDir).filePath(d));
        if (dp.exists()) {
            const QFileInfoList list = dp.entryInfoList(QDir::Files);
            for (const QFileInfo &fi : list)
                QFile::remove(fi.absoluteFilePath());
        }
    }
    Vault::restore(payload, workDir, splashProgress);
    writeFileAtomic(QDir(workDir).filePath("account.json"),
                    QJsonDocument(account).toJson(QJsonDocument::Indented));

    AppPaths paths;
    paths.appDir = appDir;
    paths.dataDir = dataDir;
    paths.workDir = workDir;
    paths.iniPath = iniPath;
    paths.vaultPath = vaultPathFinal;

    ensureSplash(QStringLiteral("正在准备界面…"));
    auto *win = new MainWindow(paths, account, password);
    closeSplash();
    win->show();

    QObject::connect(&ipcServer, &QLocalServer::newConnection, [&]() {
        while (QLocalSocket *sock = ipcServer.nextPendingConnection()) {
            sock->waitForReadyRead(100);
            sock->readAll();
            sock->disconnectFromServer();
            sock->deleteLater();
        }
        if (win) {
            if (win->isMinimized())
                win->showNormal();
            else
                win->show();
            win->raise();
            win->activateWindow();
        }
    });

    QObject::connect(&app, &QCoreApplication::aboutToQuit, [&]() {
        if (win)
            win->shutdown();
    });

    int rc = app.exec();
    delete win;
    shm.detach();
    return rc;
}
