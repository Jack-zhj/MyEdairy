# -*- coding: utf-8 -*-
"""日记本 - 通用树形浏览器组件。

把 TreeStore 渲染成 QTreeWidget，统一处理：
  - 新建 folder / 文件（日记=按天，文档=导入或新建）
  - 重命名 / 删除
  - 拖拽移动（防环由 TreeStore 保证）
  - 右键菜单：新建、重命名、删除、移动、合并
  - 双模块间互相移动（通过 external_drop 回调）

日期节点显示加粗；全树统一微软雅黑 12 号。
"""
import datetime

from PyQt5.QtCore import Qt, QMimeData, QSize
from PyQt5.QtGui import QFont
from PyQt5.QtWidgets import (
    QTreeWidget, QTreeWidgetItem, QMenu,
    QMessageBox, QDialog, QVBoxLayout, QHBoxLayout,
    QLabel, QLineEdit, QPushButton,
)


def _ui_font(base, bold=False):
    """与全界面统一：微软雅黑 12 号（16px）+ Medium 字重。

    树节点名称曾单独设 12pt 并对日记/文件夹加粗，和搜索框、菜单、标题的
    16px/Medium 体系不一致，显得偏大偏粗。现在统一为 16px/Medium，
    `bold` 仅保留参数兼容性，不再额外加粗；节点类型靠 emoji 图标与选中态区分。
    """
    f = QFont(base)
    f.setFamily("Microsoft YaHei")
    f.setPixelSize(16)
    f.setWeight(QFont.Medium)
    f.setBold(False)
    return f


class RenameDialog(QDialog):
    """统一的重命名 / 新建名称对话框。

    树内就地编辑（editItem）在当前主题下行高只有 18px，
    13px 字体会被上下裁掉，看不清楚输入了什么，因此改为独立对话框。
    """

    def __init__(self, parent, title, label, value=""):
        super().__init__(parent)
        self.setWindowTitle(title)
        self.setMinimumWidth(400)
        v = QVBoxLayout(self)
        v.setContentsMargins(22, 20, 22, 16)
        v.setSpacing(10)
        tip = QLabel(label)
        tip.setObjectName("dlgTip")
        v.addWidget(tip)
        self.edit = QLineEdit(value)
        self.edit.setObjectName("renameInput")
        self.edit.setMinimumHeight(34)
        self.edit.setClearButtonEnabled(True)
        v.addWidget(self.edit)
        h = QHBoxLayout()
        h.setSpacing(8)
        h.addStretch(1)
        cancel = QPushButton("取消")
        cancel.setMinimumWidth(76)
        cancel.clicked.connect(self.reject)
        ok = QPushButton("确定")
        ok.setObjectName("primary")
        ok.setMinimumWidth(76)
        ok.setDefault(True)
        ok.clicked.connect(self.accept)
        h.addWidget(cancel)
        h.addWidget(ok)
        v.addLayout(h)
        self.edit.returnPressed.connect(self.accept)
        self.edit.selectAll()
        self.edit.setFocus()

    def value(self):
        return self.edit.text().strip()


class TreeItem(QTreeWidgetItem):
    def __init__(self, node_id, name, kind):
        super().__init__()
        self.node_id = node_id
        self.kind = kind
        self.setText(0, name)
        # 不再提供「就地编辑」：树内 18px 高的行内输入框会把文字上下裁掉，
        # 看不清内容；重命名统一走右键菜单的对话框。
        self.setFlags((self.flags() | Qt.ItemIsDragEnabled | Qt.ItemIsDropEnabled)
                      & ~Qt.ItemIsEditable)
        if kind == "folder":
            self.setIcon(0, self._icon("📁"))
            self.setFont(0, _ui_font(self.font(0)))
        elif kind == "diary":
            self.setIcon(0, self._icon("📖"))
            self.setFont(0, _ui_font(self.font(0), bold=True))
        else:
            self.setIcon(0, self._icon("📄"))
            self.setFont(0, _ui_font(self.font(0)))

    @staticmethod
    def _icon(emoji):
        from PyQt5.QtGui import QIcon
        # 直接用 emoji 作为文字图标：QTreeWidget 的 text 已含图标字符，
        # 这里返回空图标避免重复；实际显示由 setText 的 emoji 决定。
        return QIcon()


