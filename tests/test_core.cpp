// 底层模块自检：crypto / vault / treemodel / htmlstore / theme / images / markdown
#include <QCoreApplication>
#include <cstdio>
#include <QDebug>
#include <QDir>
#include <QJsonObject>
#include <QJsonDocument>
#include "../src/crypto.h"
#include "../src/vault.h"
#include "../src/treemodel.h"
#include "../src/htmlstore.h"
#include "../src/theme.h"
#include "../src/images.h"
#include "../src/markdown.h"

static int failures = 0;
#define CHECK(cond, msg) do { if (!(cond)) { ++failures; fprintf(stderr, "FAIL: %s\n", msg); fflush(stderr); } else { fprintf(stderr, "ok: %s\n", msg); fflush(stderr); } } while (0)

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    QDir tmp(QDir::tempPath() + "/NotepadCppTest");
    tmp.removeRecursively();
    QDir().mkpath(tmp.absolutePath());

    // 1. PBKDF2 对照 Python hashlib 向量
    QByteArray dk = Crypto::pbkdf2Sha256("password", "salt", 200000, 32);
    QString dkHex = QString::fromLatin1(dk.toHex());
    CHECK(dkHex == "ca64cfe28ca5559c62fba4afcb19f26889a67d5b135e571bffb087647e01becd",
          "PBKDF2-HMAC-SHA256 对照向量一致");

    // 2. Fernet 自往返
    QByteArray key = Crypto::randomBytes(32);
    QByteArray plain = QByteArray("{\"hello\":\"世界\",\"n\":123}");
    QByteArray tok = Crypto::fernetEncrypt(key, plain);
    QString ferr;
    fprintf(stderr, "hmac=%s\n", Crypto::hmacSha256("key", "The quick brown fox jumps over the lazy dog").toHex().constData());
    {
        QByteArray k16 = QByteArray::fromHex("000102030405060708090a0b0c0d0e0f");
        QByteArray iv = QByteArray::fromHex("00000000000000000000000000000000");
        QByteArray ct = Crypto::aes128CbcEncrypt(k16, iv, QByteArray("hello world"));
        fprintf(stderr, "aesct=%s\n", ct.toHex().constData());
    }
    fprintf(stderr, "tok=%s len=%d\n", tok.left(40).constData(), tok.size());
    QByteArray back = Crypto::fernetDecrypt(key, tok, &ferr);
    fprintf(stderr, "ferr=[%s] backlen=%d plainlen=%d\n", ferr.toUtf8().constData(), back.size(), plain.size());
    CHECK(ferr.isEmpty() && back == plain, "Fernet 加密/解密往返");
    QByteArray wrongKey = key;
    wrongKey[0] = char(wrongKey[0] ^ 1);
    QString ferr2;
    Crypto::fernetDecrypt(wrongKey, tok, &ferr2);
    CHECK(!ferr2.isEmpty(), "Fernet 错误密钥被拒绝");

    // 3. DEDV1 仓库往返（含中文与多段）
    QJsonObject payload;
    payload.insert("app", "记事本");
    payload.insert("format", "vault-1");
    QString big(2500000, QChar('汉'));
    payload.insert("text", big);
    QString vpath = tmp.absoluteFilePath("我的记事本.data");
    QString err;
    CHECK(Vault::save(payload, "pa55中文", vpath, &err), "DEDV1 仓库保存");
    CHECK(Vault::isVault(vpath), "仓库头部识别");
    QJsonObject loaded;
    CHECK(Vault::load(vpath, "pa55中文", &loaded, &err), "DEDV1 仓库读取");
    CHECK(loaded.value("text").toString() == big && loaded.value("app").toString() == "记事本", "DEDV1 内容一致");
    QJsonObject bad;
    CHECK(!Vault::load(vpath, "wrong", &bad, &err), "DEDV1 错误密码被拒绝");
    CHECK(QFileInfo::exists(vpath), "仓库文件存在");
    Vault::save(payload, "pa55中文", vpath, &err);   // 普通自动保存不再触发备份
    QString bakDir = Vault::backupDir(vpath);
    CHECK(!QDir(bakDir).exists() || QDir(bakDir).entryList(QStringList() << QStringLiteral("*.data"), QDir::Files).isEmpty(),
          "普通保存不生成备份");
    // 关闭窗口备份：每次生成一份快照，目录仅保留最近 3 份
    for (int i = 0; i < 5; ++i) {
        Vault::save(payload, "pa55中文", vpath, &err);
        Vault::autoBackup(vpath, 3);
    }
    const int bakCnt = QDir(bakDir).entryList(QStringList() << QStringLiteral("*.data"), QDir::Files).size();
    CHECK(QDir(bakDir).exists() && bakCnt == 3, "关闭窗口备份仅保留最近 3 份");
    CHECK(!Vault::backupIfChanged(vpath, 3), "仓库内容未变化时不重复生成备份");
    Vault::save(payload, "pa55中文", vpath, &err);
    CHECK(Vault::backupIfChanged(vpath, 3), "仓库变化后关闭窗口生成新备份");

    // 4. 账号
    QJsonObject acc = Account::make("lanzj", "secret123", "你母亲的名字是？", "  Zhang   San ");
    CHECK(Account::verifyPassword(acc, "secret123"), "账号密码校验");
    CHECK(!Account::verifyPassword(acc, "secret"), "账号错误密码拒绝");
    CHECK(Account::verifyAnswer(acc, "zhang san"), "密保答案归一化校验");

    // 5. 加密仓库收集/还原
    QDir().mkpath(QDir(tmp.absoluteFilePath("work")).filePath("图片"));
    payload.remove("text");
    payload.insert("files", QJsonObject{{"日记目录.json", "{\"root\":\"r\"}"}});
    payload.insert("dirs", QJsonObject{{"图片", QJsonObject{{"a.png", QString::fromLatin1(QByteArray("PNGDATA").toBase64())}}}});
    {
        int progressCalls = 0;
        double lastProgress = -1.0;
        const int restored = Vault::restore(payload, tmp.absoluteFilePath("work"),
                                            [&](double p) { ++progressCalls; lastProgress = p; });
        CHECK(restored == 2, "仓库还原文件与图片");
        CHECK(progressCalls >= 2 && lastProgress >= 0.999, "仓库还原进度回调有效");
        CHECK(QFileInfo::exists(tmp.absoluteFilePath("work/日记目录.json")), "还原明文写入");
        CHECK(QFileInfo::exists(tmp.absoluteFilePath("work/图片/a.png")), "还原图片写入");
    }

    // 6. TreeStore（含子节点索引在增/移/删后的正确性）
    TreeStore ts(tmp.absoluteFilePath("tree.json"));
    TreeNode *f1 = ts.add("工作", "folder");
    const QString f1Id = f1->id;
    TreeNode *d1 = ts.add("2026-12-20", "diary", f1Id, QJsonObject{{"content_html", "<p>hi</p>"}});
    const QString d1Id = d1->id;
    TreeNode *d2 = ts.add("2026-12-21", "diary", f1Id);
    const QString d2Id = d2->id;
    QVector<TreeNode *> kids = ts.children(f1Id);
    CHECK(kids.size() == 2, "树子节点数量");
    CHECK(kids.value(0)->name == "2026-12-21", "日记倒序排列");
    CHECK(ts.rename(d2Id, "2026-12-22"), "重命名");
    CHECK(!ts.move(f1Id, d2Id), "禁止移入非文件夹");
    // 新增节点后索引即时可见
    TreeNode *f2 = ts.add("归档", "folder");
    const QString f2Id = f2->id;
    CHECK(ts.children(ts.root).size() == 2, "新增文件夹后根索引正确");
    // 移动节点后旧父/新父子节点索引均即时更新
    CHECK(ts.move(d1Id, f2Id), "移动节点到新目录");
    CHECK(ts.children(f1Id).size() == 1 && ts.children(f2Id).size() == 1, "移动后父子索引即时更新");
    CHECK(ts.children(f2Id).value(0)->id == d1Id, "移动后新目录子节点正确");
    CHECK(ts.findByParentName("2026-12-20", "diary", f2Id) != nullptr, "索引查找命中");
    CHECK(ts.findByParentName("2026-12-20", "diary", f1Id) == nullptr, "索引查找旧父未命中");
    // 删除节点后索引即时更新
    const QStringList removed = ts.remove(f2Id);
    CHECK(removed.contains(d1Id), "删除目录返回子树全部节点");
    CHECK(ts.children(ts.root).size() == 1 && ts.children(ts.root).value(0)->id == f1Id, "删除后根索引正确");
    CHECK(ts.save(), "树保存");
    TreeStore ts2(tmp.absoluteFilePath("tree.json"));
    CHECK(ts2.nodes.size() == ts.nodes.size(), "树重载一致");
    CHECK(ts2.pathOf(d2Id).join("/").endsWith("工作/2026-12-22"), "节点路径（重命名后）");
    auto mg = ts2.merge(d2Id, f1Id);
    CHECK(!mg.first, "禁止把同目录节点合并到父目录(移动无效, 但同父)");

    // 6b. 日期缓存 / 异步写盘一致性
    {
        TreeNode *d3 = ts2.add("2026-12-23", "diary", ts2.root, QJsonObject{{"content", "异步保存内容"}});
        const QString d3Id = d3->id;
        CHECK(ts2.get(d3Id)->dateValid && ts2.get(d3Id)->diaryDate() == QDate(2026, 12, 23), "日记日期缓存有效");
        CHECK(ts2.rename(d3Id, "非日期名称") && !ts2.get(d3Id)->dateValid && !ts2.get(d3Id)->diaryDate().isValid(), "改名非日期后日期缓存失效");
        CHECK(ts2.rename(d3Id, "2026-12-24") && ts2.get(d3Id)->diaryDate() == QDate(2026, 12, 24), "重命名后日期缓存刷新");
        CHECK(ts2.rename(d3Id, "2026-12-23"), "改回日期名");
        CHECK(ts2.saveAsync(), "异步保存触发");
        CHECK(ts2.finishAsyncSave(), "异步保存收尾");
        CHECK(!ts2.asyncSaveInFlight(), "异步保存已结束");
        TreeStore ts3(tmp.absoluteFilePath("tree.json"));
        CHECK(ts3.get(d3Id) && ts3.get(d3Id)->data.value("content").toString() == "异步保存内容", "异步保存落盘内容正确");
        // 连续两次异步保存（第二次等第一次收尾，不产生 .tmp 冲突）与同步 save 混用
        CHECK(ts2.rename(d3Id, "2026-12-25"), "第二次修改");
        CHECK(ts2.saveAsync(), "第二次异步保存");
        CHECK(ts2.save(true), "异步写盘进行中再走同步保存");
        CHECK(!ts2.asyncSaveInFlight(), "同步保存已等待异步写盘收尾");
        TreeStore ts4(tmp.absoluteFilePath("tree.json"));
        CHECK(ts4.get(d3Id) && ts4.get(d3Id)->name == "2026-12-25", "异步+同步混用后落盘内容正确");
        CHECK(!QFileInfo::exists(tmp.absoluteFilePath("tree.json.tmp")), "保存后不残留 .tmp 文件");
    }

    // 7. HTML 压缩兼容
    QString html = "<html><head></head><body><p style=\"margin-top:0px; margin-bottom:0px;\">" + QString("<p>hello</p>").repeated(20000) + "</p></body></html>";
    QString packed = HtmlStore::pack(html);
    CHECK(packed.startsWith("z1:"), "HTML 压缩为 z1: 前缀");
    QString unpacked = HtmlStore::unpack(packed);
    CHECK(unpacked.contains("<p>hello</p>"), "HTML 解压还原");

    // 8. 主题
    CHECK(Theme::list().size() == 10, "10 套主题");
    QString css = Theme::buildStyle("classic");
    CHECK(css.contains("#316ac5") && !css.contains("$"), "主题 QSS 变量替换");

    // 9. 图片
    Images::setBaseDir(tmp.absoluteFilePath("work"));
    QImage img(80, 60, QImage::Format_RGB32);
    img.fill(Qt::red);
    QString ip = Images::saveQImage(img);
    CHECK(!ip.isEmpty() && QFileInfo::exists(ip), "图片保存");
    QString ip2 = Images::saveQImage(img);
    CHECK(ip2 == ip, "相同图片内容去重");
    CHECK(Images::resolvePath("图片/" + QFileInfo(ip).fileName()) == ip, "图片相对路径解析");
    QImage img2 = Images::loadImage("图片/" + QFileInfo(ip).fileName());
    CHECK(!img2.isNull() && img2.width() == 80, "图片加载");

    // 10. Markdown
    QString md = "# 标题\n\n**粗体** 和 `code`\n\n- [x] 完成\n- [ ] 待办\n\n| a | b |\n|---|---|\n| 1 | 2 |\n\n> 引用\n\n```json\n{\"k\":1}\n```\n";
    CHECK(Markdown::looksLikeMarkdown(md), "Markdown 识别");
    QHash<QString, QString> pal = Theme::palette("classic");
    QString mh = Markdown::renderMarkdown(md, pal);
    CHECK(mh.contains("21pt") && mh.contains("<b>") && mh.contains("color:#") && mh.contains("<table"), "Markdown 渲染结构");
    CHECK(Markdown::detectLang("{\"a\": 1, \"b\": [1,2]}") == "json", "语言识别 json");
    CHECK(Markdown::looksLikeCode("def foo():\n    return 1\n"), "代码识别 python");

    fprintf(stderr, "=== %s ===\n", failures == 0 ? "ALL PASSED" : "FAILED");
    return failures == 0 ? 0 : 1;
}
