#ifndef NOTEPAD_TREEMODEL_H
#define NOTEPAD_TREEMODEL_H

#include <QHash>
#include <QJsonObject>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QVector>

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

    QJsonObject toDict() const;
    static TreeNode fromDict(const QJsonObject &d);
};

class TreeStore {
public:
    explicit TreeStore(const QString &path, const QString &rootName = QStringLiteral("根目录"));

    bool save(bool force = false, bool fsync = false);
    void markDirty() { dirty = true; }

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
    QHash<QString, QByteArray> m_nodeJsonCache;
    QSet<QString> m_dirtyNodes;

    // parent -> 子节点 id 索引：书目重建、树重建、统计与搜索从 O(n^2) 降为 O(n)
    QHash<QString, QVector<QString>> m_childIndex;
    bool m_childIndexReady = false;
};

#endif // NOTEPAD_TREEMODEL_H
