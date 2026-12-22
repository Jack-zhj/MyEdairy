#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <cstdio>
#include "../src/docimport.h"
#include "../src/images.h"
static int failures = 0;
#define CHECK(c, m) do { if(!(c)){ ++failures; fprintf(stderr,"FAIL: %s\n",m);} else fprintf(stderr,"ok: %s\n",m);} while(0)
int main(int argc, char **argv){
    QCoreApplication app(argc, argv);
    QString dir = QString::fromLocal8Bit(argv[1]);
    Images::setBaseDir(dir + "/work");
    QDir().mkpath(dir + "/work");
    auto r1 = DocImport::importFile(dir + "/成绩表.xlsx");
    fprintf(stderr, "xlsx html: %s\n", r1.html.toUtf8().left(400).constData());
    CHECK(r1.kind=="xlsx" && r1.html.contains(QString::fromUtf8("成绩表")) && r1.html.contains(QString::fromUtf8("张三")) && r1.html.contains("95"), "xlsx 解析");
    auto r2 = DocImport::importFile(dir + "/会议纪要.docx");
    fprintf(stderr, "docx html: %s\n", r2.html.toUtf8().left(500).constData());
    CHECK(r2.kind=="docx" && r2.html.contains(QString::fromUtf8("会议纪要")) && r2.html.contains("<b>") && r2.html.contains("<table") && r2.plain.contains(QString::fromUtf8("最后一行")), "docx 解析");
    CHECK(r2.html.contains(QString::fromUtf8("21pt")), "docx 标题层级");
    auto r3 = DocImport::importFile(dir + "/笔记.md");
    CHECK(r3.isMarkdown && r3.plain.startsWith("# "), "md 解析");
    auto r4 = DocImport::importFile(dir + "/说明.txt");
    CHECK(r4.kind=="text" && r4.plain.contains(QString::fromUtf8("中文GBK文本测试")), "GBK 文本解码");
    auto r5 = DocImport::importFile(dir + "/页面.html");
    CHECK(r5.kind=="html" && r5.html.contains("<h2>") , "html 读取");
    auto r6 = DocImport::importFile(dir + "/不存在.pdf");
    CHECK(!r6.note.isEmpty(), "不存在文件提示");
    fprintf(stderr, "=== %s ===\n", failures==0?"ALL PASSED":"FAILED");
    return failures==0?0:1;
}
