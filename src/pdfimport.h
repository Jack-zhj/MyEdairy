#ifndef NOTEPAD_PDFIMPORT_H
#define NOTEPAD_PDFIMPORT_H

#include <QByteArray>
#include <QString>

// 轻量纯 C++ PDF 文本/图片提取（不依赖第三方 PDF 库）：
// 解析对象/对象流 → 解码 Flate/ASCIIHex/ASCII85/RunLength 流 → 读取页面内容流，
// 结合字体 ToUnicode / 编码表还原文本，并抽取内嵌图片（JPEG/Flate RGB/Gray/Indexed）。
namespace PdfImport {

struct Result {
    QString title;      // PDF 元数据标题（无则空，由调用方回退文件名）
    QString html;       // 富文本 HTML（段落 + 图片）
    QString plain;      // 纯文本
    bool ok = false;    // 是否至少解析出文本或图片
    bool titleGarbled = false; // 元数据 /Title 存在乱码或经过修复，建议优先用磁盘文件名
    QString note;       // 失败/降级说明
};

Result extract(const QString &path);

// 内部可复用的解码辅助（测试用）
QByteArray decodeFlate(const QByteArray &in, bool *ok = nullptr);

// 修复双重编码乱码：UTF-8 / GBK 字节先被按 Latin-1 解读再写入 PDF 元数据的情况
QString repairMojibake(const QString &raw);

} // namespace PdfImport

#endif // NOTEPAD_PDFIMPORT_H
