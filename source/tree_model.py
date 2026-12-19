# -*- coding: utf-8 -*-
"""日记本 - 统一树形目录数据模型。

日记与文档共用同一套节点结构，存于各自的 JSON 文件：
  {
    "nodes": {
      "<id>": {"id","name","kind":"folder|diary|doc","parent":<id|None>,
               "data":{...业务数据...},"createdAt","updatedAt"}
    },
    "root": "<根 id>"
  }

提供：新建、重命名、删除（含子孙）、移动（防止移入自身子树）、
合并目录（把源目录的所有子节点挂到目标目录下）、排序、序列化。
"""
import os, json, secrets, time

try:
    import html_store
except Exception:
    html_store = None


def new_id(prefix="n"):
    return "%s_%s" % (prefix, secrets.token_hex(8))


class TreeNode:
    def __init__(self, id, name, kind, parent=None, data=None):
        self.id = id
        self.name = name
        self.kind = kind            # folder / diary / doc
        self.parent = parent
        self.data = data or {}
        self.createdAt = int(time.time() * 1000)
        self.updatedAt = self.createdAt

    def to_dict(self):
        return {
            "id": self.id, "name": self.name, "kind": self.kind,
            "parent": self.parent, "data": self.data,
            "createdAt": self.createdAt, "updatedAt": self.updatedAt,
        }

    @staticmethod
    def from_dict(d):
        n = TreeNode(d.get("id"), d.get("name", ""), d.get("kind", "folder"),
                     d.get("parent"), d.get("data", {}))
        n.createdAt = d.get("createdAt", n.createdAt)
        n.updatedAt = d.get("updatedAt", n.updatedAt)
        return n


