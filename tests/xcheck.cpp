#include <QCoreApplication>
#include <cstdio>
#include "../src/vault.h"
int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    QString dir = QString::fromLocal8Bit(argv[1]);
    QJsonObject payload; QString err;
    bool ok = Vault::load(dir + "/from_py.data", QString::fromUtf8("交叉验证pw"), &payload, &err);
    int tlen = payload.value("text").toString().size();
    fprintf(stderr, "load from_py: ok=%d err=%s app=%s textlen=%d\n", ok, err.toUtf8().constData(),
            payload.value("app").toString().toUtf8().constData(), tlen);
    if (!ok) return 1;
    if (payload.value("app").toString() != QString::fromUtf8("记事本")
        || payload.value("files").toObject().value(QString::fromUtf8("账号.json")).toString() != QString::fromUtf8("中文校验")
        || tlen != 700000) {
        fprintf(stderr, "content mismatch\n");
        return 2;
    }
    QJsonObject out;
    out.insert("python_check", QString::fromUtf8("你好，C++"));
    out.insert("app", QString::fromUtf8("记事本"));
    ok = Vault::save(out, QString::fromUtf8("交叉验证pw"), dir + "/from_cpp.data", &err);
    fprintf(stderr, "save from_cpp: ok=%d err=%s\n", ok, err.toUtf8().constData());
    return ok ? 0 : 3;
}