class TreeBrowser(QTreeWidget):
    """树形浏览器。

    参数：
      store: TreeStore 实例
      module: 'diary' 或 'doc'，用于区分节点类型文案
      on_open: 双击/单击文件时回调 (node_id, node)
      on_external_drop: 跨模块拖入回调 (node_id, source_module) -> bool
    """

    def __init__(self, store, module="diary", on_open=None,
                 on_external_drop=None, on_import=None, on_export=None,
                 on_import_folder=None, on_export_folder=None,
                 is_readonly=None, on_rename=None, filter_fn=None, parent=None):
        super().__init__(parent)
        self.store = store
        self.module = module
        self.on_open = on_open
        self.on_rename = on_rename    # (node) -> None：重命名后通知主窗口同步标题
        self.on_external_drop = on_external_drop
        self.on_import = on_import      # (parent_id) -> None：导入文件到指定目录
        self.on_export = on_export      # (node_id) -> None：导出指定文档节点
        self.on_import_folder = on_import_folder   # (parent_id) -> None：导入本地目录
        self.on_export_folder = on_export_folder   # (folder_id) -> None：导出目录子树
        self.is_readonly = is_readonly  # () -> bool：预览模式为 True，禁止结构改动
        # filter_fn(node) -> bool：按需过滤节点（日记列表只显示当前年月的日记）。
        self.filter_fn = filter_fn
        self.setHeaderHidden(True)
        self.setIndentation(16)
        self.setRootIsDecorated(True)
        self.setAnimated(True)
        self.setUniformRowHeights(True)
        self.setSelectionMode(self.ExtendedSelection)
        self.setDragDropMode(self.InternalMove)
        self.setDefaultDropAction(Qt.MoveAction)
        self.setAcceptDrops(True)
        self.setDragEnabled(True)
        # 样式统一由主窗口的应用级 QSS（#diaryTree / #docTree）控制，
        # 此处不再覆盖，否则会把白底、边框等规则压掉。
        # 注意：绝不能 setItemDelegate(None)——那会清空 delegate 使所有行高变为 0，
        # 整棵树都不再绘制（这是之前"树空白"的根因）。
        self.itemClicked.connect(self._on_clicked)
        self.itemDoubleClicked.connect(self._on_double_clicked)
        self.itemChanged.connect(self._on_item_changed)
        self.setContextMenuPolicy(Qt.CustomContextMenu)
        self.customContextMenuRequested.connect(self._on_context_menu)
        self._loading = False
        self.refresh()

    # ---------- 渲染 ----------
    def refresh(self):
        """重建树，并保留原有的展开状态（层级视图不因刷新而折叠）。"""
        expanded = set()

        def collect(item):
            for i in range(item.childCount()):
                ch = item.child(i)
                if ch.isExpanded():
                    expanded.add(getattr(ch, "node_id", None))
                collect(ch)

        collect(self.invisibleRootItem())
        self._loading = True
        self.clear()
        root = self.store.get(self.store.root)
        if root:
            for child in self.store.children(root.id):
                self._add_node(child, self.invisibleRootItem())
        self._loading = False

        def restore(item):
            for i in range(item.childCount()):
                ch = item.child(i)
                if getattr(ch, "node_id", None) in expanded:
                    self.expandItem(ch)
                restore(ch)

        restore(self.invisibleRootItem())

    def reveal_node(self, node_id):
        """展开目标节点的所有祖先并选中它（新建/导入后让节点在层级中立即可见）。"""
        self.refresh()
        ancestor = set()
        cur = self.store.get(node_id)
        guard = 0
        while cur and cur.parent and guard < 200:
            ancestor.add(cur.parent)
            cur = self.store.get(cur.parent)
            guard += 1

        def walk(item):
            for i in range(item.childCount()):
                ch = item.child(i)
                if getattr(ch, "node_id", None) in ancestor:
                    self.expandItem(ch)
                walk(ch)

        walk(self.invisibleRootItem())
        self.select_node(node_id)

    def _add_node(self, node, parent_item):
        if self.filter_fn and not self.filter_fn(node):
            return None
        item = TreeItem(node.id, node.name, node.kind)
        if node.kind == "folder":
            item.setText(0, "📁 " + node.name)
            item.setFont(0, _ui_font(item.font(0)))
        elif node.kind == "diary":
            item.setText(0, "📖 " + node.name)
            item.setFont(0, _ui_font(item.font(0), bold=True))
        else:
            item.setText(0, "📄 " + node.name)
            item.setFont(0, _ui_font(item.font(0)))
        item.setData(0, Qt.UserRole, self.module)
        # 显式行高：12 号字需要更宽的行高，避免文字被上下裁切
        item.setSizeHint(0, QSize(0, 28))
        visible_child = False
        for child in self.store.children(node.id):
            if self._add_node(child, item):
                visible_child = True
        # 过滤模式下不显示空目录，避免只剩一堆无内容的文件夹
        if self.filter_fn and node.kind == "folder" and not visible_child:
            return None
        parent_item.addChild(item)
        return item

    def _on_clicked(self, item, col):
        node = self.store.get(item.node_id)
        if node and node.kind != "folder" and self.on_open:
            self.on_open(node.id, node)

    def _on_double_clicked(self, item, col):
        node = self.store.get(item.node_id)
        if node and node.kind != "folder" and self.on_open:
            self.on_open(node.id, node)

    def _on_item_changed(self, item, col):
        if self._loading:
            return
        name = item.text(0)
        for prefix in ("📁 ", "📖 ", "📄 "):
            if name.startswith(prefix):
                name = name[len(prefix):]
                break
        if not name.strip():
            self.refresh()
            return
        self.store.rename(item.node_id, name.strip())

    # ---------- 拖拽移动 ----------
    def dropMimeData(self, parent, index, data, dropAction):
        if parent is None or (self.is_readonly and self.is_readonly()):
            return False
        src_ids = [it.node_id for it in self.selectedItems()]
        if data.hasFormat("application/x-diary-module"):
            module = bytes(data.data("application/x-diary-module")).decode("utf-8")
            node_id = data.data("application/x-diary-node").decode("utf-8")
            if module != self.module and self.on_external_drop:
                ok = self.on_external_drop(node_id, module, parent.node_id)
                if ok:
                    self.refresh()
                return ok
        if not src_ids:
            return False
        target = parent.node_id
        ok_any = False
        for nid in src_ids:
            if self.store.move(nid, target):
                ok_any = True
        if ok_any:
            self.store.save()
            self.refresh()
        return ok_any

    def mimeData(self, items):
        md = QMimeData()
        if items:
            md.setData("application/x-diary-node", items[0].node_id.encode("utf-8"))
            md.setData("application/x-diary-module", self.module.encode("utf-8"))
            md.setText(",".join(i.node_id for i in items))
        return md

    def mimeTypes(self):
        return ["application/x-diary-node", "application/x-diary-module", "text/plain"]

    def flags(self, index):
        base = super().flags(index)
        if index.isValid():
            return base | Qt.ItemIsDragEnabled | Qt.ItemIsDropEnabled
        return base | Qt.ItemIsDropEnabled

    # ---------- 右键菜单 ----------
    def _on_context_menu(self, pos):
        item = self.itemAt(pos)
        menu = QMenu(self)
        node = self.store.get(item.node_id) if item else None

        act_new_folder = menu.addAction("📁 新建目录")
        act_new_file = menu.addAction(
            "📖 新建日记" if self.module == "diary" else "📄 新建文档")
        # 导入目录：日记与文档模块均支持（弹窗选本地目录后整体导入）
        act_import_folder = menu.addAction("📥 导入目录…") if self.on_import_folder else None
        # 文档模块：右键直接导入文件
        act_import = menu.addAction("📥 导入文件到此处") if (
            self.module == "doc" and self.on_import) else None
        menu.addSeparator()
        # 导出目录：仅在右键的是目录节点（或空白/根）时显示；末节点是具体文件时不显示
        is_folder = (node is None) or (node.kind == "folder")
        act_export_folder = menu.addAction("📤 导出目录…") if (
            is_folder and self.on_export_folder) else None
        if node:
            act_rename = menu.addAction("✏️ 重命名")
            act_delete = menu.addAction("🗑 删除")
            act_export = menu.addAction("📤 导出") if (
                self.module == "doc" and node.kind != "folder" and self.on_export) else None
            menu.addSeparator()
            act_move = menu.addAction("↗ 移动到…")
            act_merge = menu.addAction("🔀 合并到…")
        else:
            act_rename = act_delete = act_export = None
            act_move = act_merge = None
        menu.addSeparator()
        act_expand = menu.addAction("展开全部")
        act_collapse = menu.addAction("折叠全部")
        # 预览（只读）模式：禁止一切结构改动，仅保留导出与展开/折叠
        ro = bool(self.is_readonly and self.is_readonly())
        for act in (act_new_folder, act_new_file, act_import_folder,
                    act_import, act_rename, act_delete, act_move, act_merge):
            if act is not None:
                act.setEnabled(not ro)

        chosen = menu.exec_(self.mapToGlobal(pos))
        if chosen is None:
            return
        # 新建/导入的目标层级：右键目录→该目录；右键文件→同级目录；空白处→根目录
        if node:
            parent_id = node.id if node.kind == "folder" else (node.parent or self.store.root)
        else:
            parent_id = self.store.root
        if chosen == act_new_folder:
            dlg = RenameDialog(self, "新建目录", "目录名称：", "")
            if dlg.exec_() == QDialog.Accepted and dlg.value():
                n = self.store.add_folder(dlg.value(), parent_id)
                self.store.save(); self.reveal_node(n.id)
        elif chosen == act_new_file:
            self._create_file(parent_id)
        elif chosen == act_import and act_import:
            self.on_import(parent_id)
        elif chosen == act_import_folder and act_import_folder:
            self.on_import_folder(parent_id)
        elif chosen == act_export_folder and act_export_folder:
            # 右键目录/空白：导出该目录（空白则用根目录）
            self.on_export_folder(parent_id)
        elif chosen == act_export and act_export and node:
            self.on_export(node.id)
        elif chosen == act_rename and node:
            self._rename_dialog(node)
        elif chosen == act_delete and node:
            if QMessageBox.question(self, "确认",
                    "确定删除「%s」及其所有内容？" % node.name,
                    QMessageBox.Yes | QMessageBox.No) == QMessageBox.Yes:
                self.store.delete(node.id)
                self.store.save(); self.refresh()
        elif chosen == act_move and act_move:
            self._move_dialog(node)
        elif chosen == act_merge and act_merge:
            self._merge_dialog(node)
        elif chosen == act_expand:
            self.expandAll()
        elif chosen == act_collapse:
            self.collapseAll()

    def _rename_dialog(self, node):
        """右键重命名：弹出对话框，旧名称预填并全选，直接输入即可覆盖。"""
        if node is None or node.id == self.store.root:
            return
        label = "日期（YYYY-MM-DD）：" if node.kind == "diary" else "名称："
        dlg = RenameDialog(self, "重命名", label, node.name)
        if dlg.exec_() != QDialog.Accepted:
            return
        name = dlg.value()
        if not name or name == node.name:
            return
        if node.kind == "diary":
            try:
                datetime.datetime.strptime(name, "%Y-%m-%d")
            except ValueError:
                QMessageBox.warning(self, "提示",
                                    "日记日期格式应为 YYYY-MM-DD，例如 2026-11-23。")
                return
        if not self.store.rename(node.id, name):
            QMessageBox.warning(self, "提示", "该节点不能重命名。")
            return
        if node.kind == "doc":
            # 文档的树节点名与标题是同一份展示名：同步写回 data["title"]，
            # 否则下次保存（flush_save 会用标题覆盖节点名）会把改名改回去。
            data = dict(node.data or {})
            data["title"] = name
            self.store.set_data(node.id, data)
        self.store.save()
        self.reveal_node(node.id)
        if self.on_rename:
            try:
                self.on_rename(node)
            except Exception:
                pass

    def _create_file(self, parent_id):
        # 注意：TreeStore.add 返回的是 TreeNode 对象，不是 id。
        # 之前直接用返回值当 id（store.get() 拿到 None）导致新建文件时
        # on_tree_open 里 node.data 抛 AttributeError 而报错。
        if self.module == "diary":
            dlg = RenameDialog(self, "新建日记", "日记日期（YYYY-MM-DD）：",
                               datetime.date.today().strftime("%Y-%m-%d"))
            if dlg.exec_() != QDialog.Accepted:
                return
            name = dlg.value()
            if not name:
                return
            try:
                datetime.datetime.strptime(name, "%Y-%m-%d")
            except ValueError:
                QMessageBox.warning(self, "提示",
                                    "日期格式应为 YYYY-MM-DD，例如 2026-11-23。")
                return
            same = self.store.find_by_name(name, "diary")
            if same:
                self.reveal_node(same.id)
                if self.on_open:
                    self.on_open(same.id, same)
                return
            node = self.store.add(name, "diary", parent_id,
                                  {"date": name, "title": "", "content": "",
                                   "content_html": "", "tags": "", "mood": "",
                                   "updatedAt": 0})
        else:
            dlg = RenameDialog(self, "新建文档", "文档名称：", "")
            if dlg.exec_() != QDialog.Accepted:
                return
            name = dlg.value()
            if not name:
                return
            node = self.store.add(name, "doc", parent_id,
                                  {"title": name, "content": "",
                                   "content_html": "", "orig_b64": "", "ext": ".txt"})
        self.store.save(); self.reveal_node(node.id)
        if self.on_open:
            self.on_open(node.id, node)

    def _target_dialog(self, title, exclude_id):
        folders = [n for n in self.store.nodes.values()
                   if n.kind == "folder" and n.id != exclude_id
                   and not self.store.is_descendant(n.id, exclude_id)]
        if not folders:
            QMessageBox.information(self, "提示", "没有可用的目标目录。")
            return None
        from PyQt5.QtWidgets import QDialog, QVBoxLayout, QComboBox, QPushButton, QHBoxLayout
        dlg = QDialog(self); dlg.setWindowTitle(title)
        v = QVBoxLayout(dlg)
        combo = QComboBox()
        for f in folders:
            combo.addItem(" / ".join(self.store.path_of(f.id)), f.id)
        v.addWidget(combo)
        h = QHBoxLayout()
        okb = QPushButton("确定"); okb.clicked.connect(dlg.accept)
        cb = QPushButton("取消"); cb.clicked.connect(dlg.reject)
        h.addWidget(okb); h.addWidget(cb); v.addLayout(h)
        if dlg.exec_() != QDialog.Accepted:
            return None
        return combo.currentData()

    def _move_dialog(self, node):
        target = self._target_dialog("移动「%s」到" % node.name, node.id)
        if not target:
            return
        if self.store.move(node.id, target):
            self.store.save(); self.refresh()
        else:
            QMessageBox.warning(self, "提示", "无法移动到该目录（目标在自身子目录内）。")

    def _merge_dialog(self, node):
        target = self._target_dialog("合并「%s」到" % node.name, node.id)
        if not target:
            return
        ok, msg = self.store.merge(node.id, target)
        if ok:
            self.store.save(); self.refresh()
            QMessageBox.information(self, "完成", msg)
        else:
            QMessageBox.warning(self, "提示", msg)

    def select_node(self, node_id):
        """选中并展开到指定节点。"""
        def walk(item):
            for i in range(item.childCount()):
                ch = item.child(i)
                if getattr(ch, "node_id", None) == node_id:
                    return ch
                found = walk(ch)
                if found:
                    return found
            return None
        target = walk(self.invisibleRootItem())
        if target:
            self.setCurrentItem(target)
            self.scrollToItem(target)
