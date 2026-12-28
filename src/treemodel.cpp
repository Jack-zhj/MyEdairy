#include "treemodel.h"
#include "crypto.h"
#include "htmlstore.h"

#include <QDateTime>
#include <QSet>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QSaveFile>
#include <QThread>
#include <QTimer>
#include <QCoreApplication>
#include <algorithm>
#include <functional>
#include <memory>
#ifdef Q_OS_WIN
#include <windows.h>
#endif

namespace {

// 把一块字节写到 path（先写 .tmp 再原子替换）。纯函数、线程安全，供同步/异步保存共用。
bool writeBytesAtomic(const QString &path, const QByteArray &raw)
{
    const QString tmp = path + QStringLiteral(".tmp");
    QFile out(tmp);
    if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return false;
    if (out.write(raw) != raw.size()) {
        out.close();
        QFile::remove(tmp);
        return false;
    }
    out.flush();
    out.close();
#ifdef Q_OS_WIN
    const QString nativeTmp = QDir::toNativeSeparators(tmp);
    const QString nativeDst = QDir::toNativeSeparators(path);
    if (MoveFileExW((LPCWSTR)nativeTmp.utf16(), (LPCWSTR)nativeDst.utf16(),
                    MOVEFILE_REPLACE_EXISTING) == 0) {
        QFile::remove(tmp);
        return false;
    }
#else
    QFile::remove(path);
    if (!QFile::rename(tmp, path)) {
        QFile::remove(tmp);
        return false;
    }
#endif
    return true;
}

// 极快的 yyyy-MM-dd 解析：QDate::fromString 走 QLocale/正则路径，
// 3000 个日期要 ~99ms；手写只做定长字段校验，实测 ~1ms。
bool parseYmd(const QString &s, int *ymdOut)
{
    if (s.size() != 10 || s.at(4) != QLatin1Char('-') || s.at(7) != QLatin1Char('-'))
        return false;
    int y = 0, m = 0, d = 0;
    for (int i = 0; i < 10; ++i) {
        if (i == 4 || i == 7)
            continue;
        const QChar c = s.at(i);
        if (c < QLatin1Char('0') || c > QLatin1Char('9'))
            return false;
        const int v = c.unicode() - '0';
        if (i < 4) y = y * 10 + v;
        else if (i < 7) m = m * 10 + v;
        else d = d * 10 + v;
    }
    if (y < 1 || y > 9999 || m < 1 || m > 12 || d < 1 || d > 31)
        return false;
    static const int mdays[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    int dim = mdays[m - 1];
    if (m == 2 && ((y % 4 == 0 && y % 100 != 0) || y % 400 == 0))
        dim = 29;
    if (d > dim)
        return false;
    if (ymdOut)
        *ymdOut = y * 10000 + m * 100 + d;
    return true;
}

QString newId(const QString &prefix)
{
    return prefix + "_" + QString::fromLatin1(Crypto::randomBytes(8).toHex());
}

QString baseName(const QString &n)
{
    int slash = n.lastIndexOf('/');
    return slash >= 0 ? n.mid(slash + 1) : n;
}

QString suffixOf(const QString &n)
{
    int dot = n.lastIndexOf('.');
    int slash = n.lastIndexOf('/');
    return (dot > slash + 1) ? n.mid(dot) : QString();
}

QString stemOf(const QString &n)
{
    int dot = n.lastIndexOf('.');
    int slash = n.lastIndexOf('/');
    if (dot > slash + 1)
        return n.left(dot);
    return n;
}

} // namespace

QJsonObject TreeNode::toDict() const
{
    QJsonObject o;
    o.insert("id", id);
    o.insert("name", name);
    o.insert("kind", kind);
    if (parent.isEmpty())
        o.insert("parent", QJsonValue::Null);
    else
        o.insert("parent", parent);
    o.insert("data", data);
    o.insert("createdAt", (double)createdAt);
    o.insert("updatedAt", (double)updatedAt);
    return o;
}

TreeNode TreeNode::fromDict(const QJsonObject &d)
{
    TreeNode n;
    n.id = d.value("id").toString();
    n.name = d.value("name").toString();
    n.kind = d.value("kind").toString(QStringLiteral("folder"));
    if (d.value("parent").isString())
        n.parent = d.value("parent").toString();
    n.data = d.value("data").toObject();
    n.contentLen = n.data.value("content").toString().size();
    n.createdAt = (qint64)d.value("createdAt").toDouble();
    n.updatedAt = (qint64)d.value("updatedAt").toDouble();
    if (n.kind == QLatin1String("diary")) {
        int ymd = 0;
        if (parseYmd(n.name, &ymd)) {
            n.dateValid = true;
            n.dateYmd = ymd;
        }
    }
    return n;
}

// 节点 name 即日记日期（yyyy-MM-dd）：首次访问解析一次并缓存
QDate TreeNode::diaryDate() const
{
    if (!dateValid || dateYmd <= 0)
        return QDate();
    const int y = dateYmd / 10000;
    const int m = (dateYmd / 100) % 100;
    const int d = dateYmd % 100;
    return QDate(y, m, d);
}

TreeStore::TreeStore(const QString &path_, const QString &rootName)
    : path(path_)
{
    load(rootName);
}

TreeStore::~TreeStore()
{
    if (m_saveThread) {
        m_saveThread->wait();
        delete m_saveThread;
        m_saveThread = nullptr;
    }
}

void TreeStore::load(const QString &rootName)
{
    QFile f(path);
    if (f.open(QIODevice::ReadOnly)) {
        QJsonParseError pe;
        QJsonDocument doc = QJsonDocument::fromJson(f.readAll(), &pe);
        if (pe.error == QJsonParseError::NoError && doc.isObject()) {
            QJsonObject obj = doc.object();
            QJsonObject ns = obj.value("nodes").toObject();
            for (auto it = ns.begin(); it != ns.end(); ++it) {
                TreeNode n = TreeNode::fromDict(it.value().toObject());
                if (n.id.isEmpty())
                    n.id = it.key();
                nodes.insert(it.key(), n);
            }
            root = obj.value("root").toString();
            if (nodes.contains(root)) {
                m_childIndex.clear();
                m_childIndexReady = false;
                return;
            }
            nodes.clear();
        }
    }
    m_nodeJsonCache.clear();
    m_keyJsonCache.clear();
    m_dirtyNodes.clear();
    m_childIndex.clear();
    m_childIndexReady = false;
    root = newId("root");
    TreeNode r;
    r.id = root;
    r.name = rootName;
    r.kind = QStringLiteral("folder");
    r.createdAt = r.updatedAt = QDateTime::currentMSecsSinceEpoch();
    nodes.insert(root, r);
    dirty = true;
}

static QByteArray jsonQuoted(const QString &s)
{
    QJsonObject o;
    o.insert(QStringLiteral("k"), s);
    const QByteArray b = QJsonDocument(o).toJson(QJsonDocument::Compact);
    return b.mid(5, b.size() - 6);   // {"k":"..."} -> "..."
}

void TreeStore::invalidateNodeCache(const QString &id)
{
    if (id.isEmpty()) {
        m_nodeJsonCache.clear();
        m_dirtyNodes.clear();
        return;
    }
    m_nodeJsonCache.remove(id);
    m_dirtyNodes.insert(id);
}

bool TreeStore::save(bool force, bool fsync)
{
    Q_UNUSED(fsync);
    // 若上一次异步写盘还在跑（saveAsync），必须等它收尾：否则两个线程会争用同一个 .tmp 路径
    if (m_saveThread)
        finishAsyncSave();
    if (!force && !dirty)
        return false;
    // 增量序列化：只有改动过的节点重新生成 JSON，大文档/带图 DOCX 编辑时不再全库重建
    QByteArray raw;
    raw.reserve(qMax<qint64>(256, m_nodeJsonCache.size() * 160));
    raw.append("{\"root\":");
    raw.append(jsonQuoted(root));
    raw.append(",\"nodes\":{");
    bool first = true;
    for (auto it = nodes.constBegin(); it != nodes.constEnd(); ++it) {
        QByteArray val = m_nodeJsonCache.value(it.key());
        if (val.isEmpty() || m_dirtyNodes.contains(it.key())) {
            val = QJsonDocument(it.value().toDict()).toJson(QJsonDocument::Compact);
            m_nodeJsonCache.insert(it.key(), val);
        }
        if (!first) raw.append(',');
        first = false;
        // 节点 key 的 JSON 转义结果按 id 缓存，避免每次保存都新建 3000+ 个 QJsonDocument
        QByteArray keyJson = m_keyJsonCache.value(it.key());
        if (keyJson.isEmpty()) {
            keyJson = jsonQuoted(it.key());
            m_keyJsonCache.insert(it.key(), keyJson);
        }
        raw.append(keyJson);
        raw.append(':');
        raw.append(val);
    }
    raw.append("}}");
    m_dirtyNodes.clear();

    // 原子写但不强制 fsync：QSaveFile::commit 会 flush + fsync，实测 9MB 文件要 ~80ms，
    // 而普通写 + 改名只要 ~5ms。此处自己写 .tmp 再原子替换，既保证不写坏原文件，
    // 又不让每次自动保存都卡住界面。
    if (!writeBytesAtomic(path, raw))
        return false;
    dirty = false;
    return true;
}

// 组装整份 JSON（与 save() 相同的增量缓存策略，不含写盘）
QByteArray TreeStore::buildRawJson()
{
    QByteArray raw;
    raw.reserve(qMax<qint64>(256, m_nodeJsonCache.size() * 160));
    raw.append("{\"root\":");
    raw.append(jsonQuoted(root));
    raw.append(",\"nodes\":{");
    bool first = true;
    for (auto it = nodes.constBegin(); it != nodes.constEnd(); ++it) {
        QByteArray val = m_nodeJsonCache.value(it.key());
        if (val.isEmpty() || m_dirtyNodes.contains(it.key())) {
            val = QJsonDocument(it.value().toDict()).toJson(QJsonDocument::Compact);
            m_nodeJsonCache.insert(it.key(), val);
        }
        if (!first) raw.append(',');
        first = false;
        QByteArray keyJson = m_keyJsonCache.value(it.key());
        if (keyJson.isEmpty()) {
            keyJson = jsonQuoted(it.key());
            m_keyJsonCache.insert(it.key(), keyJson);
        }
        raw.append(keyJson);
        raw.append(':');
        raw.append(val);
    }
    raw.append("}}");
    m_dirtyNodes.clear();
    return raw;
}

bool TreeStore::saveAsync()
{
    if (!dirty)
        return false;
    // 前一次还在写同一份文件时不再另起线程：等它收尾即可（调用方随后会再次触发）
    if (m_saveThread) {
        m_saveThread->wait();
        delete m_saveThread;
        m_saveThread = nullptr;
    }
    const QByteArray raw = buildRawJson();
    const QString dst = path;
    m_saveThread = QThread::create([dst, raw]() {
        if (!writeBytesAtomic(dst, raw))
            fprintf(stderr, "TreeStore async save failed: %s\n", dst.toUtf8().constData());
    });
    m_saveThread->start(QThread::LowPriority);
    dirty = false;
    return true;
}

bool TreeStore::finishAsyncSave()
{
    if (!m_saveThread)
        return true;
    m_saveThread->wait();
    delete m_saveThread;
    m_saveThread = nullptr;
    return true;
}

bool TreeStore::asyncSaveInFlight() const
{
    return m_saveThread != nullptr;
}

TreeNode *TreeStore::get(const QString &id)
{
    auto it = nodes.find(id);
    return it == nodes.end() ? nullptr : &it.value();
}

const TreeNode *TreeStore::get(const QString &id) const
{
    auto it = nodes.find(id);
    return it == nodes.constEnd() ? nullptr : &it.value();
}

QString TreeStore::parentOf(const TreeNode *n) const
{
    if (n && nodes.contains(n->parent))
        return n->parent;
    return root;
}

QVector<TreeNode *> TreeStore::children(const QString &parentId, const QStringList &kinds)
{
    // 首次使用或结构变化后按 parent 建一次性索引；之前每次 children() 都要扫全表（树重建 O(n^2)）
    if (!m_childIndexReady) {
        m_childIndex.clear();
        for (auto it = nodes.constBegin(); it != nodes.constEnd(); ++it) {
            const TreeNode &n = it.value();
            if (n.id == root)
                continue;
            m_childIndex[parentOf(&n)].append(n.id);
        }
        m_childIndexReady = true;
    }
    QVector<TreeNode *> items;
    const auto idxIt = m_childIndex.constFind(parentId);
    if (idxIt == m_childIndex.constEnd())
        return items;
    items.reserve(idxIt->size());
    for (const QString &id : idxIt.value()) {
        TreeNode *n = get(id);
        if (!n || n->id == root)
            continue;
        if (!kinds.isEmpty() && !kinds.contains(n->kind))
            continue;
        items.append(n);
    }
    std::sort(items.begin(), items.end(), [](const TreeNode *a, const TreeNode *b) {
        int fa = a->kind == "folder" ? 0 : 1;
        int fb = b->kind == "folder" ? 0 : 1;
        if (fa != fb) return fa < fb;
        if (a->kind == "diary" && b->kind == "diary") {
            // 日记按日期逆序（最新在前），与 Python _sort_key 的字符反转等价
            if (a->name != b->name) return a->name > b->name;
            return a->id < b->id;
        }
        QString ka = a->name.toLower();
        QString kb = b->name.toLower();
        if (ka != kb) return ka < kb;
        return a->id < b->id;
    });
    return items;
}

QVector<TreeNode *> TreeStore::allDescendants(const QString &id)
{
    QVector<TreeNode *> out;
    std::function<void(const QString &)> walk = [&](const QString &pid) {
        for (TreeNode *c : children(pid)) {
            out.append(c);
            walk(c->id);
        }
    };
    walk(id);
    return out;
}

QStringList TreeStore::pathOf(const QString &id)
{
    QStringList parts;
    TreeNode *cur = get(id);
    QSet<QString> seen;
    while (cur && !seen.contains(cur->id)) {
        seen.insert(cur->id);
        parts.append(cur->name);
        if (cur->parent.isEmpty())
            break;
        cur = get(cur->parent);
    }
    std::reverse(parts.begin(), parts.end());
    return parts;
}

bool TreeStore::isDescendant(const QString &nodeId, const QString &ancestorId)
{
    TreeNode *cur = get(nodeId);
    QSet<QString> seen;
    while (cur && !cur->parent.isEmpty() && !seen.contains(cur->id)) {
        seen.insert(cur->id);
        if (cur->parent == ancestorId)
            return true;
        cur = get(cur->parent);
    }
    return false;
}

TreeNode *TreeStore::findByParentName(const QString &name, const QString &kind, const QString &parentId)
{
    if (!parentId.isEmpty()) {
        // 指定父节点时走子节点索引，避免导入大量文件时反复全表扫描
        for (TreeNode *n : children(parentId)) {
            if (n->name != name)
                continue;
            if (!kind.isEmpty() && n->kind != kind)
                continue;
            return n;
        }
        return nullptr;
    }
    for (auto it = nodes.begin(); it != nodes.end(); ++it) {
        TreeNode *n = &it.value();
        if (n->name != name)
            continue;
        if (!kind.isEmpty() && n->kind != kind)
            continue;
        return n;
    }
    return nullptr;
}

TreeNode *TreeStore::add(const QString &name, const QString &kind, const QString &parentId,
                         const QJsonObject &dataIn, const QString &nodeId)
{
    QString pid = parentId.isEmpty() ? root : parentId;
    if (!nodes.contains(pid))
        pid = root;
    QString nid = nodeId.isEmpty() ? newId(kind.left(1)) : nodeId;
    QJsonObject data = dataIn;
    if (data.contains("content_html") && data.value("content_html").isString()) {
        QString h = data.value("content_html").toString();
        if (!h.isEmpty())
            data["content_html"] = HtmlStore::pack(h);
    }
    TreeNode n;
    n.id = nid;
    n.name = name;
    n.kind = kind;
    n.parent = pid;
    n.data = data;
    n.contentLen = data.value("content").toString().size();
    n.createdAt = n.updatedAt = QDateTime::currentMSecsSinceEpoch();
    refreshDateCache(&n);
    const bool existed = nodes.contains(nid);
    nodes.insert(nid, n);
    if (existed) {
        m_childIndex.clear();
        m_childIndexReady = false;
    } else if (m_childIndexReady) {
        if (!m_childIndex.contains(pid))
            m_childIndex.insert(pid, QVector<QString>());
        m_childIndex[pid].append(nid);
    }
    invalidateNodeCache(nid);
    dirty = true;
    return &nodes[nid];
}

bool TreeStore::rename(const QString &nodeId, const QString &name)
{
    TreeNode *n = get(nodeId);
    if (!n || n->id == root)
        return false;
    n->name = name;
    refreshDateCache(n);
    n->updatedAt = QDateTime::currentMSecsSinceEpoch();
    invalidateNodeCache(nodeId);
    dirty = true;
    return true;
}

void TreeStore::refreshDateCache(TreeNode *n)
{
    if (!n)
        return;
    n->dateValid = false;
    n->dateYmd = 0;
    if (n->kind != QLatin1String("diary"))
        return;
    int ymd = 0;
    if (parseYmd(n->name, &ymd)) {
        n->dateValid = true;
        n->dateYmd = ymd;
    }
}

// 仅改名字（重命名 / 改日期）：不重传整份 data，只更新 name 与日期缓存
bool TreeStore::setName(const QString &nodeId, const QString &name)
{
    TreeNode *n = get(nodeId);
    if (!n || n->id == root)
        return false;
    n->name = name;
    refreshDateCache(n);
    n->updatedAt = QDateTime::currentMSecsSinceEpoch();
    invalidateNodeCache(nodeId);
    dirty = true;
    return true;
}

bool TreeStore::setData(const QString &nodeId, const QJsonObject &dataIn)
{
    TreeNode *n = get(nodeId);
    if (!n)
        return false;
    QJsonObject data = dataIn;
    if (data.contains("content_html") && data.value("content_html").isString()) {
        QString h = data.value("content_html").toString();
        if (!h.isEmpty())
            data["content_html"] = HtmlStore::pack(h);
    }
    n->data = data;
    n->contentLen = data.value("content").toString().size();
    n->updatedAt = QDateTime::currentMSecsSinceEpoch();
    invalidateNodeCache(nodeId);
    dirty = true;
    return true;
}

QStringList TreeStore::remove(const QString &nodeId)
{
    TreeNode *n = get(nodeId);
    if (!n || n->id == root)
        return QStringList();
    QStringList ids;
    ids << nodeId;
    for (TreeNode *d : allDescendants(nodeId))
        ids << d->id;
    for (const QString &i : ids) {
        nodes.remove(i);
        m_nodeJsonCache.remove(i);
        m_dirtyNodes.remove(i);
    }
    // 删除含整棵子树，直接失效索引，下次 children 调用时重建
    m_childIndex.clear();
    m_childIndexReady = false;
    dirty = true;
    return ids;
}

bool TreeStore::move(const QString &nodeId, const QString &newParentId)
{
    TreeNode *n = get(nodeId);
    if (!n || n->id == root)
        return false;
    QString np = newParentId.isEmpty() ? root : newParentId;
    if (!nodes.contains(np))
        return false;
    TreeNode *p = get(np);
    if (!p)
        return false;   // 任意节点（目录或文件）均可作为子层宿主
    if (np == nodeId || isDescendant(np, nodeId))
        return false;
    if (parentOf(n) == np)
        return false;
    const QString oldParent = nodes.contains(n->parent) ? n->parent : root;
    n->parent = np;
    n->updatedAt = QDateTime::currentMSecsSinceEpoch();
    if (m_childIndexReady) {
        auto oldCi = m_childIndex.find(oldParent);
        if (oldCi != m_childIndex.end())
            oldCi->removeAll(nodeId);
        if (!m_childIndex.contains(np))
            m_childIndex.insert(np, QVector<QString>());
        m_childIndex[np].append(nodeId);
    }
    invalidateNodeCache(nodeId);
    dirty = true;
    return true;
}

QPair<bool, QString> TreeStore::merge(const QString &srcId, const QString &dstId, const QString &onConflict)
{
    TreeNode *src = get(srcId);
    TreeNode *dst = get(dstId);
    if (!src || !dst || srcId == dstId)
        return qMakePair(false, QStringLiteral("节点不存在或相同"));
    if (src->id == root)
        return qMakePair(false, QStringLiteral("不能合并根目录"));
    invalidateNodeCache();
    // 合并会直接改动多个节点的 parent / 删除节点，重建索引以避免脏索引
    m_childIndex.clear();
    m_childIndexReady = false;

    // 文件 -> 文件：合并业务数据（目标优先）
    if (src->kind != "folder" && dst->kind != "folder") {
        QJsonObject merged = src->data;
        for (auto it = dst->data.begin(); it != dst->data.end(); ++it)
            merged.insert(it.key(), it.value());
        dst->data = merged;
        dst->updatedAt = QDateTime::currentMSecsSinceEpoch();
        nodes.remove(srcId);
        dirty = true;
        return qMakePair(true, QStringLiteral("已合并到「%1」").arg(dst->name));
    }

    // 目标不是目录：以其父目录为目标
    if (dst->kind != "folder") {
        TreeNode *p = get(dst->parent);
        dst = p ? p : get(root);
        if (!dst)
            return qMakePair(false, QStringLiteral("目标目录不存在"));
    }

    // 源不是目录：直接移动
    if (src->kind != "folder") {
        QString srcName = src->name;
        QString dstName = dst->name;
        bool ok = move(srcId, dst->id);
        return qMakePair(ok, ok ? QStringLiteral("已移动到「%1」").arg(dstName)
                                : QStringLiteral("移动失败"));
    }

    // 目录 -> 目录：逐个移动子节点并去重
    int moved = 0;
    QStringList skipped;
    const QString dstIdNow = dst->id;
    const QVector<TreeNode *> kids = children(srcId);
    for (TreeNode *child : kids) {
        TreeNode *exist = findByParentName(child->name, child->kind, dstIdNow);
        if (exist && onConflict == QLatin1String("rename")) {
            QString base = stemOf(child->name);
            QString ext = suffixOf(child->name);
            int i = 2;
            while (findByParentName(QString("%1(%2)%3").arg(base).arg(i).arg(ext), child->kind, dstIdNow))
                ++i;
            child->name = QString("%1(%2)%3").arg(base).arg(i).arg(ext);
        } else if (exist && onConflict == QLatin1String("skip")) {
            skipped.append(child->name);
            continue;
        }
        child->parent = dstIdNow;
        child->updatedAt = QDateTime::currentMSecsSinceEpoch();
        ++moved;
    }
    QString srcName = src->name;
    QString dstName = get(dstIdNow) ? get(dstIdNow)->name : dst->name;
    nodes.remove(srcId);
    dirty = true;
    QString msg = QStringLiteral("已合并「%1」→「%2」，%3 项").arg(srcName, dstName).arg(moved);
    if (!skipped.isEmpty())
        msg += QStringLiteral("，跳过 %1 项同名").arg(skipped.size());
    return qMakePair(true, msg);
}
