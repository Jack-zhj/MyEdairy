#include <QCoreApplication>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <cstdio>
#include "../src/vault.h"
int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    QFile f("py_account.json");
    if (!f.open(QIODevice::ReadOnly)) { fprintf(stderr, "no py_account.json\n"); return 2; }
    QJsonObject acc = QJsonDocument::fromJson(f.readAll()).object();
    int fails = 0;
    auto check = [&](bool ok, const char *msg) { fprintf(stderr, "%s: %s\n", ok ? "ok" : "FAIL", msg); if (!ok) ++fails; };
    check(acc.value("username").toString() == QString::fromUtf8("老用户"), "username 中文一致");
    check(Account::verifyPassword(acc, QString::fromUtf8("我的密码 Pass!2026")), "C++ 校验 Python 生成的密码哈希");
    check(!Account::verifyPassword(acc, QString::fromUtf8("我的密码 Pass!2027")), "错误密码被拒绝");
    check(Account::verifyAnswer(acc, QString::fromUtf8("  光明   小学 ")), "C++ 校验 Python 生成的密保（归一化空白）");
    check(Account::verifyAnswer(acc, QString::fromUtf8("光明 小学")), "归一化后等价的密保答案通过");
    check(!Account::verifyAnswer(acc, QString::fromUtf8("光明 中学")), "错误密保答案被拒绝");
    QJsonObject cppAcc = Account::make(QString::fromUtf8("cpp用户"), "CppPass@456", QString::fromUtf8("我的第一所学校"), QString::fromUtf8("  测试   答案 "));
    QFile o("cpp_account.json");
    o.open(QIODevice::WriteOnly);
    o.write(QJsonDocument(cppAcc).toJson(QJsonDocument::Indented));
    o.close();
    fprintf(stderr, fails == 0 ? "=== ACCT XCHECK PASSED ===\n" : "=== ACCT XCHECK FAILED ===\n");
    return fails == 0 ? 0 : 1;
}
