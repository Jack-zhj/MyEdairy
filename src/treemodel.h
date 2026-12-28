#ifndef NOTEPAD_TREEMODEL_H
#define NOTEPAD_TREEMODEL_H

#include <QDate>
#include <QHash>
#include <QJsonObject>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QVector>

class QThread;

// 与 Python 版 tree_model.py 完全同构：日记与文档共用同一套节点结构，
// 节点字典扁平存储于 {"root": "...", "nodes": {id: {...}}}。
struct TreeNode {
    QString id;
    QString name;
    QString kind;      // folder / diary / doc
    QString parent;    // 空 = null（根节点）
    QJsonObject data;
    int contentLen = 0;   // 正文纯文本长度缓存，避免统计时反复拷贝大字符串
    qint64 createdAt = 0;
    qint64 updatedAt = 0;

    // 日记日期缓存：name 为 yyyy-MM-dd 时缓存解析结果，避免刷新日历/统计时
    // 对数千节点反复调用昂贵的 QDate::fromString（实测 3000 次约 99ms）
    bool dateValid = false;
    int dateYmd = 0;      // yyyyMMdd，无效为 0

    QDate diaryDate() const;
    QJsonObject toDict() const;
    static TreeNode fromDict(const QJsonObject &d);
};

class TreeStore {
public:
    explicit TreeStore(const QString &path, const QString &rootName = QStringLiteral("根目录"));
    ~TreeStore();

    bool save(bool force = false, bool fsync = false);
    // 异步落盘：序列化仍在调用线程完成（增量缓存都在 UI 线程），只把 9MB 级的写文件 +
    // 原子改名交给后台线程，避免每次自动保存都让界面顿一下；finishAsyncSave() 等待收尾。
    bool saveAsync();
    bool finishAsyncSave();
    bool asyncSaveInFlight() const;
    void markDirty() { dirty = true; }
    // 仅改 name（重命名 / 改日期）时调用，避免整份 data 重新归纳；内部维护 date 缓存
    bool setName(const QString &nodeId, const QString &name);

    TreeNode *get(const QString &id);
    const TreeNode *get(const QString &id) const;
    QVector<TreeNode *> children(const QString &parentId, const QStringList &kinds = QStringList());
    QVector<TreeNode *> allDescendants(const QString &id);
    QStringList pathOf(const QString &id);
    bool isDescendant(const QString &nodeId, const QString &ancestorId);
    TreeNode *findByParentName(const QString &name, const QString &kind, const QString &parentId);

    TreeNode *add(const QString &name, const QString &kind, const QString &parentId = QString(),
                  const QJsonObject &data = QJsonObject(), const QString &nodeId = QString());
    bool rename(const QString &nodeId, const QString &name);
    bool setData(const QString &nodeId, const QJsonObject &data);
    QStringList remove(const QString &nodeId);
    bool move(const QString &nodeId, const QString &newParentId);
    QPair<bool, QString> merge(const QString &srcId, const QString &dstId,
                               const QString &onConflict = QStringLiteral("rename"));

    QString path;
    QString root;
    QHash<QString, TreeNode> nodes;
    bool dirty = false;

private:
    void load(const QString &rootName);
    QString parentOf(const TreeNode *n) const;
    void invalidateNodeCache(const QString &id = QString());
    void refreshDateCache(TreeNode *n);
    QByteArray buildRawJson();
    QThread *m_saveThread = nullptr;   // 异步写盘线程（见 saveAsync）
    QHash<QString, QByteArray> m_nodeJsonCache;
    QHash<QString, QByteArray> m_keyJsonCache;   // 节点 id 的 JSON 转义缓存
    QSet<QString> m_dirtyNodes;

    // parent -> 子节点 id 索引：书目重建、树重建、统计与搜索从 O(n^2) 降为 O(n)
    QHash<QString, QVector<QString>> m_childIndex;
    bool m_childIndexReady = false;
};

#endif // NOTEPAD_TREEMODEL_H