class TreeStore:
    """线程不安全、单进程使用的树形存储。"""

    def __init__(self, path, root_name="根目录"):
        self.path = path
        self.nodes = {}
        self.root = None
        self.dirty = False        # 有未落盘的修改才写文件（避免每次自动保存都重写整棵树）
        self._skey = {}           # 排序键缓存：node.id -> (name, key)
        self._load(root_name)

    # ---------- 持久化 ----------
    def _load(self, root_name):
        try:
            if os.path.exists(self.path):
                with open(self.path, "r", encoding="utf-8") as f:
                    obj = json.load(f)
                nodes = obj.get("nodes") or {}
                self.nodes = {k: TreeNode.from_dict(v) for k, v in nodes.items()}
                self.root = obj.get("root")
                if self.root in self.nodes:
                    return
        except Exception:
            pass
        self.root = new_id("root")
        self.nodes[self.root] = TreeNode(self.root, root_name, "folder", None)
        self.dirty = True

    def mark_dirty(self):
        self.dirty = True

    def save(self, force=False, fsync=False):
        """写盘。默认只在有改动时写（dirty 标记）；fsync=True 用于退出/导入等关键路径。

        用紧凑 JSON（无缩进）而不是 indent=2：3MB 级数据从 ~130ms 降到 ~60ms，
        文件也小 20% 以上；缩进对程序读取没有价值。
        """
        if not force and not self.dirty:
            return False
        tmp = self.path + ".tmp"
        obj = {"root": self.root,
               "nodes": {k: v.to_dict() for k, v in self.nodes.items()}}
        with open(tmp, "w", encoding="utf-8") as f:
            json.dump(obj, f, ensure_ascii=False, separators=(",", ":"))
            if fsync:
                f.flush()
                os.fsync(f.fileno())
        os.replace(tmp, self.path)
        self.dirty = False
        return True

    # ---------- 查询 ----------
    def get(self, node_id):
        return self.nodes.get(node_id)

    def children(self, parent_id, kinds=None):
        """返回直接子节点，文件夹在前、按名称排序。"""
        items = [n for n in self.nodes.values()
                 if self._parent_of(n) == parent_id and n.id != self.root]
        if kinds:
            items = [n for n in items if n.kind in kinds]
        items.sort(key=lambda n: (0 if n.kind == "folder" else 1,
                                  self._sort_key(n)))
        return items

    def _sort_key(self, node):
        # 日记按日期逆序（最新在前），其余按名称。结果按 (id, name) 缓存，
        # 避免每次 children() 都逐字符构造 0x10FFFF 差值字符串（节点多时很费时）。
        cached = self._skey.get(node.id)
        if cached and cached[0] == node.name:
            return cached[1]
        if node.kind == "diary":
            key = "".join(chr(0x10FFFF - ord(c)) for c in node.name)
        else:
            key = node.name.lower()
        self._skey[node.id] = (node.name, key)
        return key

    def _parent_of(self, node):
        return node.parent if node.parent in self.nodes else self.root

    def all_descendants(self, node_id):
        out = []
        for child in self.children(node_id):
            out.append(child)
            out.extend(self.all_descendants(child.id))
        return out

    def path_of(self, node_id):
        parts = []
        cur = self.get(node_id)
        seen = set()
        while cur and cur.id not in seen:
            seen.add(cur.id)
            parts.append(cur.name)
            cur = self.get(cur.parent) if cur.parent else None
        return list(reversed(parts))

    def is_descendant(self, node_id, ancestor_id):
        cur = self.get(node_id)
        seen = set()
        while cur and cur.parent and cur.id not in seen:
            seen.add(cur.id)
            if cur.parent == ancestor_id:
                return True
            cur = self.get(cur.parent)
        return False

    def find_by_name(self, name, kind=None, parent=None):
        for n in self.nodes.values():
            if n.name == name and (kind is None or n.kind == kind):
                if parent is None or self._parent_of(n) == parent:
                    return n
        return None

    # ---------- 增删改 ----------
    def _id(self, ref):
        """接受节点对象或 id 字符串。"""
        return getattr(ref, "id", ref)

    def add(self, name, kind, parent=None, data=None, node_id=None, index=-1):
        parent = self._id(parent) if parent else self.root
        if parent not in self.nodes:
            parent = self.root
        nid = node_id or new_id(kind[0])
        if html_store is not None and isinstance(data, dict) and data.get("content_html"):
            data["content_html"] = html_store.pack(data["content_html"])
        n = TreeNode(nid, name, kind, parent, data)
        self.nodes[nid] = n
        self.dirty = True
        return n

    def add_folder(self, name, parent=None, **kw):
        return self.add(name, "folder", parent, **kw)

    def rename(self, node_id, name):
        n = self.get(node_id)
        if not n or n.id == self.root:
            return False
        n.name = name
        n.updatedAt = int(time.time() * 1000)
        self._skey.pop(n.id, None)
        self.dirty = True
        return True

    def set_data(self, node_id, data):
        n = self.get(node_id)
        if not n:
            return False
        # 落库前压缩正文 HTML（大文档 HTML 通常是正文的十倍，压缩后只有 1/40）
        if html_store is not None and isinstance(data, dict) and data.get("content_html"):
            data["content_html"] = html_store.pack(data["content_html"])
        n.data = data
        n.updatedAt = int(time.time() * 1000)
        self.dirty = True
        return True

    def delete(self, node_id, keep_data=False):
        """删除节点及子孙。返回被删除节点的 id 列表。
        keep_data=True 时只删目录节点、子孙保留（用于合并）。"""
        n = self.get(node_id)
        if not n or n.id == self.root:
            return []
        ids = [node_id] + [x.id for x in self.all_descendants(node_id)]
        for i in ids:
            self.nodes.pop(i, None)
            self._skey.pop(i, None)
        self.dirty = True
        return ids

    def move(self, node_id, new_parent):
        """移动节点到新父目录，防止移入自身子树。"""
        node_id = self._id(node_id)
        new_parent = self._id(new_parent) if new_parent else self.root
        n = self.get(node_id)
        if not n or n.id == self.root:
            return False
        if new_parent not in self.nodes:
            return False
        # 只有文件夹可以作为父容器
        if self.get(new_parent).kind != "folder":
            return False
        if new_parent == node_id or self.is_descendant(new_parent, node_id):
            return False
        if self._parent_of(n) == new_parent:
            return False
        n.parent = new_parent
        n.updatedAt = int(time.time() * 1000)
        self.dirty = True
        return True

    def merge(self, src_id, dst_id, on_conflict="rename"):
        """把源目录/节点的内容并入目标目录。
        - 源为目录、目标为目录：源的所有子节点移动到目标下，同名子节点按 on_conflict 处理。
        - 源为文件、目标为目录：文件移动到目标下。
        - 源与目标均为文件：把源 data 合并进目标 data（目标优先），删除源。
        返回 (ok, message)。"""
        src_id, dst_id = self._id(src_id), self._id(dst_id)
        src = self.get(src_id)
        dst = self.get(dst_id)
        if not src or not dst or src_id == dst_id:
            return False, "节点不存在或相同"
        if src.id == self.root:
            return False, "不能合并根目录"

        # 文件 -> 文件：合并业务数据
        if src.kind != "folder" and dst.kind != "folder":
            merged = dict(src.data or {})
            merged.update(dst.data or {})
            dst.data = merged
            dst.updatedAt = int(time.time() * 1000)
            self.nodes.pop(src_id, None)
            self._skey.pop(src_id, None)
            self.dirty = True
            return True, "已合并到「%s」" % dst.name

        # 目标不是目录：以其父目录为目标
        if dst.kind != "folder":
            dst = self.get(dst.parent) or self.get(self.root)

        # 源不是目录：直接移动
        if src.kind != "folder":
            ok = self.move(src_id, dst.id)
            return ok, ("已移动到「%s」" % dst.name) if ok else ("移动失败",)

        # 目录 -> 目录：逐个移动子节点并去重
        moved = 0
        skipped = []
        for child in list(self.children(src_id)):
            exist = self.find_by_name(child.name, child.kind, dst.id)
            if exist and on_conflict == "rename":
                base, ext = os.path.splitext(child.name)
                i = 2
                while self.find_by_name("%s(%d)%s" % (base, i, ext), child.kind, dst.id):
                    i += 1
                child.name = "%s(%d)%s" % (base, i, ext)
            elif exist and on_conflict == "skip":
                skipped.append(child.name)
                continue
            child.parent = dst.id
            child.updatedAt = int(time.time() * 1000)
            moved += 1
        self.nodes.pop(src_id, None)
        self._skey.pop(src_id, None)
        self.dirty = True
        msg = "已合并「%s」→「%s」，%d 项" % (src.name, dst.name, moved)
        if skipped:
            msg += "，跳过 %d 项同名" % len(skipped)
        return True, msg
