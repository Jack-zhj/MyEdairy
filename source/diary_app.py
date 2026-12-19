# -*- coding: utf-8 -*-
"""记事本 - Windows 桌面版 (PyQt5)"""
import sys, os, re, json, html, time, hashlib, hmac, secrets, base64, shutil, traceback
import socket, uuid
import configparser
from datetime import datetime, date, timedelta

try:
    from docs_module import (parse_file,
                             export_doc_stream, has_orig, record_has_images)
    DOCS_AVAILABLE = True
except Exception:
    DOCS_AVAILABLE = False

try:
    from tree_model import TreeStore
    from tree_browser import TreeBrowser, RenameDialog
    TREE_AVAILABLE = True
except Exception:
    TREE_AVAILABLE = False

try:
    from md_render import (render_markdown as md_render_markdown,
                           render_code as md_render_code,
                           looks_like_markdown, looks_like_code)
    MD_AVAILABLE = True
except Exception:
    MD_AVAILABLE = False

try:
    import image_support
    from rich_text import RichTextEdit, DiaryDocument, image_format_at
    IMG_AVAILABLE = True
except Exception:
    IMG_AVAILABLE = False

try:
    import html_store
except Exception:                       # 极端情况下退化为不压缩
    class _NoPack(object):
        @staticmethod
        def pack(v): return v or ""
        @staticmethod
        def unpack(v): return v or ""
        @staticmethod
        def is_packed(v): return False
    html_store = _NoPack()

try:
    import vault                          # 单文件加密仓库
    VAULT_AVAILABLE = True
except Exception:
    vault = None
    VAULT_AVAILABLE = False

try:
    import file_assoc                     # .data 文件关联（双击打开）
except Exception:
    file_assoc = None

# 加密仓库运行时状态（仅 main() 真实启动路径启用；测试/自检不启用）
VAULT_PATH = None        # 当前仓库文件绝对路径
VAULT_PWD = None         # 解锁密码（= 登录密码，明文只在内存中）
VAULT_CONFIG = None      # 仓库位置配置文件路径
PENDING_VAULT_PATH = None  # 登录对话框已解锁/已选定的仓库，供 setup_vault_session 直接加载
PENDING_VAULT_PAYLOAD = None  # 登录页解锁时已解密的 payload（复用，避免再次 PBKDF2/解密）

from PyQt5.QtCore import Qt, QTimer, QSize, QEvent, QRectF, QRect
from PyQt5.QtGui import (
    QFont, QIcon, QPainter, QColor, QPixmap, QTextDocument, QTextCursor,
    QTextCharFormat, QTextFormat, QTextImageFormat, QImage,
    QTextTableFormat, QTextTableCellFormat, QTextLength,
    QPainterPath, QLinearGradient
)
from PyQt5.QtWidgets import (
    QApplication, QMainWindow, QWidget, QVBoxLayout, QHBoxLayout, QGridLayout,
    QLabel, QPushButton, QLineEdit, QTextEdit, QListWidget, QListWidgetItem,
    QFileDialog, QMessageBox, QAbstractItemView, QFrame, QScrollArea,
    QColorDialog, QComboBox, QToolButton, QMenu, QWidgetAction,
    QSystemTrayIcon, QAction, QDialog, QStackedWidget, QInputDialog, QTabWidget,
    QSizePolicy, QActionGroup, QProgressBar, QSpinBox, QCheckBox
)
from PyQt5.QtNetwork import QLocalServer, QLocalSocket
from PyQt5.QtPrintSupport import QPrintDialog, QPrinter

APP_NAME = "记事本"
APP_VERSION = "v2.2"
APP_UPDATE_DATE = "2026-12-19"           # 本次版本更新日期（登录后首页、我的信息、登录侧栏展示）
TECH_SUPPORT = "技术支持"                # 顶部菜单栏按钮
TECH_QQ = "联系QQ：1577038926"           # 点击后弹窗内容
# 单实例通信管道名（按用户会话隔离，同一台设备同一用户仅一个实例）
SERVER_NAME = "diary_app_single_instance_v1"
WEEKDAYS = ["星期一", "星期二", "星期三", "星期四", "星期五", "星期六", "星期日"]
WEEK_HEAD = ["一", "二", "三", "四", "五", "六", "日"]
MOODS = ["开心", "平静", "充实", "疲惫", "低落", "烦躁"]
MOOD_COLORS = {
    "开心": "#d98b3a", "平静": "#5aa093", "充实": "#6b8fc0",
    "疲惫": "#9b8a7a", "低落": "#7d84ad", "烦躁": "#c26a63",
}

def app_dir():
    """程序所在目录（exe 或脚本）。

    开发源码收在隐藏的 .source 子目录，运行时数据/交付物仍在项目根目录，
    因此从源码启动时自动回退到上一级目录，保证与 exe 版使用同一个 data。
    """
    if getattr(sys, "frozen", False):
        return os.path.dirname(sys.executable)
    here = os.path.dirname(os.path.abspath(__file__))
    parent = os.path.dirname(here)
    if os.path.basename(here).startswith(".") and os.path.isfile(
            os.path.join(parent, "app.ico")):
        return parent
    return here

def data_dir():
    """数据目录：exe 同目录的 Data 子目录（eDiary 风格）。

    安装根目录只保留 Config.ini、Readme.txt、Papers、Skins、Data、可执行文件；
    日记/文档/附件/账号都收在 Data，退出时明文清除，只留加密仓库与备份。
    同目录不可写时（Program Files）退回 %APPDATA%\\日记本\\Data。
    """
    base = None
    d = app_dir()
    try:
        test = os.path.join(d, ".__write_test__")
        with open(test, "w") as f:
            f.write("")
        os.remove(test)
        base = d
    except (OSError, IOError):
        base = os.environ.get("APPDATA") or os.path.expanduser("~")
        base = os.path.join(base, "日记本")
    target = os.path.join(base, "Data")
    try:
        os.makedirs(target, exist_ok=True)
    except OSError:
        pass
    return target


DATA_DIR = data_dir()   # 安装目录 Data：长期只放加密仓库 .data 与 Backup


def runtime_work_dir():
    """运行时明文工作目录：位于安装目录之外，退出时清空，不污染安装目录。

    优先放在安装目录的同级隐藏目录（同盘，避免 C 盘空间不足）；不可写时
    退回 %LOCALAPPDATA%\\MyEdairy\\Work。源码/构建目录向外退一级，避免把
    工作目录建回项目根。
    """
    base = os.path.abspath(app_dir())
    while os.path.basename(base).lower() in (".source", "dist", "build", ".tmp"):
        parent = os.path.dirname(base)
        if parent == base:
            break
        base = parent
    parent = os.path.dirname(base) or base
    tag = hashlib.md5(base.encode("utf-8")).hexdigest()[:8]
    cand = os.path.join(parent, ".MyEdairy_Work_" + tag)
    try:
        os.makedirs(cand, exist_ok=True)
        probe = os.path.join(cand, ".__write_test__")
        with open(probe, "w") as f:
            f.write("")
        os.remove(probe)
        return cand
    except OSError:
        pass
    fallback = os.path.join(os.environ.get("LOCALAPPDATA")
                            or os.environ.get("TEMP") or os.path.expanduser("~"),
                            "MyEdairy", "Work")
    try:
        os.makedirs(fallback, exist_ok=True)
    except OSError:
        pass
    return fallback


WORK_DIR = runtime_work_dir()   # 明文投影：日记/文档/账号/图片/原文件均在此
ROOT_PAPERS = os.path.join(app_dir(), "Papers")   # eDiary 风格的交换目录（导入/导出用）
SKINS_DIR = os.path.join(app_dir(), "Skins")      # 图标/外观资源
CONFIG_FILE = os.path.join(app_dir(), "Config.ini")  # eDiary 风格的轻量配置
README_FILE = os.path.join(app_dir(), "Readme.txt")
# 以下均为运行时明文，全部落在安装目录之外的工作目录
DATA_FILE = os.path.join(WORK_DIR, "日记数据.json")       # 旧版扁平数据（兼容读取）
DIARY_TREE_FILE = os.path.join(WORK_DIR, "日记目录.json")  # 新版树形数据
DOC_FILE = os.path.join(WORK_DIR, "文档数据.json")         # 旧版文档数据
DOC_TREE_FILE = os.path.join(WORK_DIR, "文档目录.json")    # 新版文档树形数据
TIME_FMT = "%Y-%m-%d"

# 单实例"锁文件"：记录当前活跃实例的 pid 与动态管道名，彻底规避幽灵管道
LOCK_FILE = os.path.join(WORK_DIR, "diary_instance.lock")
# 账号文件：存用户名、密码哈希、密保问题与答案哈希（只在工作目录保留）
ACCOUNT_FILE = os.path.join(WORK_DIR, "account.json")
THEME_FILE = os.path.join(WORK_DIR, "界面配置.json")       # 界面风格记忆
ATTACH_DIR = os.path.join(WORK_DIR, "原文件")              # 大文件外置目录（不再塞进 JSON）
IMAGE_DIR = os.path.join(WORK_DIR, "图片")                 # 正文图片目录（粘贴/插入/导入）
if IMG_AVAILABLE:
    image_support.set_base_dir(WORK_DIR)
# 导入文件时，超过该体积的原始文件不再 base64 内嵌，改为存到 原文件/ 目录
EMBED_LIMIT = 512 * 1024        # 512 KB

# 密保问题库（注册时选择 + 支持自定义）
SECURITY_QUESTIONS = [
    "你母亲的名字是？",
    "你父亲的名字是？",
    "你出生城市的名称是？",
    "你第一只宠物的名字是？",
    "你就读小学的名称是？",
    "你最喜欢的一本书是？",
    "自定义问题…",
]


# ---------- 加密仓库位置（轻量配置：只记路径，不含任何用户数据）----------
def migrate_legacy_layout():
    """旧版散落在 exe 根目录的数据：仓库进 Data，明文进安装目录外的工作目录。

    只迁移用户数据文件/目录，绝不动 app.ico、exe、uninst.exe。
    """
    root = os.path.abspath(app_dir())
    if os.path.normcase(root) in (os.path.normcase(os.path.abspath(DATA_DIR)),
                                  os.path.normcase(os.path.abspath(WORK_DIR))):
        return 0
    moved = 0
    # 仓库（加密文件）进安装目录 Data；明文绝不再落在安装目录
    vault_names = ("我的记事本.data", "我的记事本.edf", "仓库位置.json")
    plain_files = ("account.json", "界面配置.json", "日记数据.json",
                   "日记目录.json", "文档数据.json", "文档目录.json")
    plain_dirs = ("原文件", "图片", "导入前备份")
    protected = {os.path.normcase(os.path.abspath(DATA_DIR)),
                 os.path.normcase(os.path.abspath(WORK_DIR))}
    for name, dst_dir in ([(n, DATA_DIR) for n in vault_names]
                          + [(n, WORK_DIR) for n in plain_files]):
        src = os.path.join(root, name)
        dst = os.path.join(dst_dir, name)
        if os.path.isfile(src) and not os.path.exists(dst):
            try:
                os.makedirs(os.path.dirname(dst), exist_ok=True)
                shutil.move(src, dst)
                moved += 1
            except OSError:
                pass
    for name in plain_dirs:
        src = os.path.join(root, name)
        dst = os.path.join(WORK_DIR, name)
        # 绝不能把工作目录/数据目录自身搬进自己
        if (os.path.isdir(src) and not os.path.exists(dst)
                and os.path.normcase(os.path.abspath(src)) not in protected):
            try:
                os.makedirs(WORK_DIR, exist_ok=True)
                shutil.move(src, dst)
                moved += 1
            except OSError:
                pass
    # 带时间戳的导入前备份目录一并收进工作目录
    try:
        for name in os.listdir(root):
            src = os.path.join(root, name)
            if (name.startswith("导入前备份_") and os.path.isdir(src)
                    and not os.path.exists(os.path.join(WORK_DIR, name))):
                shutil.move(src, os.path.join(WORK_DIR, name))
                moved += 1
    except OSError:
        pass
    return moved


def _read_config_ini(path=None):
    cp = configparser.RawConfigParser()
    try:
        p = path or CONFIG_FILE
        if os.path.isfile(p):
            cp.read(p, encoding="utf-8")
    except Exception:
        pass
    return cp


def vault_config_file():
    """仓库位置写在根目录 Config.ini（eDiary 风格），不再散落 JSON。"""
    return CONFIG_FILE


def load_vault_config():
    """返回已配置的仓库文件路径（不存在返回空串）。兼容旧 仓库位置.json。"""
    global VAULT_CONFIG
    VAULT_CONFIG = vault_config_file()
    p = ""
    cp = _read_config_ini()
    if cp.has_section("Vault"):
        p = cp.get("Vault", "path", fallback="")
    if not p:
        legacy = os.path.join(DATA_DIR, "仓库位置.json")
        try:
            if os.path.isfile(legacy):
                with open(legacy, "r", encoding="utf-8") as f:
                    p = (json.load(f) or {}).get("path", "")
        except Exception:
            pass
    if p and os.path.isfile(p):
        return p
    return ""


def save_vault_config(path, last_user=None):
    """原子写入 Config.ini 的 [Vault] path / last_user；成功后清掉旧 仓库位置.json。"""
    try:
        cp = _read_config_ini()
        if not cp.has_section("Vault"):
            cp.add_section("Vault")
        cp.set("Vault", "path", os.path.abspath(path))
        if last_user is not None:
            cp.set("Vault", "last_user", last_user)
        tmp = CONFIG_FILE + ".tmp"
        with open(tmp, "w", encoding="utf-8") as f:
            cp.write(f)
            f.flush(); os.fsync(f.fileno())
        os.replace(tmp, CONFIG_FILE)
        legacy = os.path.join(DATA_DIR, "仓库位置.json")
        if os.path.isfile(legacy):
            try: os.remove(legacy)
            except OSError: pass
        return True
    except Exception:
        tmp = CONFIG_FILE + ".tmp"
        if os.path.exists(tmp):
            try: os.remove(tmp)
            except OSError: pass
        return False


def load_last_user():
    """本设备上一次登录的用户名（Config.ini 持久保存，退出清除工作目录后仍在）。"""
    cp = _read_config_ini()
    if cp.has_section("Vault"):
        return (cp.get("Vault", "last_user", fallback="") or "").strip()
    return ""


def save_last_user(username):
    """只更新 last_user，不动 path（登录成功时调用，供下次登录默认加载）。"""
    try:
        cp = _read_config_ini()
        if not cp.has_section("Vault"):
            cp.add_section("Vault")
        cp.set("Vault", "last_user", username or "")
        tmp = CONFIG_FILE + ".tmp"
        with open(tmp, "w", encoding="utf-8") as f:
            cp.write(f)
            f.flush(); os.fsync(f.fileno())
        os.replace(tmp, CONFIG_FILE)
        return True
    except Exception:
        return False


def get_local_ip():
    """本机局域网 IP（UDP 探测，不发实际数据；失败回退主机名解析）。"""
    try:
        s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        try:
            s.connect(("8.8.8.8", 80))
            ip = s.getsockname()[0]
        finally:
            s.close()
        return ip
    except Exception:
        try:
            return socket.gethostbyname(socket.gethostname())
        except Exception:
            return "未知"


def get_mac_address():
    """本机 MAC 地址（uuid.getnode；获取失败返回 未知）。"""
    try:
        mac = uuid.getnode()
        return ":".join("%02x" % ((mac >> (8 * i)) & 0xFF)
                        for i in reversed(range(6)))
    except Exception:
        return "未知"


def record_login():
    """登录成功后把本次登录时间与设备名写进账号文件（随仓库持久保存）。"""
    acc = load_account()
    if not acc:
        return
    acc["lastLoginAt"] = int(time.time() * 1000)
    try:
        acc["lastLoginDevice"] = socket.gethostname()
    except Exception:
        acc["lastLoginDevice"] = ""
    try:
        save_account(acc)
    except Exception:
        pass


def ensure_install_layout():
    """启动时补齐 eDiary 风格的安装目录结构并迁移旧配置。"""
    root = app_dir()
    for folder in (DATA_DIR, os.path.join(DATA_DIR, "Backup"),
                   ROOT_PAPERS, SKINS_DIR):
        try:
            os.makedirs(folder, exist_ok=True)
        except OSError:
            pass
    ico = os.path.join(root, "app.ico")
    skin_ico = os.path.join(SKINS_DIR, "app.ico")
    try:
        if os.path.isfile(ico) and not os.path.isfile(skin_ico):
            shutil.copy2(ico, skin_ico)
    except OSError:
        pass
    readme = os.path.join(root, "Readme.txt")
    try:
        if not os.path.isfile(readme):
            with open(readme, "w", encoding="utf-8") as f:
                f.write("记事本（绿色版 / 安装版）\n\n"
                        "Data\\       日记与文档加密仓库及自动备份\n"
                        "Papers\\     本地文件导入 / 导出交换目录\n"
                        "Skins\\      程序图标\n"
                        "Config.ini   仓库位置等轻量配置\n"
                        "双击 .data 仓库文件可直接打开登录页。\n")
    except OSError:
        pass
    # 旧 仓库位置.json → Config.ini
    legacy = os.path.join(DATA_DIR, "仓库位置.json")
    try:
        if os.path.isfile(legacy):
            with open(legacy, "r", encoding="utf-8") as f:
                p = (json.load(f) or {}).get("path", "")
            if p and os.path.isfile(p):
                save_vault_config(p)
            else:
                os.remove(legacy)
    except Exception:
        pass
    ini = os.path.join(root, "Config.ini")
    if not os.path.isfile(ini):
        try:
            cp = configparser.RawConfigParser()
            cp.add_section("Vault")
            cp.set("Vault", "path", os.path.join(DATA_DIR, "我的记事本.data"))
            with open(ini, "w", encoding="utf-8") as f:
                cp.write(f)
        except OSError:
            pass


def purge_plaintext_if_vault():
    """启动门禁：清掉上次遗留的明文投影（工作目录在安装目录之外）。

    安装目录 Data 里的旧版明文由登录成功后 merge_legacy_data() 并入仓库再清除；
    启动阶段没有密码，绝不能先删除，否则可能丢数据。
    已有主实例在运行时（例如用户重复启动、第二个进程等待激活窗口），
    绝不能清理工作目录——否则会把主实例正在使用的图片/日记明文删掉。
    """
    if not VAULT_AVAILABLE:
        return 0
    try:
        old_pid, old_pipe = read_lock()
        if (old_pid and old_pipe and pid_alive(old_pid)
                and int(old_pid) != os.getpid()):
            return 0
    except Exception:
        pass
    try:
        configured = load_vault_config()
        if configured and vault.is_vault(configured):
            return vault.purge_plaintext(WORK_DIR)
    except Exception:
        pass
    return 0


def _merge_legacy_payload(payload):
    """把安装目录 Data 中的旧版明文并进仓库 payload（只补缺，不覆盖新内容）。"""
    try:
        files = payload.setdefault("files", {})
        for name in vault.DATA_FILES:
            if name in files:
                continue
            p = os.path.join(DATA_DIR, name)
            if os.path.isfile(p):
                with open(p, "r", encoding="utf-8") as f:
                    files[name] = f.read()
        dirs = payload.setdefault("dirs", {})
        for d in vault.DATA_DIRS:
            entry = dirs.setdefault(d, {})
            dp = os.path.join(DATA_DIR, d)
            if not os.path.isdir(dp):
                continue
            for fn in os.listdir(dp):
                if fn in entry:
                    continue
                try:
                    with open(os.path.join(dp, fn), "rb") as f:
                        entry[fn] = base64.b64encode(f.read()).decode("ascii")
                except OSError:
                    pass
    except Exception:
        pass
    return payload


def purge_legacy_plaintext():
    """登录成功后清掉安装目录 Data 中的旧版明文，只留 .data 与 Backup。"""
    removed = 0
    try:
        for name in vault.DATA_FILES + ("仓库位置.json", "diary_instance.lock", "错误日志.txt"):
            p = os.path.join(DATA_DIR, name)
            if os.path.isfile(p):
                try:
                    os.remove(p); removed += 1
                except OSError:
                    pass
        for d in vault.DATA_DIRS:
            dp = os.path.join(DATA_DIR, d)
            if os.path.isdir(dp):
                for fn in os.listdir(dp):
                    try:
                        os.remove(os.path.join(dp, fn)); removed += 1
                    except OSError:
                        pass
                try: os.rmdir(dp)
                except OSError: pass
        for name in os.listdir(DATA_DIR):
            if name.startswith("导入前备份_"):
                src = os.path.join(DATA_DIR, name)
                dst = os.path.join(WORK_DIR, name)
                try:
                    if os.path.isdir(src) and not os.path.exists(dst):
                        shutil.move(src, dst)
                    else:
                        shutil.rmtree(src)
                    removed += 1
                except OSError:
                    pass
    except OSError:
        pass
    return removed


def _payload_signature(payload):
    try:
        return json.dumps({"files": payload.get("files") or {},
                           "dirs": payload.get("dirs") or {}},
                          sort_keys=True, ensure_ascii=False)
    except Exception:
        return ""


def merge_legacy_data(payload, password=None, path=None):
    """登录解锁后：把旧明文并入仓库（有密码就回写），再清安装目录明文。"""
    before = _payload_signature(payload)
    _merge_legacy_payload(payload)
    changed = before != _payload_signature(payload)
    if changed and password and path and VAULT_AVAILABLE:
        try:
            vault.save(payload, password, path)
        except Exception:
            changed = False
    purge_legacy_plaintext()
    return changed


def default_vault_path():
    """默认仓库：Data/我的记事本.data（借鉴 eDiary 的 Data 结构）。"""
    return os.path.join(DATA_DIR, vault.VAULT_BASENAME if VAULT_AVAILABLE
                        else "%s.data" % APP_NAME)


def discover_vaults():
    """登录页「日记库」列表：已用仓库优先，其次默认仓库，再扫描程序目录。

    只读取文件头判断是否为有效仓库，不解密内容；对外仅体现路径，
    名称/体积/修改时间在界面上按需展示。
    """
    def is_backup(p):
        # Backup 是自动备份目录，只保留主仓库，不把备份当成正库列出
        head = os.path.basename(os.path.dirname(os.path.abspath(p))).lower()
        return head == vault.BACKUP_SUBDIR.lower() if VAULT_AVAILABLE else head == "backup"

    found = []

    def add(p):
        if not p:
            return
        p = os.path.abspath(p)
        # 配置曾指向 Backup 内的自动备份：不当成正库，改回同级 Data 目录的正库
        if is_backup(p):
            return
        # Windows 大小写不敏感：Data/data 视为同一路径，避免列表重复
        if any(os.path.normcase(x) == os.path.normcase(p) for x in found):
            return
        if os.path.isfile(p) and (not VAULT_AVAILABLE or vault.is_vault(p)):
            found.append(p)

    add(load_vault_config())             # 上次使用的仓库（退出后再次登录默认选中）
    add(default_vault_path())            # 程序目录/Data/我的记事本.data
    for folder in (DATA_DIR, app_dir()):
        try:
            if not os.path.isdir(folder):
                continue
            for fn in sorted(os.listdir(folder)):
                low = fn.lower()
                if low.endswith(".data") or low.endswith(".edf"):
                    add(os.path.join(folder, fn))
        except OSError:
            pass
    # 备份仅用于回滚，不作为可选正库显示
    return found[:8]


# ---------- 密码 / 账号工具（PBKDF2 加盐哈希，绝不存明文）----------
def _hash_secret(text, salt, iterations=120000):
    """PBKDF2-HMAC-SHA256 派生哈希，返回 hex 字符串"""
    dk = hashlib.pbkdf2_hmac(
        "sha256", text.encode("utf-8"), bytes.fromhex(salt), iterations)
    return dk.hex()


def _new_salt():
    return secrets.token_hex(16)


def _norm_answer(s):
    """密保答案归一化：去首尾空格、转小写、压缩内部空白"""
    return " ".join((s or "").strip().lower().split())


def load_account():
    try:
        if os.path.exists(ACCOUNT_FILE):
            with open(ACCOUNT_FILE, "r", encoding="utf-8") as f:
                return json.load(f) or None
    except Exception:
        pass
    # 兼容旧版：账号曾常驻安装目录 Data，首次启动时迁到工作目录
    legacy = os.path.join(DATA_DIR, "account.json")
    try:
        if os.path.isfile(legacy) and not os.path.exists(ACCOUNT_FILE):
            with open(legacy, "r", encoding="utf-8") as f:
                acc = json.load(f) or None
            if isinstance(acc, dict):
                try:
                    save_account(acc)
                    os.remove(legacy)
                except OSError:
                    pass
                return acc
    except Exception:
        pass
    return None


def save_account(acc):
    with open(ACCOUNT_FILE, "w", encoding="utf-8") as f:
        json.dump(acc, f, ensure_ascii=False, indent=2)


def make_account(username, password, question, answer):
    """创建新账号数据（密码与答案各自独立加盐哈希）"""
    pw_salt = _new_salt()
    qa_salt = _new_salt()
    return {
        "username": username.strip(),
        "pw_salt": pw_salt,
        "pw_hash": _hash_secret(password, pw_salt),
        "question": question.strip(),
        "qa_salt": qa_salt,
        "qa_hash": _hash_secret(_norm_answer(answer), qa_salt),
        "createdAt": int(time.time() * 1000),
    }


def verify_password(acc, password):
    """校验密码。账号文件损坏（salt 非 hex / 字段缺失）时返回 False，
    绝不把异常抛到登录流程里导致程序崩溃。用常数时间比较避免时序侧信道。"""
    try:
        if not isinstance(acc, dict) or not acc.get("pw_hash"):
            return False
        return hmac.compare_digest(
            _hash_secret(password or "", acc.get("pw_salt", "")),
            str(acc.get("pw_hash") or ""))
    except (ValueError, TypeError, AttributeError):
        return False


def verify_answer(acc, answer):
    try:
        if not isinstance(acc, dict) or not acc.get("qa_hash"):
            return False
        return hmac.compare_digest(
            _hash_secret(_norm_answer(answer), acc.get("qa_salt", "")),
            str(acc.get("qa_hash") or ""))
    except (ValueError, TypeError, AttributeError):
        return False


def pid_alive(pid):
    """跨平台判断进程是否存活（Windows 用 OpenProcess，其它用 kill(pid,0)）"""
    try:
        if os.name == "nt":
            import ctypes
            PROCESS_QUERY_LIMITED_INFORMATION = 0x1000
            k = ctypes.windll.kernel32
            h = k.OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, False, int(pid))
            if not h:
                return False
            code = ctypes.c_ulong()
            ok = k.GetExitCodeProcess(h, ctypes.byref(code))
            k.CloseHandle(h)
            # STILL_ACTIVE (259) 表示仍在运行
            return bool(ok) and code.value == 259
        else:
            os.kill(int(pid), 0)
            return True
    except Exception:
        return False


def read_lock():
    """读取锁文件，返回 (pid, pipe_name)；无效返回 (None, None)"""
    try:
        with open(LOCK_FILE, "r", encoding="utf-8") as f:
            d = json.load(f)
        return d.get("pid"), d.get("pipe")
    except Exception:
        return None, None


def write_lock(pid, pipe_name):
    try:
        with open(LOCK_FILE, "w", encoding="utf-8") as f:
            json.dump({"pid": pid, "pipe": pipe_name}, f)
    except Exception:
        pass


def clear_lock():
    try:
        if os.path.exists(LOCK_FILE):
            os.remove(LOCK_FILE)
    except Exception:
        pass


# ---------- 旧数据迁移：扁平 JSON -> 树形 ----------
def migrate_diary_tree(store):
    """把旧版 日记数据.json（按日期 key）迁移为树节点。"""
    if not os.path.exists(DATA_FILE):
        return 0
    try:
        with open(DATA_FILE, "r", encoding="utf-8") as f:
            old = json.load(f) or {}
    except Exception:
        return 0
    n = 0
    for key, data in old.items():
        if not isinstance(data, dict):
            continue
        if store.find_by_name(key, "diary", store.root):
            continue
        store.add(key, "diary", store.root, data)
        n += 1
    if n:
        store.save()
    return n


def _safe_name(name, ext=""):
    """把标题清洗成安全的文件名（去掉 Windows 非法字符，保留扩展名）。"""
    keep = re.sub(r'[\\/:*?"<>|\r\n\t]', "_", name or "文件").strip().strip(".")
    keep = keep[:80] or "文件"
    if ext and not keep.lower().endswith(ext.lower()):
        keep += ext
    return keep


def _unique_attach_path(title, ext=""):
    """在 原文件/ 目录下生成不重名的目标路径；目录创建失败返回空串。"""
    try:
        os.makedirs(ATTACH_DIR, exist_ok=True)
    except Exception:
        return ""
    fn = _safe_name(title, ext)
    path = os.path.join(ATTACH_DIR, fn)
    i = 1
    while os.path.exists(path):
        stem, e = os.path.splitext(fn)
        path = os.path.join(ATTACH_DIR, "%s_%d%s" % (stem, i, e))
        i += 1
    return path


def save_attachment(raw, title, ext=""):
    """把原始文件字节写到 原文件/ 目录（重名自动加序号），返回绝对路径；失败返回空串。"""
    path = _unique_attach_path(title, ext)
    if not path:
        return ""
    try:
        tmp = path + ".tmp"
        with open(tmp, "wb") as f:
            f.write(raw)
            f.flush()
            os.fsync(f.fileno())
        os.replace(tmp, path)
        return path
    except Exception:
        return ""


def save_attachment_stream(src_path, title, ext="", task=None):
    """大文件流式外置：分块复制到 原文件/ 目录，绝不把整份文件读进内存。

    与 save_attachment(raw) 的命名/去重规则一致，返回绝对路径；失败返回空串。
    """
    import stream_support as SS
    try:
        os.makedirs(ATTACH_DIR, exist_ok=True)
    except Exception:
        return ""
    fn = _safe_name(title, ext)
    path = os.path.join(ATTACH_DIR, fn)
    i = 1
    while os.path.exists(path):
        stem, e = os.path.splitext(fn)
        path = os.path.join(ATTACH_DIR, "%s_%d%s" % (stem, i, e))
        i += 1
    try:
        SS.stream_copy(src_path, path, task=task, label="保存原文件")
        return path
    except Exception:
        return ""


def _write_b64_file(dst, b64):
    """分块 base64 解码并原子写盘，避免大附件的解码峰值。

    b64 非法或写入失败时抛出异常，不留下半成品文件。
    """
    unit = 768 * 1024
    if isinstance(b64, bytes):
        b64 = b64.decode("ascii")
    tmp = dst + ".tmp"
    try:
        with open(tmp, "wb") as f:
            for i in range(0, len(b64), unit):
                f.write(base64.b64decode(b64[i:i + unit]))
            f.flush()
            os.fsync(f.fileno())
        os.replace(tmp, dst)
    except Exception:
        try:
            if os.path.exists(tmp):
                os.remove(tmp)
        except OSError:
            pass
        raise


def _b64_size(b64):
    """按 base64 文本计算原始字节数（修正末尾 '=' 填充，避免估算偏差）。"""
    if not b64:
        return 0
    if isinstance(b64, bytes):
        b64 = b64.decode("ascii", "ignore")
    n = len(b64) * 3 // 4
    if b64.endswith("=="):
        n -= 2
    elif b64.endswith("="):
        n -= 1
    return max(0, n)


def save_attachment_b64(b64, title, ext=""):
    """把 base64 原始文件分块解码写到 原文件/ 目录（重名自动加序号），失败返回空串。"""
    path = _unique_attach_path(title, ext)
    if not path:
        return ""
    try:
        _write_b64_file(path, b64)
        return path
    except Exception:
        return ""


def human_size(n):
    n = float(n or 0)
    for unit in ("B", "KB", "MB", "GB"):
        if n < 1024 or unit == "GB":
            return ("%.0f %s" % (n, unit)) if unit == "B" else ("%.1f %s" % (n, unit))
        n /= 1024.0
    return "%.1f GB" % n


def migrate_doc_tree(store):
    """把旧版 文档数据.json 迁移为树节点。"""
    if not os.path.exists(DOC_FILE):
        return 0
    try:
        with open(DOC_FILE, "r", encoding="utf-8") as f:
            old = json.load(f) or {}
    except Exception:
        return 0
    n = 0
    for key, data in old.items():
        if not isinstance(data, dict):
            continue
        name = data.get("title") or data.get("name") or key
        if store.find_by_name(name, "doc", store.root):
            continue
        store.add(name, "doc", store.root, data, node_id=key)
        n += 1
    if n:
        store.save()
    return n


# ================= 界面风格：10 套主题 =================
def _hex_rgb(c):
    c = (c or "#000000").lstrip("#")
    if len(c) == 3:
        c = "".join(ch * 2 for ch in c)
    try:
        return tuple(int(c[i:i + 2], 16) for i in (0, 2, 4))
    except Exception:
        return (0, 0, 0)


def _rgb_hex(t):
    return "#%02x%02x%02x" % tuple(max(0, min(255, int(round(v)))) for v in t)


def _mix(c1, c2, t):
    """把颜色 c1 向 c2 混合 t（0~1），用于派生边框/悬停/次级文字等。"""
    a, b = _hex_rgb(c1), _hex_rgb(c2)
    return _rgb_hex([a[i] + (b[i] - a[i]) * t for i in range(3)])


def _palette(dark, bg, root, panel, text, accent, title_a, title_b, nav_a, nav_b,
             danger="#c0392b", today="#c02020"):
    """由少量基础色派生整套配色，保证 10 套风格层次统一、对比度可用。"""
    if dark:
        p = {
            "app": bg, "root": root, "panel": panel, "text": text, "accent": accent,
            "titleA": title_a, "titleB": title_b, "navA": nav_a, "navB": nav_b,
            "rootLine": _mix(root, "#ffffff", 0.20),
            "strong": _mix(text, "#ffffff", 0.30),
            "sub": _mix(text, panel, 0.38),
            "sub2": _mix(text, panel, 0.24),
            "line": _mix(panel, "#ffffff", 0.18),
            "line2": _mix(panel, "#ffffff", 0.12),
            "lineSoft": _mix(panel, "#ffffff", 0.08),
            "focus": _mix(accent, "#ffffff", 0.28),
            "link": _mix(accent, "#ffffff", 0.32),
            "hover": _mix(panel, "#ffffff", 0.10),
            "hoverSoft": _mix(panel, accent, 0.30),
            "selBg": _mix(panel, accent, 0.36),
            "bar": _mix(panel, "#000000", 0.18),
            "soft": _mix(panel, "#000000", 0.12),
            "toolbar": _mix(panel, "#000000", 0.16),
            "btnLine": _mix(panel, "#ffffff", 0.24),
            "disabled": _mix(text, panel, 0.55),
            "scrollBg": _mix(panel, "#000000", 0.10),
            "ovCard": _mix(panel, "#ffffff", 0.06),
            "ovPrimary": accent,
            "ovRecentLine": _mix(panel, "#ffffff", 0.08),
            "dangerBg": _mix(panel, danger, 0.35),
            "dangerLine": _mix(panel, danger, 0.55),
        }
    else:
        p = {
            "app": bg, "root": root, "panel": panel, "text": text, "accent": accent,
            "titleA": title_a, "titleB": title_b, "navA": nav_a, "navB": nav_b,
            "rootLine": _mix(root, text, 0.30),
            "strong": _mix(text, "#000000", 0.18),
            "sub": _mix(text, panel, 0.45),
            "sub2": _mix(text, panel, 0.30),
            "line": _mix(panel, text, 0.22),
            "line2": _mix(panel, text, 0.14),
            "lineSoft": _mix(panel, text, 0.09),
            "focus": _mix(accent, "#ffffff", 0.18),
            "link": _mix(accent, "#000000", 0.22),
            "hover": _mix(panel, accent, 0.09),
            "hoverSoft": _mix(panel, accent, 0.16),
            "selBg": _mix(panel, accent, 0.22),
            "bar": _mix(panel, accent, 0.06),
            "soft": _mix(panel, accent, 0.04),
            "toolbar": _mix(panel, accent, 0.03),
            "btnLine": _mix(panel, text, 0.32),
            "disabled": _mix(text, panel, 0.55),
            "scrollBg": _mix(panel, accent, 0.05),
            "ovCard": _mix(panel, accent, 0.05),
            "ovPrimary": _mix(accent, "#000000", 0.12),
            "ovRecentLine": _mix(panel, accent, 0.07),
            "dangerBg": _mix(panel, danger, 0.10),
            "dangerLine": _mix(panel, danger, 0.45),
        }
    p["on"] = "#ffffff"
    p["titleFg"] = "#ffffff"
    # 标题栏 / 图标栏文字：只掺入极少量底色，保证在中浅色条上依然清晰
    p["winFg"] = _mix("#ffffff", title_b, 0.12)
    p["navFg"] = _mix("#ffffff", nav_b, 0.14)
    p["danger"] = danger
    p["today"] = today
    return p


THEMES = {}
THEME_NAMES = []      # [(key, 显示名), ...] 按菜单顺序


def _theme(key, label, **kw):
    THEMES[key] = _palette(**kw)
    THEME_NAMES.append((key, label))


# ===================== 10 套浅色风格（全部明亮，无深色底） =====================
# 说明：bg 为主区底色、root 为外框、panel 为卡片/正文底、text 为正文色、
# accent 为强调色（选中/主按钮）、title_*/nav_* 为标题栏与图标栏渐变。

# 1 经典蓝（eDiary 原版配色）
_theme("classic", "经典蓝（eDiary）", dark=False,
       bg="#dbe7f2", root="#f5f9fd", panel="#ffffff", text="#1b3a52", accent="#316ac5",
       title_a="#4f93c4", title_b="#2b6c98", nav_a="#3b88b4", nav_b="#22648c")
# 2 雾霭蓝（浅紫蓝）
_theme("midnight", "雾霭蓝", dark=False,
       bg="#e6e9f6", root="#f7f8fd", panel="#ffffff", text="#303a55", accent="#5a6fb8",
       title_a="#9aa7dd", title_b="#6574b4", nav_a="#8b98ce", nav_b="#5d6da8")
# 3 薄荷绿
_theme("ink", "薄荷绿", dark=False,
       bg="#ddf0e7", root="#f5fbf8", panel="#ffffff", text="#23403a", accent="#279570",
       title_a="#4dbc97", title_b="#2b9c78", nav_a="#3eb18c", nav_b="#248d6f")
# 4 奶霜白（奶白米色）
_theme("sunrise", "奶霜白", dark=False,
       bg="#f4eee4", root="#fcfaf5", panel="#fffefb", text="#46403a", accent="#a8834f",
       title_a="#d3b795", title_b="#ab8d68", nav_a="#c1a37e", nav_b="#9b8060")
# 5 竹青绿
_theme("bamboo", "竹青绿", dark=False,
       bg="#e4eddc", root="#f8fbf3", panel="#ffffff", text="#2f3f2c", accent="#57894f",
       title_a="#8fbc83", title_b="#5f8a53", nav_a="#74a369", nav_b="#527c48")
# 6 藕荷紫
_theme("lilac", "藕荷紫", dark=False,
       bg="#eae4f4", root="#faf8fe", panel="#ffffff", text="#3c3350", accent="#7a5ea8",
       title_a="#b39ad9", title_b="#8268ab", nav_a="#9a7fbb", nav_b="#775f97")
# 7 樱花粉
_theme("rose", "樱花粉", dark=False,
       bg="#f8e6ea", root="#fdf8f9", panel="#ffffff", text="#4a2f33", accent="#c05c76",
       title_a="#e7a6b7", title_b="#bd6279", nav_a="#d1849a", nav_b="#b05a70")
# 8 云雾灰
_theme("graphite", "云雾灰", dark=False,
       bg="#e9ebef", root="#f7f8fa", panel="#ffffff", text="#2f353c", accent="#5b7183",
       title_a="#a3b3c1", title_b="#6d8292", nav_a="#8b9cae", nav_b="#617585")
# 9 海盐青
_theme("teal", "海盐青", dark=False,
       bg="#dceef2", root="#f5fbfc", panel="#ffffff", text="#1e3a3f", accent="#2f8f9d",
       title_a="#74c4d0", title_b="#348a96", nav_a="#4ea7b4", nav_b="#2c7d8a")
# 10 杏暖橙
_theme("coffee", "杏暖橙", dark=False,
       bg="#f9e8d6", root="#fdf8f1", panel="#fffefb", text="#4a3a2b", accent="#cc7f37",
       title_a="#f0bc88", title_b="#c98644", nav_a="#dfa166", nav_b="#b87f45")

DEFAULT_THEME = "classic"


def theme_label(key):
    for k, name in THEME_NAMES:
        if k == key:
            return name
    return THEME_NAMES[0][1]


STYLE_TEMPLATE = """
/* ================= 主题化 QSS（颜色由占位符注入） ================= */
QWidget{font-family:'Microsoft YaHei',sans-serif;font-size:16px;font-weight:500;color:$text;}
QMainWindow{background:$app;}
QDialog{background:$root;}
QMessageBox{background:$panel;}
QMessageBox QLabel{color:$text;}
/* 通用控件（深色主题下避免残留浅色原生态） */
QPushButton{background:$panel;color:$text;border:1px solid $btnLine;border-radius:3px;
    padding:5px 12px;font-weight:600;}
QPushButton:hover{background:$hover;}
QPushButton:pressed{background:$selBg;}
QPushButton:disabled{color:$disabled;background:$soft;}
QLineEdit{background:$panel;color:$text;border:1px solid $line;border-radius:3px;
    padding:5px 8px;selection-background-color:$accent;selection-color:$on;}
QTextEdit{background:$panel;color:$text;selection-background-color:$accent;selection-color:$on;}
QComboBox{background:$panel;color:$text;border:1px solid $line;border-radius:3px;padding:4px 8px;}
QComboBox::drop-down{border:none;width:18px;}
QComboBox QAbstractItemView{background:$panel;color:$text;border:1px solid $line;
    font-family:'Microsoft YaHei';font-size:13px;font-weight:500;
    selection-background-color:$accent;selection-color:$on;outline:none;}
QComboBox QAbstractItemView::item{min-height:22px;padding:2px 8px;}
QAbstractItemView{background:$panel;color:$text;selection-background-color:$accent;
    selection-color:$on;}
QTabWidget::pane{border:1px solid $line;background:$panel;}
QTabBar::tab{background:$bar;color:$text;border:1px solid $line;border-bottom:none;
    padding:6px 16px;margin-right:2px;}
QTabBar::tab:selected{background:$panel;color:$strong;font-weight:600;}
QToolTip{background:$panel;color:$text;border:1px solid $line;padding:4px 6px;}
/* 输入/重命名对话框：加大字号与行高，避免文字被裁切而看不清 */
QLabel#dlgTip{font-size:13px;color:$sub;}
QLineEdit#renameInput{font-size:15px;padding:7px 10px;background:$panel;color:$text;
    border:1px solid $line;border-radius:4px;
    selection-background-color:$accent;selection-color:$on;}
QLineEdit#renameInput:focus{border-color:$focus;}
QPushButton#primary{background:$accent;color:$on;border:1px solid $accent;border-radius:4px;
    padding:6px 16px;font-weight:600;}
QPushButton#primary:hover{background:$link;border-color:$link;}
QInputDialog{background:$panel;}
QInputDialog QLabel{color:$text;font-size:13px;}
QInputDialog QLineEdit{font-size:15px;padding:7px 10px;min-height:22px;}
QInputDialog QPushButton{min-width:72px;}
/* 控件内就地编辑（若某些控件仍启用）：取消纵向内边距防止文字被行高裁掉 */
QAbstractItemView QLineEdit{padding:0 4px;font-size:13px;}
QScrollArea{background:transparent;border:none;}
QScrollArea > QWidget > QWidget{background:transparent;}
#root{background:$root;border:1px solid $rootLine;}

/* 自绘标题栏 */
#titleBar{background:qlineargradient(x1:0,y1:0,x2:0,y2:1,stop:0 $titleA,stop:1 $titleB);}
#titleText{color:$titleFg;font-size:13px;font-weight:600;}
QPushButton#winBtn{border:none;background:transparent;color:$winFg;font-size:16px;
    min-width:32px;max-width:32px;min-height:24px;
    font-family:'Microsoft YaHei',sans-serif;}
QPushButton#winBtn:hover{background:rgba(255,255,255,0.22);color:$titleFg;}
QPushButton#winClose{border:none;background:transparent;color:$winFg;font-size:13px;
    min-width:32px;max-width:32px;min-height:24px;}
QPushButton#winClose:hover{background:#c0392b;color:#ffffff;}

/* 菜单栏 */
#menuBar{background:$bar;border-bottom:1px solid $line;}
QPushButton#menuBtn{border:none;background:transparent;color:$strong;font-size:13px;
    padding:5px 12px;}
QPushButton#menuBtn:hover{background:$hoverSoft;}
QPushButton#menuBtn:pressed{background:$selBg;}
QPushButton#menuBtn::menu-indicator{image:none;width:0;}
#menuHint{font-size:11px;color:$sub;}
QMenu{background:$panel;border:1px solid $btnLine;padding:4px 0;}
QMenu::item{padding:5px 26px 5px 22px;color:$strong;}
QMenu::item:selected{background:$accent;color:$on;}
QMenu::item:disabled{color:$disabled;}
QMenu::separator{height:1px;background:$lineSoft;margin:4px 8px;}

/* 左侧图标导航（深色竖排） */
#iconBar{background:qlineargradient(x1:0,y1:0,x2:0,y2:1,stop:0 $navA,stop:1 $navB);}
QPushButton#navItem{border:none;background:transparent;color:$navFg;font-size:11px;
    padding:6px 0;border-radius:8px;}
QPushButton#navItem:hover{background:rgba(255,255,255,0.12);color:$titleFg;}
QPushButton#navItem:checked{background:rgba(255,255,255,0.24);color:$titleFg;font-weight:600;}

/* 左侧面板 */
#sidebar{background:$soft;border-right:1px solid $line;}
#calLabel{font-size:13px;font-weight:600;color:$strong;}
QPushButton#nav{border:1px solid $line;background:$panel;color:$link;font-size:14px;
    border-radius:3px;min-width:22px;max-width:22px;min-height:20px;max-height:20px;}
QPushButton#nav:hover{background:$hover;border-color:$focus;}
QLabel#wd{background:$selBg;border:1px solid $line2;color:$link;font-size:11px;
    qproperty-alignment:AlignCenter;padding:1px 0;}
/* 日期盘（eDiary 风格，紧凑） */
#calHead{background:transparent;}
#calPanel{background:$panel;border:1px solid $line;border-radius:3px;}
QLabel#wd{background:$selBg;color:$link;font-size:12px;
    qproperty-alignment:AlignCenter;padding:2px 0;}
QPushButton#calToday{border:1px solid $line;background:$panel;color:$link;font-size:12px;
    border-radius:3px;min-width:30px;max-height:20px;padding:0 4px;}
QPushButton#calToday:hover{background:$hover;border-color:$focus;}
QPushButton#day{border:1px solid transparent;background:transparent;color:$text;font-size:13px;border-radius:0;}
QPushButton#day:hover{background:$hoverSoft;}
QPushButton#day[today="true"]{color:$today;font-weight:700;border:1px solid $today;}
QPushButton#day[selected="true"]{background:$accent;color:$on;font-weight:700;border:1px solid $accent;}
QPushButton#dayOther{border:none;background:transparent;color:$disabled;font-size:12px;border-radius:0;}
QPushButton#dayOther:hover{background:$hoverSoft;color:$sub;}
#listHead{font-size:12px;color:$sub2;font-weight:600;}
QLineEdit#search{padding:6px 9px;border:1px solid $line;border-radius:3px;background:$panel;
    color:$text;}
QLineEdit#search:focus{border-color:$focus;}

/* 树形目录 */
QTreeWidget#diaryTree,QTreeWidget#docTree{background:$panel;border:1px solid $line;
    border-radius:2px;color:$text;}
QTreeWidget#diaryTree::item,QTreeWidget#docTree::item{padding:2px 2px;}
QTreeWidget#diaryTree::item:selected,QTreeWidget#docTree::item:selected{background:$accent;color:$on;}
QTreeWidget#diaryTree::item:hover,QTreeWidget#docTree::item:hover{background:$hoverSoft;}

/* 编辑器工具栏与控件 */
#editorToolbar{background:$toolbar;border-bottom:1px solid $line2;}
#dateTitle{font-size:15px;font-weight:600;color:$strong;}
#dateWeek{font-size:12px;color:$sub;}
#saveState{font-size:12px;color:$sub;}
QPushButton#tool{border:1px solid $btnLine;background:$panel;border-radius:3px;
    padding:5px 11px;color:$link;}
QPushButton#tool:hover{background:$hover;border-color:$focus;}
QPushButton#toolDanger{border:1px solid $btnLine;background:$panel;border-radius:3px;
    padding:5px 11px;color:$link;}
QPushButton#toolDanger:hover{background:$dangerBg;border-color:$dangerLine;color:$danger;}
QPushButton#iconBtn{border:1px solid transparent;background:transparent;color:$sub2;
    font-size:14px;min-width:28px;max-width:28px;min-height:24px;border-radius:3px;}
QPushButton#iconBtn:hover{background:$hover;color:$link;}
QPushButton#modeBtn{border:1px solid $btnLine;background:$panel;border-radius:3px;
    color:$link;font-size:12px;padding:4px 11px;}
QPushButton#modeBtn:checked{background:$selBg;border-color:$focus;color:$strong;font-weight:600;}
QPushButton#modeBtn:hover{border-color:$focus;}
#fieldLabel{font-size:12px;color:$sub2;}
#fmtBar{background:$soft;border:1px solid $line2;border-radius:3px;}
QPushButton#fmtBtnBold,QPushButton#fmtBtnItalic,QPushButton#fmtBtnUnderline,
QPushButton#fmtColor,QPushButton#fmtBg,QPushButton#fmtBrush,QPushButton#fmtClear,
QPushButton#fmtMd,QPushButton#fmtCode,QPushButton#fmtImg,QPushButton#fmtTable{
    border:1px solid transparent;background:transparent;color:$text;border-radius:3px;
    min-width:26px;min-height:24px;font-size:13px;padding:1px 5px;}
QPushButton#fmtBtnBold{font-weight:700;font-size:14px;}
QPushButton#fmtBtnItalic{font-style:italic;font-size:14px;}
QPushButton#fmtBtnUnderline{text-decoration:underline;font-size:14px;}
QPushButton#fmtColor{color:$danger;font-weight:700;font-size:15px;}
QPushButton#fmtBg{color:$link;font-size:15px;}
QPushButton#fmtBrush{font-size:14px;}
QPushButton#fmtClear{font-size:11px;color:$sub2;}
QPushButton#fmtMd{font-size:11px;font-weight:600;padding:1px 8px;}
QPushButton#fmtCode{font-size:11px;color:$sub2;padding:1px 8px;}
QPushButton#fmtImg{font-size:11px;color:$link;padding:1px 8px;}
QPushButton#fmtTable{font-size:11px;color:$link;padding:1px 8px;}
QPushButton#fmtBtnBold:hover,QPushButton#fmtBtnItalic:hover,QPushButton#fmtBtnUnderline:hover,
QPushButton#fmtColor:hover,QPushButton#fmtBg:hover,QPushButton#fmtBrush:hover,QPushButton#fmtClear:hover,
QPushButton#fmtMd:hover,QPushButton#fmtCode:hover,QPushButton#fmtImg:hover,
QPushButton#fmtTable:hover{
    background:$hoverSoft;}
QPushButton#fmtBtnBold:checked,QPushButton#fmtBtnItalic:checked,
QPushButton#fmtBtnUnderline:checked,QPushButton#fmtBrush:checked,
QPushButton#fmtMd:checked{background:$accent;color:$on;border-color:$accent;}
QComboBox#fmtCombo{border:1px solid $line;border-radius:3px;background:$panel;color:$text;
    padding:2px 5px;min-width:50px;}
QLineEdit#title{border:none;border-bottom:1px solid $line2;background:transparent;
    font-size:22px;font-weight:600;padding:5px 0 10px;color:$strong;}
QLineEdit#title:focus{border-bottom-color:$focus;}
QLineEdit#tags{border:none;border-bottom:1px dashed $line2;background:transparent;
    font-size:13px;padding:5px 0;color:$text;}
QLineEdit#tags:focus{border-bottom-color:$focus;}
QTextEdit#content{border:none;background:transparent;font-size:15px;line-height:180%;
    color:$text;selection-background-color:$accent;selection-color:$on;}
#footer{font-size:11px;color:$sub;}
#emptyTip{font-size:12px;color:$sub;qproperty-alignment:AlignCenter;}
QScrollBar:vertical{width:12px;background:$scrollBg;border-left:1px solid $lineSoft;}
QScrollBar::handle:vertical{background:$line2;border-radius:2px;min-height:24px;}
QScrollBar::handle:vertical:hover{background:$line;}
QScrollBar::add-line:vertical,QScrollBar::sub-line:vertical{height:0;}
QScrollBar:horizontal{height:10px;background:$scrollBg;}
QScrollBar::handle:horizontal{background:$line2;border-radius:2px;min-width:24px;}
QScrollBar::add-line:horizontal,QScrollBar::sub-line:horizontal{width:0;}

/* 对话框 / 弹窗通用 */
QLabel#dlgTitle{font-size:16px;font-weight:600;color:$strong;}
QLabel#dlgHint{font-size:12px;color:$sub;}
QLineEdit#pwInput{border:1px solid $line;border-radius:4px;background:$panel;color:$text;
    padding:8px 10px;font-size:14px;}
QLineEdit#pwInput:focus{border-color:$focus;}
QPushButton#dlgPrimary{background:$accent;color:$on;border:none;border-radius:4px;
    padding:7px 22px;font-size:13px;font-weight:600;}
QPushButton#dlgPrimary:hover{background:$focus;}
QPushButton#dlgPrimary:disabled{background:$line2;color:$disabled;}
QPushButton#dlgGhost{background:$panel;border:1px solid $btnLine;border-radius:4px;
    color:$link;padding:7px 22px;font-size:13px;}
QPushButton#dlgGhost:hover{background:$hover;border-color:$focus;}
QPushButton#pwEye{border:none;background:transparent;color:$sub;font-size:14px;padding:0 4px;}
QPushButton#pwEye:hover{color:$link;}
QCheckBox{color:$text;}
QProgressBar{border:1px solid $line;border-radius:3px;background:$panel;text-align:center;
    color:$text;height:14px;}
QProgressBar::chunk{background:$accent;border-radius:2px;}

/* 旧模块导航（保留兼容） */
#moduleNav{background:$bar;border-radius:3px;padding:2px;}
QPushButton#moduleBtn{border:none;background:transparent;color:$sub2;border-radius:3px;
    padding:7px 12px;font-size:13px;text-align:left;}
QPushButton#moduleBtn:checked{background:$panel;color:$link;font-weight:600;}
QPushButton#moduleBtn:hover{color:$link;}

/* 旧「我的信息」入口（保留兼容） */
QPushButton#myInfo{border:1px solid $line;background:$panel;border-radius:3px;
    text-align:left;padding:8px 12px;color:$link;font-size:13px;}
QPushButton#myInfo:hover{border-color:$focus;}

/* 小工具按钮 */
QPushButton#miniTool{border:1px solid $btnLine;background:$panel;border-radius:3px;
    color:$link;font-size:12px;padding:3px 8px;}
QPushButton#miniTool:hover{background:$hover;border-color:$focus;}

/* 首页概览 */
#overview{background:$panel;}
#ovTitle{font-size:22px;font-weight:600;color:$strong;}
#ovDate{font-size:13px;color:$sub;}
#ovCard{background:$ovCard;border:1px solid $line2;border-radius:6px;}
#ovNum{font-size:24px;font-weight:700;color:$link;}
#ovCap{font-size:12px;color:$sub;}
QPushButton#ovPrimary{background:$ovPrimary;border:none;border-radius:3px;color:$on;
    padding:8px 18px;font-size:13px;font-weight:600;}
QPushButton#ovPrimary:hover{background:$focus;}
QPushButton#ovGhost{background:$panel;border:1px solid $btnLine;border-radius:3px;
    color:$link;padding:8px 18px;font-size:13px;}
QPushButton#ovGhost:hover{background:$hover;}
#ovSub{font-size:13px;font-weight:600;color:$strong;}
QListWidget{background:$panel;border:1px solid $line2;color:$text;}
QListWidget#ovRecent{border:1px solid $line2;background:$panel;}
QListWidget#ovRecent::item{padding:7px 8px;border-bottom:1px solid $ovRecentLine;color:$text;}
QListWidget#ovRecent::item:hover{background:$hover;}
QListWidget#ovRecent::item:selected{background:$accent;color:$on;}
"""


# ---------- 全界面字体：微软雅黑 12 号 ----------
# 12 号（pointSize=12）在 96dpi 下等于 16 CSS px。历史实现按 0.92 比例
# 缩小到 11~12px，界面文字偏小偏细；现在统一为 16px + 中等字重，
# 仅大标题/统计数字（原始 >=20px）保留 22px 以维持视觉层级。
UI_FONT_FAMILY = "Microsoft YaHei"
UI_FONT_PT = 12
UI_FONT_PX = 16
UI_LARGE_PX = 22
UI_FONT_WEIGHT = 500          # QSS: 500=Medium，解决「字体太细」


def apply_ui_font(app):
    """应用统一界面字体；主程序与离屏自检共用，避免两处字体不一致。"""
    f = QFont(UI_FONT_FAMILY, UI_FONT_PT)
    f.setWeight(QFont.Medium)
    app.setFont(f)
    return f


def scale_fonts(css, base=UI_FONT_PX, large=UI_LARGE_PX):
    """把 QSS 中所有 font-size 统一为微软雅黑 12 号（16px）。

    只改一处即可整体调节界面字号，无需逐条修改样式表。
    刻意放大的标题/统计数字（>=20px）归一为 large，其余全部为 base。
    """
    def rep(m):
        n = int(m.group(1))
        return "font-size:%dpx" % (large if n >= 20 else base)
    return re.sub(r"font-size:(\d+)px", rep, css)


# 提醒/确认弹窗字体：系统默认偏大，单独缩小为 13px（在 scale_fonts 之后追加，
# 不会再被统一放大）。覆盖创建仓库、完成提示、警告等所有信息弹窗。
MSG_BOX_STYLE = """
QMessageBox{font-family:'Microsoft YaHei';font-size:13px;}
QMessageBox QLabel{font-family:'Microsoft YaHei';font-size:13px;font-weight:400;}
QMessageBox QPushButton{font-family:'Microsoft YaHei';font-size:13px;
    min-width:78px;min-height:24px;padding:5px 14px;}
"""

# 日期盘样式在 scale_fonts 之后追加：字号固定为 5~10pt，不随全局 16px 放大。
# 关键：37px 宽的日期按钮里两位数（10~31）若字号过大会在 150% DPI 下重叠/裁切；
# 日期盘刻意比全局界面小一号，确保选中蓝底和红色今日框完整显示。
CALENDAR_STYLE = """
QLabel#calLabel{font-size:8pt;}
QPushButton#calToday{font-size:7pt;min-height:18px;max-height:22px;padding:0 4px;}
QPushButton#nav{font-size:7pt;min-height:18px;max-height:22px;}
QLabel#wd{font-size:6pt;padding:1px 0;}
QPushButton#day,QPushButton#dayOther{font-size:5pt;padding:0px;border-radius:0;}
QPushButton#dayBlank{border:none;background:transparent;}
"""

PX_TO_PT = 0.75          # 1 CSS px = 0.75pt（96dpi 基准）
_CSS_PX_RE = re.compile(r"(?<![\w.])(-?\d+(?:\.\d+)?)px\b")
_STYLE_SEG_RE = re.compile(
    r"<style\b[^>]*>.*?</style>|style\s*=\s*\"[^\"]*\"|style\s*=\s*'[^']*'",
    re.I | re.S)


def html_for_print(html_text):
    """把富文本 HTML 里以 px 为单位的尺寸换算成 pt，供高分辨率打印使用。

    Qt 在 QPrinter.HighResolution（常见 1200dpi）下会把 CSS 的 "14px"
    当成 14 个设备像素，而不是 96dpi 的逻辑像素：正文被印成约 0.7pt，
    几乎看不见；而打印模板里的标题/元信息用的是默认 pt 字号，于是出现
    「标题巨大、正文缩成一团、大片留白」的错版。按 1px=0.75pt 换算后，
    屏幕上观感不变，纸上标题与正文恢复为一致的字号体系。
    图片 <img width=N> 由 Qt 自行按 DPI 缩放，不受影响。
    """
    if not html_text:
        return html_text

    def rep(m):
        v = float(m.group(1))
        return "0pt" if v == 0 else ("%gpt" % (v * PX_TO_PT))

    # 只处理 <style> 块与 style="..." 属性里的 CSS 数值（字号、外边距、
    # 内边距、缩进、行高等），不动正文文字、图片 src/base64 数据，也不动
    # <img width="640"> 这类无单位属性。
    return _STYLE_SEG_RE.sub(lambda m: _CSS_PX_RE.sub(rep, m.group(0)), html_text)


_STYLE_CACHE = {}


def build_style(key):
    """按主题 key 生成完整 QSS（$token 替换，长键优先避免前缀冲突）。

    结果按 key 缓存：主题切换不再重复做 10 次字符串替换和字号正则，
    避免大文档下无谓的样式重建开销。
    """
    cached = _STYLE_CACHE.get(key)
    if cached is not None:
        return cached
    pal = THEMES.get(key) or THEMES[DEFAULT_THEME]
    css = STYLE_TEMPLATE
    for k in sorted(pal, key=len, reverse=True):
        css = css.replace("$" + k, pal[k])
    css = scale_fonts(css)
    css += MSG_BOX_STYLE            # 提醒弹窗：单独缩小字号（缩放之后再追加）
    css += CALENDAR_STYLE           # 日期盘：紧凑字号，不跟随全局 16px，避免拥挤/裁切
    _STYLE_CACHE[key] = css
    return css


def load_theme_key():
    try:
        if os.path.exists(THEME_FILE):
            with open(THEME_FILE, "r", encoding="utf-8") as f:
                k = (json.load(f) or {}).get("theme")
            if k in THEMES:
                return k
    except Exception:
        pass
    return DEFAULT_THEME


def load_ui_config():
    """读取界面配置（主题 + 正文显示字体偏好），缺省时给默认值。"""
    cfg = {}
    try:
        if os.path.exists(THEME_FILE):
            with open(THEME_FILE, "r", encoding="utf-8") as f:
                cfg = json.load(f) or {}
    except Exception:
        cfg = {}
    return {
        "theme": cfg.get("theme") if cfg.get("theme") in THEMES else DEFAULT_THEME,
        "font_family": cfg.get("font_family") or "",
        "font_size": int(cfg["font_size"]) if str(cfg.get("font_size", "")).isdigit() else 0,
    }


def save_ui_config(theme=None, font_family=None, font_size=None):
    """合并保存界面配置：未提供的字段保持原值（主题切换 / 字体调整互不覆盖）。"""
    try:
        cfg = {}
        if os.path.exists(THEME_FILE):
            try:
                with open(THEME_FILE, "r", encoding="utf-8") as f:
                    cfg = json.load(f) or {}
            except Exception:
                cfg = {}
        if theme is not None:
            cfg["theme"] = theme
        if font_family is not None:
            cfg["font_family"] = font_family
        if font_size is not None:
            cfg["font_size"] = font_size
        tmp = THEME_FILE + ".tmp"
        with open(tmp, "w", encoding="utf-8") as f:
            json.dump(cfg, f, ensure_ascii=False, indent=2)
        os.replace(tmp, THEME_FILE)
    except Exception:
        pass


def save_theme_key(key):
    save_ui_config(theme=key)


# 内容区显示字体：默认跟随界面（微软雅黑），可选字号档位（最小 8 号）
DISPLAY_FONT_SIZES = [8, 9, 10, 11, 12, 13, 14, 16, 18, 20, 22, 26, 30]
DISPLAY_FONT_DEFAULT = 14


CURRENT_THEME = load_theme_key()
STYLE = build_style(CURRENT_THEME)



class TitleBar(QWidget):
    """无边框窗口的自绘标题栏：支持拖动窗口、双击切换全屏。"""

    def __init__(self, parent=None):
        super().__init__(parent)
        self.setObjectName("titleBar")
        # 自定义 QWidget 子类必须开启 styled background，QSS 的背景渐变才会绘制
        self.setAttribute(Qt.WA_StyledBackground, True)
        self.setFixedHeight(36)
        self._drag = None

    def _can_drag(self):
        """最大化 / 全屏时窗口固定在屏幕，不允许拖动；普通状态才允许。"""
        w = self.window()
        if w is None:
            return False
        try:
            return not (w.isMaximized() or w.isFullScreen())
        except Exception:
            return True

    def mousePressEvent(self, e):
        if e.button() == Qt.LeftButton and self._can_drag():
            self._drag = e.globalPos() - self.window().frameGeometry().topLeft()
            e.accept()
        else:
            super().mousePressEvent(e)

    def mouseMoveEvent(self, e):
        if self._drag is not None and (e.buttons() & Qt.LeftButton) and self._can_drag():
            self.window().move(e.globalPos() - self._drag)
            e.accept()

    def mouseReleaseEvent(self, e):
        self._drag = None
        super().mouseReleaseEvent(e)

    def mouseDoubleClickEvent(self, e):
        w = self.window()
        if w is not None and hasattr(w, "toggle_fullscreen"):
            w.toggle_fullscreen()


class EntryItem(QWidget):
    def __init__(self, key, entry):
        super().__init__()
        layout = QVBoxLayout(self)
        layout.setContentsMargins(2, 2, 2, 2)
        layout.setSpacing(2)
        d = QLabel(key)
        d.setObjectName("itemDate")
        t = QLabel(entry.get("title") or entry.get("content") or "（无标题）")
        t.setObjectName("itemTitle")
        t.setMaximumWidth(240)
        self.title_label = t
        layout.addWidget(d)
        layout.addWidget(t)


class PasswordDialog(QDialog):
    """主题化密码输入框。

    原先用 QInputDialog.getText(..., QInputDialog.Password)，但 PyQt5 中
    QInputDialog 没有 Password 属性（应为 QLineEdit.Password），调用即抛
    AttributeError；打包后无控制台，未捕获异常会让进程直接退出（闪退）。
    这里改为自绘对话框，可校验、可显示密码、与主题一致。
    """

    def __init__(self, parent=None, title="加密备份", hint="", confirm=False,
                 min_len=0, ok_text="确定"):
        super().__init__(parent)
        self.setWindowTitle(title)
        self.setWindowFlags(self.windowFlags() & ~Qt.WindowContextHelpButtonHint)
        self.setModal(True)
        self.setMinimumWidth(430)
        self._password = ""
        self.confirm = confirm
        self.min_len = min_len

        v = QVBoxLayout(self)
        v.setContentsMargins(22, 18, 22, 16); v.setSpacing(10)
        t = QLabel(title); t.setObjectName("dlgTitle"); v.addWidget(t)
        if hint:
            h = QLabel(hint); h.setObjectName("dlgHint"); h.setWordWrap(True)
            v.addWidget(h)
        v.addSpacing(4)

        self.ed1 = self._mk_edit("加密密码（至少 6 位）")
        v.addLayout(self._row(self.ed1))
        self.ed2 = None
        if confirm:
            self.ed2 = self._mk_edit("再次输入密码")
            v.addLayout(self._row(self.ed2))

        self.err = QLabel("")
        self.err.setStyleSheet("color:#c0392b;font-size:16px;min-height:16px;")
        v.addWidget(self.err)

        row = QHBoxLayout(); row.addStretch(1)
        cancel = QPushButton("取消"); cancel.setObjectName("dlgGhost")
        cancel.clicked.connect(self.reject)
        ok = QPushButton(ok_text); ok.setObjectName("dlgPrimary")
        ok.setDefault(True); ok.clicked.connect(self._on_ok)
        row.addWidget(cancel); row.addWidget(ok)
        v.addLayout(row)
        self.ed1.setFocus()

    def _mk_edit(self, ph):
        e = QLineEdit()
        e.setObjectName("pwInput")
        e.setEchoMode(QLineEdit.Password)
        e.setPlaceholderText(ph)
        e.returnPressed.connect(self._on_ok)
        return e

    def _row(self, edit):
        h = QHBoxLayout(); h.setSpacing(4)
        h.addWidget(edit, 1)
        eye = QPushButton("👁")
        eye.setObjectName("pwEye")
        eye.setFixedWidth(30)
        eye.setCheckable(True)
        eye.setToolTip("显示 / 隐藏密码")
        eye.toggled.connect(lambda on, e=edit: e.setEchoMode(
            QLineEdit.Normal if on else QLineEdit.Password))
        h.addWidget(eye)
        return h

    def _on_ok(self):
        p = self.ed1.text()
        if not p:
            self.err.setText("请输入密码"); return
        if self.min_len and len(p) < self.min_len:
            self.err.setText("密码至少 %d 位" % self.min_len); return
        if self.ed2 is not None and p != self.ed2.text():
            self.err.setText("两次输入的密码不一致"); return
        self._password = p
        self.accept()

    def password(self):
        return self._password

    @staticmethod
    def ask(parent=None, title="加密备份", hint="", confirm=False, min_len=0,
            ok_text="确定"):
        dlg = PasswordDialog(parent, title, hint, confirm, min_len, ok_text)
        if dlg.exec_() == QDialog.Accepted:
            return dlg.password(), True
        return "", False


class VaultLocationDialog(QDialog):
    """创建加密仓库：同时选择存储目录 + 设置仓库文件名称。

    默认目录指向程序所在目录（一定存在，避免「路径不存在」报错）；
    Data 子目录由程序在确定后自动创建，无需用户手动建。
    """

    def __init__(self, parent=None, default_dir=None, default_name=None, suffix=".data"):
        super().__init__(parent)
        self.setWindowTitle("设置加密仓库位置")
        self.setWindowFlags(self.windowFlags() & ~Qt.WindowContextHelpButtonHint)
        self.setModal(True)
        self.setMinimumWidth(520)
        self.suffix = suffix if VAULT_AVAILABLE else ".data"

        v = QVBoxLayout(self)
        v.setContentsMargins(24, 20, 24, 18); v.setSpacing(12)
        tip = QLabel(
            "请选择仓库的存储目录，并设置仓库文件名称。\n"
            "程序会在该目录下自动创建 Data 文件夹，把加密仓库保存在其中。")
        tip.setObjectName("dlgHint"); tip.setWordWrap(True)
        v.addWidget(tip)

        # 存储目录
        v.addWidget(QLabel("存储目录："))
        dr = QHBoxLayout(); dr.setSpacing(6)
        self.dir_edit = QLineEdit(default_dir or app_dir())
        self.dir_edit.setReadOnly(True)
        browse = QPushButton("浏览…")
        browse.setObjectName("dlgGhost")
        browse.clicked.connect(self._browse)
        dr.addWidget(self.dir_edit, 1); dr.addWidget(browse)
        v.addLayout(dr)

        # 文件名（不含后缀）
        v.addWidget(QLabel("仓库文件名称："))
        nr = QHBoxLayout(); nr.setSpacing(6)
        self.name_edit = QLineEdit(default_name or vault.VAULT_BASENAME.replace(".data", ""))
        nr.addWidget(self.name_edit, 1)
        suf = QLabel(self.suffix); nr.addWidget(suf)
        v.addLayout(nr)

        self.err = QLabel("")
        self.err.setStyleSheet("color:#c0392b;font-size:16px;min-height:16px;")
        v.addWidget(self.err)

        row = QHBoxLayout(); row.addStretch(1)
        cancel = QPushButton("取消"); cancel.setObjectName("dlgGhost")
        cancel.clicked.connect(self.reject)
        ok = QPushButton("创建"); ok.setObjectName("dlgPrimary")
        ok.setDefault(True); ok.clicked.connect(self._on_ok)
        row.addWidget(cancel); row.addWidget(ok)
        v.addLayout(row)
        self.name_edit.setFocus()
        self.name_edit.selectAll()

    def _browse(self):
        folder = QFileDialog.getExistingDirectory(
            self, "选择存储目录", self.dir_edit.text() or app_dir(),
            QFileDialog.ShowDirsOnly | QFileDialog.DontResolveSymlinks)
        if folder:
            self.dir_edit.setText(folder)

    def _on_ok(self):
        folder = self.dir_edit.text().strip()
        name = self.name_edit.text().strip()
        if not folder or not os.path.isdir(folder):
            self.err.setText("请选择有效的存储目录"); return
        # 去掉用户可能自己输入的后缀，统一追加 .data
        base = os.path.splitext(name)[0] if name.lower().endswith(self.suffix.lower()) else name
        if not base:
            self.err.setText("请输入仓库文件名称"); return
        if any(ch in base for ch in '\\/:*?"<>|'):
            self.err.setText("名称不能包含 \\ / : * ? \" < > |"); return
        self._folder = folder
        self._name = base + self.suffix
        self.accept()

    def result_path(self):
        """完整仓库路径：所选目录下自动创建 Data 子目录存放仓库（安装根目录只留程序文件）。"""
        folder = getattr(self, "_folder", "") or DATA_DIR
        return os.path.join(folder, "Data", getattr(self, "_name", ""))

    @staticmethod
    def ask(parent=None, default_dir=None, default_name=None, suffix=".data"):
        dlg = VaultLocationDialog(parent, default_dir, default_name, suffix)
        if dlg.exec_() == QDialog.Accepted:
            return dlg.result_path(), True
        return "", False


def repair_embedded_images_in_data(d, work_dir=None):
    """修复一条文档数据里内嵌/损坏的图片，返回是否发生改动。

    1) 历史导入的 HTML 正文里残留 data:image base64（体积大、超 512KB 会被截断
       导致图片缺失/白块）：解码落盘到 图片/，改写为「图片/xxx」相对路径；
    2) 图片文档（ext 为图片格式）正文损坏（data URI 截断 / 无 <img>）：
       用原文件 orig_path 或 orig_b64 重新落盘并重建显示正文。
    """
    if not IMG_AVAILABLE or not isinstance(d, dict):
        return False
    work_dir = work_dir or WORK_DIR
    ext = (d.get("ext") or "").lower()
    try:
        is_img_node = bool(d.get("img")) or bool(ext and image_support.is_image_file("x" + ext))
    except Exception:
        is_img_node = bool(d.get("img"))
    html_text = html_store.unpack(d.get("content_html") or "")
    changed = False
    if html_text and "data:image" in html_text.lower():
        try:
            import docs_module as DM
            new_html = DM._rewrite_html_embedded_images(html_text, work_dir, only_data=True)
        except Exception:
            new_html = html_text
        if new_html != html_text:
            d["content_html"] = html_store.pack(new_html)
            html_text = new_html
            changed = True
    if is_img_node:
        cur = html_store.unpack(d.get("content_html") or "")
        need_recover = (not cur.strip()) or ("data:image" in cur.lower()) \
            or ("<img" not in cur.lower())
        if not need_recover and is_img_node and (d.get("orig_path") or d.get("orig_b64")):
            # 正文引用的图片文件丢失（例如历史清理误删）时，用原始文件重新恢复
            try:
                srcs = list(image_support.iter_img_srcs(cur))
                if srcs and not any(image_support.resolve_path(s) for s in srcs):
                    need_recover = True
            except Exception:
                pass
        if need_recover:
            saved = ""
            try:
                op = d.get("orig_path") or ""
                cand = ""
                if op:
                    cand = op if os.path.isabs(op) else os.path.join(ATTACH_DIR, os.path.basename(op))
                    if not os.path.isfile(cand):
                        cand = ""
                if cand:
                    saved = image_support.import_file(cand)
                if not saved and d.get("orig_b64"):
                    raw = base64.b64decode(d.get("orig_b64"))
                    saved = image_support.save_image_bytes(raw, ext or None)
            except Exception:
                saved = ""
            if saved:
                rel = image_support.rel_path(saved)
                w, h = image_support.image_size(saved)
                nw, nh = image_support.fit_size(w, h, image_support.MAX_INSERT_WIDTH)
                attr = ' width="%d" height="%d"' % (nw, nh) if nw else ""
                d["content_html"] = '<p align="center"><img src="%s"%s /></p>' % (rel, attr)
                d["img"] = True
                changed = True
    return changed


class MainWindow(QMainWindow):
    def __init__(self):
        super().__init__()
        self.setWindowTitle(APP_NAME)
        self.setWindowFlags(Qt.FramelessWindowHint)
        self.setAttribute(Qt.WA_TranslucentBackground, False)
        # 按屏幕可用分辨率自适应窗口尺寸（占屏幕约 88%，居中）
        screen = QApplication.primaryScreen().availableGeometry()
        self.resize(int(screen.width() * 0.88), int(screen.height() * 0.88))
        self.setMinimumSize(760, 520)
        self.center()
        self.is_fullscreen = False
        self.normal_geometry = self.geometry()
        self._fs_hidden = []                       # 全屏时被临时隐藏的容器
        self._fs_prev_state = Qt.WindowNoState     # 全屏前的窗口状态

        self.entries = self.load_data()
        self.current = date.today().strftime(TIME_FMT)
        self.view_year, self.view_month = date.today().year, date.today().month
        # 树形数据：日记、文档各一棵
        self.diary_tree = TreeStore(DIARY_TREE_FILE) if TREE_AVAILABLE else None
        self.doc_tree = TreeStore(DOC_TREE_FILE) if TREE_AVAILABLE else None
        if self.diary_tree and not os.path.exists(DIARY_TREE_FILE):
            migrate_diary_tree(self.diary_tree)
        if self.doc_tree and not os.path.exists(DOC_TREE_FILE):
            migrate_doc_tree(self.doc_tree)
        # 启动时一次性整理历史遗留数据（压缩超大正文、外置超大附件）
        try:
            self._optimize_stored_data()
        except Exception:
            pass
        self.current_module = "diary"   # diary / doc
        self.current_node = None        # 当前编辑的树节点 id
        self.view_mode = "edit"         # edit（可编辑） / preview（只读预览）
        self.md_mode = False            # 当前文件是否按 Markdown 渲染（自动识别/手动切换）
        self.md_source = None           # 预览态下暂存的 Markdown 源码
        self.theme_key = CURRENT_THEME  # 当前界面风格（10 套）
        self.old_pos = None
        self.loading = False
        self.brush_format = None   # 格式刷取样格式
        self._syncing_fmt = False  # 同步字体/字号下拉框时屏蔽信号（避免误套格式）
        self._really_quit = False  # 是否真正退出（区别于隐藏到托盘）
        self._tray_tip_shown = False
        self._composing = False    # 中文输入法组合输入中（拼音未上屏）
        # 脏标记：没有真改动就不序列化、不写盘（解决打字卡顿）
        self._dirty = False          # 标题/标签等业务字段有改动
        self._content_dirty = False  # 正文有改动（需要重新生成 HTML）
        self._flat_last = None       # 上次写入扁平日记文件的 JSON 文本，内容相同则跳过

        self.save_timer = QTimer(self)
        self.save_timer.setSingleShot(True)
        self.save_timer.timeout.connect(self.flush_save)
        # 字数统计延迟执行（大文档每次按键都 toPlainText 会明显拖慢输入）
        self.wc_timer = QTimer(self)
        self.wc_timer.setSingleShot(True)
        self.wc_timer.timeout.connect(self.update_wordcount)

        self.build_ui()
        # 监听正文输入法的组合事件：组合期间不序列化富文本、不重绘，
        # 否则拼音串会被 toHtml 固化、光标位置被打乱（中文输入 bug 的根因）。
        self.content.installEventFilter(self)
        self.apply_theme(self.theme_key, persist=False)
        # 恢复上次记住的正文显示字体（在 open_date 之前，避免加载后二次刷新）
        self.restore_display_font()
        self.setWindowIcon(make_icon())
        self.open_date(self.current)
        self.init_tray()

    def eventFilter(self, obj, ev):
        """拦截正文输入法组合事件，标记 composing 状态。"""
        if obj is self.content and ev.type() == QEvent.InputMethod:
            pre = ev.preeditString() if hasattr(ev, "preeditString") else ""
            self._composing = bool(pre)
            if not self._composing and not self.loading:
                # 组合结束（文字上屏）后再安排保存
                self.save_timer.start(500)
        return super().eventFilter(obj, ev)

    # ---------- 数据 ----------
    def load_data(self):
        try:
            if os.path.exists(DATA_FILE):
                with open(DATA_FILE, "r", encoding="utf-8") as f:
                    return json.load(f) or {}
        except Exception as e:
            QMessageBox.warning(None, "提示", "读取数据文件失败：%s" % e)
        return {}

    def current_entry(self):
        if self.current_module == "doc" and self.current_node and self.doc_tree:
            node = self.doc_tree.get(self.current_node)
            if node:
                return node.data
        if self.current not in self.entries:
            self.entries[self.current] = {
                "date": self.current, "title": "", "mood": "",
                "tags": "", "content": "", "updatedAt": 0,
            }
        return self.entries[self.current]

    def _active_store(self):
        if self.current_module == "doc" and self.doc_tree:
            return self.doc_tree
        return self.diary_tree

    def _sync_entries_from_tree(self):
        """把日记树中的 diary 节点同步回扁平 entries（兼容导出/搜索/旧逻辑）。"""
        if not self.diary_tree:
            return
        flat = {}
        for n in self.diary_tree.nodes.values():
            if n.kind == "diary":
                d = dict(n.data or {})
                d.setdefault("date", n.name)
                flat[n.name] = d
        self.entries = flat

    def save_data(self, full=False):
        """保存数据。

        默认只写当前模块的树文件——另一棵树在切换模块前不可能被改动，
        每次自动保存都重写两棵树（真实数据 3.8MB）会明显卡顿。
        full=True 用于导入/恢复等需要两棵都落盘的场景。
        """
        try:
            targets = (self.diary_tree, self.doc_tree) if full else (self._active_store(),)
            for st in targets:
                if st:
                    st.save()
        except Exception as e:
            QMessageBox.warning(self, "错误", "保存目录数据失败：%s" % e)
            return False
        if self.current_module == "diary":
            self._sync_entries_from_tree()
        if self.current_module == "diary" or full:
            return self._save_flat()
        return True

    def _save_flat(self):
        """原子写入扁平日记文件（内容与上次一致时跳过写盘）。

        用紧凑 JSON：这个扁平文件只是给旧逻辑/导出兜底用的，缩进没有意义，
        但 indent=2 每次保存都要重新格式化整份数据，日记多时是纯 CPU 浪费。
        """
        try:
            text = json.dumps(self.entries, ensure_ascii=False, separators=(",", ":"))
            if text == self._flat_last and os.path.exists(DATA_FILE):
                return True
            tmp = DATA_FILE + ".tmp"
            with open(tmp, "w", encoding="utf-8") as f:
                f.write(text)
                f.flush()
            os.replace(tmp, DATA_FILE)
            self._flat_last = text
            return True
        except Exception as e:
            QMessageBox.warning(self, "错误", "保存失败：%s" % e)
            return False

    def flush_save(self, repaint=True):
        # 预览模式为只读：内容未发生改动，无需写回，直接跳过
        if self.view_mode == "preview":
            return
        # 中文输入法组合输入期间（拼音尚未上屏）不读取/序列化富文本，
        # 否则 toHtml() 会把未完成的拼音固化、并打断输入法导致光标乱跳。
        if self._composing:
            self.save_timer.start(400)
            return
        # 没有任何改动（例如只是切了焦点、点了按钮）时直接跳过，
        # 避免无谓的 toHtml() 序列化与整棵树写盘——这是「打字卡顿」的主要来源。
        if not (self._dirty or self._content_dirty):
            return
        e = self.current_entry()
        cursor = self.content.textCursor()
        pos = cursor.position(); anchor = cursor.anchor()
        old_title = e.get("title") or ""
        e["title"] = self.title_edit.text().strip()
        title_changed = (old_title != e["title"])
        e["tags"] = self.tags_edit.text().strip()
        plain = e.get("content") or ""
        # 只有正文真的改过才做富文本序列化（大文档 toHtml 很贵）
        if self._content_dirty:
            plain = self.content.toPlainText()
            has_img = IMG_AVAILABLE and self._doc_has_images(plain)
            if has_img:
                # 切到 Markdown 会把富文本压成纯文本，图片得先转成 ![](路径) 语法，否则会丢图
                plain = self._doc_text_with_md_images()
            e["content"] = plain
            # 大文档的 HTML 是正文的十倍左右，压缩存储（zlib 实测 40x），读取时透明还原
            e["content_html"] = html_store.pack(self.content.toHtml())
            # 文档模块自动识别：手打出来的 Markdown 结构，保存时自动进入 Markdown 模式
            if (MD_AVAILABLE and not self.md_mode and self.current_module == "doc"
                    and not isinstance(e.get("md"), bool) and len(plain) > 24
                    and not has_img
                    and looks_like_markdown(plain)):
                e["md"] = True
                self.md_mode = True
                if hasattr(self, "md_btn"):
                    self._sync_md_state(e)
            # Markdown 文档以源码为准，不再保存一份 HTML（否则重新打开会丢源码结构）
            if self.md_mode:
                e["content_html"] = ""
        e["updatedAt"] = int(datetime.now().timestamp() * 1000)
        if self.current_module == "doc" and self.current_node and self.doc_tree:
            node = self.doc_tree.get(self.current_node)
            if node and node.name != e["title"] and e["title"]:
                self.doc_tree.rename(self.current_node, e["title"])
            self.doc_tree.set_data(self.current_node, e)
        elif self.current_module == "diary" and self.current_node and self.diary_tree:
            node = self.diary_tree.get(self.current_node)
            if node:
                # 日记按天：节点名保持日期；业务数据写回节点
                self.diary_tree.set_data(self.current_node, e)
        self.save_data()
        self._dirty = self._content_dirty = False
        self.save_state.setText("已保存 " + datetime.now().strftime("%H:%M"))
        if not self.content.hasFocus():
            cur = self.content.textCursor()
            safe_pos = max(0, min(pos, len(plain)))
            safe_anchor = max(0, min(anchor, len(plain)))
            cur.setPosition(safe_anchor)
            if safe_pos != safe_anchor:
                cur.setPosition(safe_pos, QTextCursor.KeepAnchor)
            self.content.setTextCursor(cur)
        # 只有标题（目录显示名）变了才需要重建日历与目录树：
        # 每敲一个字都重建整棵树是另一处明显卡顿来源。
        if repaint and title_changed and not self.content.hasFocus():
            self.render_calendar()
            if TREE_AVAILABLE:
                b = self.diary_browser if self.current_module == "diary" else self.doc_browser
                b.refresh()

    def schedule_save(self):
        """安排一次延迟保存。真正的序列化在 flush_save 里按脏标记决定是否执行。"""
        if self.loading or self.view_mode == "preview":
            return
        self.save_timer.start(800)

    def on_meta_changed(self):
        """标题 / 标签变化：只需要回写这两个字段。"""
        if self.loading:
            return
        self._dirty = True
        self.schedule_save()

    def on_content_changed(self):
        """正文变化：标记正文脏，字数改为延迟统计（大文档实时统计很吃 CPU）。"""
        if self.loading:
            return
        self._dirty = True
        self._content_dirty = True
        self.schedule_save()
        self.wc_timer.start(200)

    # ---------- 富文本编辑 ----------
    def apply_format(self, fmt):
        """把字符格式应用到当前选中文字；无选区时作用于插入点之后输入的文字。

        支持：weight / italic / underline / fg / bg / size / family。
        字体族与字号只影响所选文字（或接下来输入的字），不再整篇覆盖。
        """
        if not hasattr(self, "content"):
            return
        cursor = self.content.textCursor()
        target = QTextCharFormat(self.brush_format) if self.brush_format is not None \
            else QTextCharFormat()
        for key, val in (fmt or {}).items():
            if key == "weight":
                target.setFontWeight(val)
            elif key == "italic":
                target.setFontItalic(bool(val))
            elif key == "underline":
                target.setFontUnderline(bool(val))
            elif key == "fg":
                target.setForeground(QColor(val))
            elif key == "bg":
                target.setBackground(QColor(val))
            elif key == "size":
                try:
                    target.setFontPointSize(float(val))
                except Exception:
                    pass
            elif key == "family":
                if val:
                    target.setFontFamily(str(val))
        cursor.mergeCharFormat(target)
        self.content.setTextCursor(cursor)
        if not cursor.hasSelection():
            # 无选区：同时设置编辑器当前格式，使随后输入的文字沿用所选字体/颜色
            try:
                self.content.mergeCurrentCharFormat(target)
            except Exception:
                pass
        self.content.setFocus()

    def toggle_bold(self):
        w = QFont.Bold if self.fmtBtnBold.isChecked() else QFont.Normal
        self.apply_format({"weight": w})

    def toggle_italic(self):
        self.apply_format({"italic": self.fmtBtnItalic.isChecked()})

    def toggle_underline(self):
        self.apply_format({"underline": self.fmtBtnUnderline.isChecked()})

    def _selected_font_size(self):
        """当前字号框的值（优先取输入文本，支持可编辑自定义字号）。"""
        try:
            txt = (self.size_combo.currentText() or "").strip()
            v = float(txt)
            if 0 < v <= 400:
                return v
        except Exception:
            pass
        try:
            d = self.size_combo.currentData()
            if d:
                return float(d)
        except Exception:
            pass
        return 0.0

    def on_font_size(self):
        """字号下拉变化：只应用到选中文字（无选区则作用于之后输入的文字）。"""
        if self.loading or getattr(self, "_syncing_fmt", False):
            return
        size = self._selected_font_size()
        if size:
            self.apply_format({"size": size})
            try:
                save_ui_config(font_size=int(round(size)))
            except Exception:
                pass

    def _on_custom_size_entered(self):
        """可编辑字号框：输入自定义字号后回车 / 失焦生效。"""
        if self.loading or getattr(self, "_syncing_fmt", False):
            return
        size = self._selected_font_size()
        if size:
            self.apply_format({"size": size})
            try:
                save_ui_config(font_size=int(round(size)))
            except Exception:
                pass

    def on_font_family_changed(self, family=None):
        """字体下拉变化：只应用到选中文字（无选区则作用于之后输入的文字）。"""
        if self.loading or getattr(self, "_syncing_fmt", False):
            return
        fam = (family or self.font_family_combo.currentText() or "").strip()
        if not fam:
            return
        self.apply_format({"family": fam})
        try:
            save_ui_config(font_family=fam)
        except Exception:
            pass

    # ---------- 字体 / 字号偏好（仅作为选区/后续输入的格式，不再整篇覆盖） ----------
    def display_font_pref(self):
        """当前下拉选择的字体 (family, size)。"""
        return (self.font_family_combo.currentText() or UI_FONT_FAMILY,
                self._selected_font_size() or DISPLAY_FONT_DEFAULT)

    def apply_display_font(self, family=None, size=None, persist=True):
        """把字体类型/字号应用到当前选区（无选区时作用于之后输入的文字）。

        不再全选 merge 覆盖整篇正文：已有文字的字体/字号保持不变，
        只改用户选中的文字，保留每段文字各自的字体与颜色。
        """
        if not hasattr(self, "content"):
            return
        fmt = {}
        if family:
            fmt["family"] = family
        if size:
            try:
                fmt["size"] = float(size)
            except Exception:
                pass
        if fmt:
            self.apply_format(fmt)
        if persist:
            kw = {}
            if family:
                kw["font_family"] = family
            if size:
                try:
                    kw["font_size"] = int(round(float(size)))
                except Exception:
                    pass
            if kw:
                try:
                    save_ui_config(**kw)
                except Exception:
                    pass

    def on_display_font_changed(self):
        """兼容入口：字号下拉变化。"""
        self.on_font_size()

    def restore_display_font(self):
        """启动时恢复上次使用的字体/字号下拉选择（只回填控件，不改动正文格式）。"""
        cfg = load_ui_config()
        fam, size = cfg.get("font_family"), cfg.get("font_size")
        if not fam and not size:
            return
        self._syncing_fmt = True
        try:
            if fam:
                i = self.font_family_combo.findText(fam)
                if i >= 0:
                    self.font_family_combo.setCurrentIndex(i)
            if size:
                j = self.size_combo.findData(int(size))
                if j >= 0:
                    self.size_combo.setCurrentIndex(j)
                elif self.size_combo.isEditable():
                    self.size_combo.setEditText(str(int(size)))
        finally:
            self._syncing_fmt = False

    # 常用色板（色块直接点选，不弹系统对话框，避免退出/崩溃）
    TEXT_COLORS = [
        "#2d2d2d", "#ffffff", "#c0392b", "#e74c3c", "#d35400", "#e67e22",
        "#f39c12", "#f1c40f", "#27ae60", "#2ecc71", "#1abc9c", "#16a085",
        "#2980b9", "#3498db", "#5dade2", "#8e44ad", "#9b59b6", "#c39bd3",
        "#e91e63", "#7f8c8d", "#34495e", "#000000",
    ]
    BG_COLORS = [
        "#fff3a0", "#ffe066", "#ffd7d5", "#ffb3b0", "#ffd8a8", "#ffe5b4",
        "#d5f5e3", "#b8e994", "#d4f1f4", "#bde0fe", "#d6d6f5", "#e8daef",
        "#f5f5f5", "#e0e0e0", "#ffffff", "#000000",
    ]

    def show_color_palette(self, button, kind):
        """弹出内嵌色板菜单，点选色块即应用，避免原生对话框导致的退出"""
        pal = THEMES.get(getattr(self, "theme_key", DEFAULT_THEME), THEMES[DEFAULT_THEME])
        menu = QMenu(self)
        menu.setStyleSheet(
            "QMenu{background:%s;border:1px solid %s;border-radius:8px;padding:6px;}"
            "QMenu::item{padding:6px 10px;border-radius:6px;color:%s;}"
            "QMenu::item:selected{background:%s;color:%s;}"
            % (pal["panel"], pal["line"], pal["text"], pal["hover"], pal["link"])
        )
        colors = self.TEXT_COLORS if kind == "fg" else self.BG_COLORS
        # 用 QWidgetAction 承载色块网格
        panel = QWidget()
        grid = QGridLayout(panel)
        grid.setContentsMargins(4, 4, 4, 4)
        grid.setSpacing(4)
        cols = 8
        for i, color in enumerate(colors):
            sw = QToolButton()
            sw.setObjectName("swatch")
            sw.setFixedSize(26, 26)
            sw.setToolTip(color)
            sw.setStyleSheet(
                "QToolButton#swatch{background:%s;border:1px solid #cfc7bd;border-radius:5px;}"
                "QToolButton#swatch:hover{border:2px solid #b4704a;}" % color
            )
            sw.clicked.connect(lambda checked=False, c=color, k=kind: self.apply_format({k: c}))
            grid.addWidget(sw, i // cols, i % cols)
        wa = QWidgetAction(menu)
        wa.setDefaultWidget(panel)
        menu.addAction(wa)
        menu.addSeparator()
        more = menu.addAction("更多颜色…")
        more.triggered.connect(lambda: self.pick_custom_color(kind))
        # 定位到按钮下方
        pos = button.mapToGlobal(button.rect().bottomLeft())
        menu.exec_(pos)

    def pick_custom_color(self, kind):
        """自定义颜色（非原生对话框，稳定）"""
        c = QColorDialog.getColor(
            QColor("#c0392b" if kind == "fg" else "#fff3a0"), self, "选择颜色",
            QColorDialog.DontUseNativeDialog)
        if c.isValid():
            self.apply_format({kind: c.name()})

    def clear_format(self):
        """清除所选文字的全部字符格式（字体/字号/颜色/加粗/底纹…）。

        只对文字片段逐段重置，跳过图片片段，避免把图片对象格式破坏；
        无选区时清空当前输入格式，之后输入的文字回到默认样式。
        """
        if not hasattr(self, "content"):
            return
        doc = self.content.document()
        cursor = self.content.textCursor()
        if not cursor.hasSelection():
            self._syncing_fmt = True
            try:
                try:
                    self.content.setCurrentCharFormat(QTextCharFormat())
                except Exception:
                    pass
                cursor.setCharFormat(QTextCharFormat())
                self.content.setTextCursor(cursor)
            finally:
                self._syncing_fmt = False
            self.content.setFocus()
            return
        start, end = cursor.selectionStart(), cursor.selectionEnd()
        ranges = []
        blk = doc.findBlock(start)
        while blk.isValid() and blk.position() < end:
            it = blk.begin()
            while not it.atEnd():
                fr = it.fragment()
                if fr.isValid():
                    try:
                        is_img = fr.charFormat().objectType() == QTextFormat.ImageObject
                    except Exception:
                        is_img = False
                    if not is_img:
                        fs, fe = fr.position(), fr.position() + fr.length()
                        s, e = max(fs, start), min(fe, end)
                        if e > s:
                            ranges.append((s, e))
                it += 1
            blk = blk.next()
        for s, e in reversed(ranges):
            c = QTextCursor(doc)
            c.setPosition(s)
            c.setPosition(e, QTextCursor.KeepAnchor)
            c.setCharFormat(QTextCharFormat())
        nc = QTextCursor(doc)
        nc.setPosition(start)
        nc.setPosition(end, QTextCursor.KeepAnchor)
        self.content.setTextCursor(nc)
        self.sync_format_buttons()
        self.content.setFocus()

    def on_brush_toggle(self, checked):
        """格式刷：开启时取样当前选中文字格式，之后选中目标文字即自动套用"""
        if checked:
            cursor = self.content.textCursor()
            if cursor.hasSelection():
                self.brush_format = cursor.charFormat()
                self.content.setFocus()
            else:
                self.brush_format = QTextCharFormat()
                self.content.setFocus()
        else:
            self.brush_format = None
        self.content.setCursorWidth(2 if checked else 1)

    def _sync_font_combos(self, fmt):
        """把光标处的字体/字号回填到工具栏下拉框（不触发套格式）。"""
        self._syncing_fmt = True
        try:
            fam = fmt.fontFamily()
            if fam:
                i = self.font_family_combo.findText(fam)
                if i < 0:
                    low = fam.lower()
                    for k in range(self.font_family_combo.count()):
                        if self.font_family_combo.itemText(k).lower() == low:
                            i = k
                            break
                if i >= 0 and i != self.font_family_combo.currentIndex():
                    self.font_family_combo.setCurrentIndex(i)
            else:
                # 未单独设置字体的文字：回填默认字体，避免沿用上一处选区的字体/字号
                d = self.font_family_combo.findText("微软雅黑")
                if d < 0:
                    d = 0
                if d != self.font_family_combo.currentIndex():
                    self.font_family_combo.setCurrentIndex(d)
            sz = fmt.fontPointSize()
            if sz and sz > 0:
                j = self.size_combo.findData(int(round(sz)))
                if j >= 0:
                    if j != self.size_combo.currentIndex():
                        self.size_combo.setCurrentIndex(j)
                elif self.size_combo.isEditable():
                    txt = str(int(round(sz))) if abs(sz - round(sz)) < 0.05 else ("%.1f" % sz)
                    if self.size_combo.currentText() != txt:
                        self.size_combo.setEditText(txt)
            else:
                j = self.size_combo.findData(DISPLAY_FONT_DEFAULT)
                if j < 0:
                    j = 0
                if j != self.size_combo.currentIndex():
                    self.size_combo.setCurrentIndex(j)
        except Exception:
            pass
        finally:
            self._syncing_fmt = False

    def sync_format_buttons(self):
        """选中文字时同步工具栏按钮/字体/字号状态；格式刷开启时自动套用格式"""
        if self.loading: return
        cursor = self.content.textCursor()
        fmt = cursor.charFormat()
        try:
            self.fmtBtnBold.setChecked(fmt.fontWeight() >= QFont.Bold)
            self.fmtBtnItalic.setChecked(fmt.fontItalic())
            self.fmtBtnUnderline.setChecked(fmt.fontUnderline())
            self._sync_font_combos(fmt)
        except Exception:
            pass
        # 格式刷：选中目标文字后立即套用并关闭
        if self.brush_btn.isChecked() and cursor.hasSelection():
            cursor.mergeCharFormat(self.brush_format or QTextCharFormat())
            self.content.setTextCursor(cursor)
            self.brush_btn.setChecked(False)
            self.on_brush_toggle(False)

    # ==================== 新版界面：模块导航 + 树 + 我的信息 ====================
    def build_ui(self):
        root = QWidget(); root.setObjectName("root")
        self.setCentralWidget(root)
        outer = QVBoxLayout(root)
        outer.setContentsMargins(0, 0, 0, 0); outer.setSpacing(0)

        # ---------- 自绘标题栏（经典蓝） ----------
        self.titlebar = TitleBar(self)
        hb = QHBoxLayout(self.titlebar)
        hb.setContentsMargins(12, 0, 6, 0); hb.setSpacing(8)
        ticon = QLabel(); ticon.setObjectName("titleText")
        ticon.setPixmap(make_icon().pixmap(18, 18))
        ticon.setFixedWidth(22)
        ticon.setAlignment(Qt.AlignCenter)
        self.title_text = QLabel("记事本  -  我的记事本")
        self.title_text.setObjectName("titleText")
        hb.addWidget(ticon); hb.addWidget(self.title_text); hb.addStretch(1)
        btn_min = QPushButton("—"); btn_min.setObjectName("winBtn")
        btn_min.setToolTip("最小化到右下角托盘（进程保持运行）")
        btn_min.clicked.connect(self.hide_to_tray)
        self.max_btn = QPushButton("□"); self.max_btn.setObjectName("winBtn")
        self.max_btn.setToolTip("最大化 / 还原")
        self.max_btn.clicked.connect(self.toggle_maximize)
        btn_close = QPushButton("✕"); btn_close.setObjectName("winClose")
        btn_close.setToolTip("关闭（自动保存）"); btn_close.clicked.connect(self.close)
        for b in (btn_min, self.max_btn, btn_close):
            hb.addWidget(b)
        outer.addWidget(self.titlebar)

        # ---------- 菜单栏 ----------
        self.menubar = QWidget(); self.menubar.setObjectName("menuBar")
        self.menubar.setFixedHeight(30)
        mbl = QHBoxLayout(self.menubar); mbl.setContentsMargins(8, 0, 12, 0); mbl.setSpacing(0)
        self._build_menus(mbl)
        mbl.addStretch(1)
        self.menu_hint = QLabel("数据：日记数据.json · 文档数据.json")
        self.menu_hint.setObjectName("menuHint")
        mbl.addWidget(self.menu_hint)
        outer.addWidget(self.menubar)

        # ---------- 主体 ----------
        body = QWidget()
        main_layout = QHBoxLayout(body)
        main_layout.setContentsMargins(0, 0, 0, 0); main_layout.setSpacing(0)
        outer.addWidget(body, 1)

        # 左侧图标导航（账号 / 首页 / 日记 / 文档）
        # 「日历」模块已按需求移除：不再提供入口，也不再显示月历网格。
        iconbar = QWidget(); iconbar.setObjectName("iconBar"); iconbar.setFixedWidth(74)
        self.iconbar = iconbar
        iv = QVBoxLayout(iconbar); iv.setContentsMargins(6, 8, 6, 8); iv.setSpacing(2)
        self.nav_buttons = {}
        for key, icon, text in [
            ("account", "👤", "账号"),
            ("home", "🏠", "首页"),
            ("diary", "📖", "日记"),
            ("doc", "📄", "文档"),
        ]:
            b = QPushButton("%s\n%s" % (icon, text))
            b.setObjectName("navItem")
            b.setCheckable(key != "account")
            b.setChecked(key == "diary")
            b.setFixedHeight(64)
            b.setCursor(Qt.PointingHandCursor)
            b.clicked.connect(lambda checked=False, k=key: self.on_nav(k))
            iv.addWidget(b); self.nav_buttons[key] = b
        iv.addStretch(1)
        main_layout.addWidget(iconbar)

        # ---------- 左侧面板 ----------
        sidebar = QWidget(); sidebar.setObjectName("sidebar")
        sidebar.setFixedWidth(296)
        self.sidebar = sidebar
        sl = QVBoxLayout(sidebar); sl.setContentsMargins(0, 0, 0, 0); sl.setSpacing(0)

        self.search = QLineEdit(); self.search.setObjectName("search")
        self.search.setPlaceholderText("搜索标题 / 内容 / 标签…")
        sm = QHBoxLayout(); sm.setContentsMargins(10, 8, 10, 6); sm.addWidget(self.search)
        sl.addLayout(sm)
        self.search_timer = QTimer(self)
        self.search_timer.setSingleShot(True)
        self.search_timer.timeout.connect(self.on_search_changed)
        self.search.textChanged.connect(lambda _t: self.search_timer.start(220))

        # eDiary 风格日期盘：搜索框下方展示月历，点日期打开当天日记；
        # 「今日」按钮回到当天，前后月按钮翻月。
        self.cal_head = QWidget(); self.cal_head.setObjectName("calHead")
        ch = QHBoxLayout(self.cal_head)
        ch.setContentsMargins(10, 2, 10, 2); ch.setSpacing(4)
        self.cal_label = QLabel(); self.cal_label.setObjectName("calLabel")
        ch.addWidget(self.cal_label); ch.addStretch(1)
        self.today_btn = QPushButton("今日"); self.today_btn.setObjectName("calToday")
        self.today_btn.setToolTip("回到今天的日记")
        self.today_btn.clicked.connect(self.goto_today)
        ch.addWidget(self.today_btn)
        prev = QPushButton("‹"); prev.setObjectName("nav"); prev.setToolTip("上个月")
        prev.clicked.connect(self.prev_month)
        nxt = QPushButton("›"); nxt.setObjectName("nav"); nxt.setToolTip("下个月")
        nxt.clicked.connect(self.next_month)
        ch.addWidget(prev); ch.addWidget(nxt)
        sl.addWidget(self.cal_head)

        self.cal_grid = QGridLayout()
        self.cal_grid.setContentsMargins(10, 2, 10, 4)
        self.cal_grid.setHorizontalSpacing(3); self.cal_grid.setVerticalSpacing(1)
        self.cal_widget = QWidget(); self.cal_widget.setObjectName("calPanel")
        self.cal_widget.setLayout(self.cal_grid)
        sl.addWidget(self.cal_widget)

        # 列表头
        list_head = QWidget(); lhl = QHBoxLayout(list_head)
        lhl.setContentsMargins(14, 4, 10, 4)
        self.list_title = QLabel("日记列表"); self.list_title.setObjectName("listHead")
        self.entry_count = QLabel(); self.entry_count.setObjectName("listHead")
        lhl.addWidget(self.list_title); lhl.addStretch(1); lhl.addWidget(self.entry_count)
        sl.addWidget(list_head)

        # 树形目录（日记/文档共用组件，各自 store）
        if TREE_AVAILABLE:
            self.diary_browser = TreeBrowser(
                self.diary_tree, "diary", on_open=self.on_tree_open,
                on_external_drop=self.on_external_drop,
                on_rename=self.on_node_renamed,
                on_import_folder=self.import_folder_to_tree,
                on_export_folder=self.export_folder_tree,
                filter_fn=self._diary_list_filter,
                is_readonly=lambda: self.view_mode == "preview", parent=self)
            self.diary_browser.setObjectName("diaryTree")
            self.doc_browser = TreeBrowser(
                self.doc_tree, "doc", on_open=self.on_tree_open,
                on_external_drop=self.on_external_drop,
                on_import=self.import_files_to_tree,
                on_export=self.export_current_doc,
                on_import_folder=self.import_folder_to_tree,
                on_export_folder=self.export_folder_tree,
                on_rename=self.on_node_renamed,
                is_readonly=lambda: self.view_mode == "preview", parent=self)
            self.doc_browser.setObjectName("docTree")
            self.doc_browser.hide()
            tw = QWidget(); twl = QVBoxLayout(tw)
            twl.setContentsMargins(10, 0, 10, 0); twl.setSpacing(0)
            twl.addWidget(self.diary_browser); twl.addWidget(self.doc_browser)
            sl.addWidget(tw, 1)
            self.entry_list = self.diary_browser
        else:
            self.entry_list = QListWidget(); self.entry_list.setObjectName("entryList")
            self.entry_list.itemClicked.connect(self.on_item_clicked)
            sl.addWidget(self.entry_list, 1)

        # 左下角不再放快捷按钮：新建/导入统一走顶部文件菜单与树右键菜单，
        # 避免窄侧栏里按钮拥挤、文字被裁切（用户反馈）。
        main_layout.addWidget(sidebar)

        # ---------- 右侧堆栈：编辑器 / 首页 ----------
        self.stack = QStackedWidget()
        self.stack.addWidget(self._build_editor_page())
        self.home_page = self._build_overview()
        self.stack.addWidget(self.home_page)
        main_layout.addWidget(self.stack, 1)

        for w in (self.title_edit, self.tags_edit):
            w.textChanged.connect(self.on_meta_changed)
        # 正文变化（含插入图片）统一走 on_content_changed：置脏 + 延迟保存 + 延迟统计字数
        self.content.textChanged.connect(self.on_content_changed)

    # ---------- 右侧编辑器页 ----------
    def _build_editor_page(self):
        page = QWidget()
        rl = QVBoxLayout(page); rl.setContentsMargins(0, 0, 0, 0); rl.setSpacing(0)

        toolbar = QWidget(); toolbar.setFixedHeight(46); toolbar.setObjectName("editorToolbar")
        tbl = QHBoxLayout(toolbar); tbl.setContentsMargins(12, 0, 12, 0); tbl.setSpacing(6)
        self.btn_prev_day = QPushButton("‹"); self.btn_prev_day.setObjectName("nav")
        self.btn_prev_day.setToolTip("前一天"); self.btn_prev_day.clicked.connect(self.prev_day)
        self.btn_next_day = QPushButton("›"); self.btn_next_day.setObjectName("nav")
        self.btn_next_day.setToolTip("后一天"); self.btn_next_day.clicked.connect(self.next_day)
        tbl.addWidget(self.btn_prev_day); tbl.addWidget(self.btn_next_day)
        tbl.addSpacing(6)
        self.date_title = QLabel(); self.date_title.setObjectName("dateTitle")
        self.date_week = QLabel(); self.date_week.setObjectName("dateWeek")
        tbl.addWidget(self.date_title); tbl.addWidget(self.date_week)
        tbl.addSpacing(10)
        self.mode_btn = QPushButton("✎ 编辑中"); self.mode_btn.setObjectName("modeBtn")
        self.mode_btn.setCheckable(True); self.mode_btn.setChecked(False)
        self.mode_btn.setToolTip("切换 预览（只读） / 编辑 模式")
        self.mode_btn.clicked.connect(self.toggle_view_mode)
        # 功能按钮紧跟「编辑中」右侧：不再用 stretch 把它们推到右上角。
        # 「备份」「导入」按钮已按要求移除，功能仍保留在「文件」菜单中。
        # 「导出当前文档」放到「打印」右侧，与工具栏按钮同一套样式与字号。
        self.doc_export_btn = QPushButton("导出当前文档")
        self.doc_export_btn.setObjectName("tool")
        self.doc_export_btn.setToolTip("导出当前正在编辑的文档 (Ctrl+S 保存后导出)")
        self.doc_export_btn.clicked.connect(lambda: self.export_current_doc())
        self.doc_export_btn.hide()   # 日记模式隐藏，文档模式由 on_nav 显示
        # 「导出目录」已移入「文件」菜单，顶部工具栏不再放置（避免游离/漂移）
        tbl.addWidget(self.mode_btn)
        self.save_state = QLabel(); self.save_state.setObjectName("saveState")
        tbl.addWidget(self.save_state)
        # 专注全屏：只留正文，铺满整屏
        self.fs_btn = QPushButton("⛶ 全屏"); self.fs_btn.setObjectName("tool")
        self.fs_btn.setToolTip("专注全屏：只留正文铺满整屏 (F11)")
        self.fs_btn.clicked.connect(self.toggle_fullscreen)
        tbl.addWidget(self.fs_btn)
        for label, obj, fn in [
            ("打印", "tool", self.print_diary),
            ("删除", "toolDanger", self.delete_current),
        ]:
            b = QPushButton(label); b.setObjectName(obj); b.clicked.connect(fn)
            tbl.addWidget(b)
            if label == "打印":
                tbl.addWidget(self.doc_export_btn)
        tbl.addStretch(1)   # 剩余空白留在最右，整组按钮左对齐显示在「编辑中」右侧
        rl.addWidget(toolbar)

        editor = QScrollArea(); editor.setObjectName("editor")
        editor.setWidgetResizable(True); editor.setFrameShape(QFrame.NoFrame)
        editor.setHorizontalScrollBarPolicy(Qt.ScrollBarAlwaysOff)
        inner = QWidget(); inner.setMinimumWidth(320)
        # 正文区铺满：随窗口宽度完全拉伸，不再限制最大宽度
        inner.setSizePolicy(QSizePolicy.Expanding, QSizePolicy.Expanding)
        il = QVBoxLayout(inner); il.setContentsMargins(24, 18, 24, 14)

        # 标题 / 标签输入区已从界面移除：正文成为第一屏内容，控件整体上移。
        # 两个输入框仍作为隐藏对象保留（同名属性、同样的 text()/setText() 语义），
        # 这样保存、导出、打印等既有逻辑无需改动，也不会因为控件不存在而报错。
        self.title_edit = QLineEdit(inner); self.title_edit.setObjectName("title")
        self.title_edit.setPlaceholderText("给今天起个标题…")
        self.title_edit.hide()
        self.tags_edit = QLineEdit(inner); self.tags_edit.setObjectName("tags")
        self.tags_edit.setPlaceholderText("工作, 生活, 家人…")
        self.tags_edit.hide()
        self.tag_box = None
        # 兼容旧代码引用：心情控件已去掉
        self.mood_widget = None
        self.mood_box = None
        self.mood_buttons = {}

        cl = QLabel("正文"); cl.setObjectName("fieldLabel")
        il.addWidget(cl)

        self.fmt_bar = QWidget(); self.fmt_bar.setObjectName("fmtBar")
        fmt_bar = self.fmt_bar
        fbl = QHBoxLayout(fmt_bar); fbl.setContentsMargins(2, 2, 2, 2); fbl.setSpacing(4)
        # ---- 字体 / 字号：作用于所选文字（无选区时作用于之后输入的文字） ----
        # 不再整篇生效：选中哪段文字就只改哪段，其余文字的字体与颜色保持不变。
        self.font_family_combo = QComboBox(); self.font_family_combo.setObjectName("fmtCombo")
        preferred = ["微软雅黑", "宋体", "黑体", "楷体", "仿宋", "等线",
                     "Arial", "Calibri", "Consolas", "Times New Roman"]
        from PyQt5.QtGui import QFontDatabase
        installed = set(QFontDatabase().families())
        seen = []
        # 常用字体无条件置顶：离屏/异常平台上 families() 可能不全，
        # 但真实 Windows 环境微软雅黑/宋体必然存在，不能因探测不到而消失。
        for f in preferred + sorted(installed):
            if f not in seen:
                seen.append(f)
        for f in seen:
            self.font_family_combo.addItem(f)
        self.font_family_combo.setCurrentIndex(0)
        self.font_family_combo.currentTextChanged.connect(self.on_font_family_changed)
        # 再次点选当前已显示的字体也要生效（currentTextChanged 同值时不触发）
        self.font_family_combo.activated[int].connect(
            lambda idx: self.on_font_family_changed(self.font_family_combo.itemText(idx)))
        self.font_family_combo.setToolTip("字体：只作用于选中的文字；未选中时作用于之后输入的文字")
        self.font_family_combo.setMinimumWidth(116)
        fbl.addWidget(self.font_family_combo)
        self.display_size_combo = QComboBox(); self.display_size_combo.setObjectName("fmtCombo")
        self.display_size_combo.setEditable(True)
        sizes = sorted(set(DISPLAY_FONT_SIZES + [8, 9, 10, 15, 24, 28, 32, 36, 40, 48, 56, 64, 72]))
        for s in sizes:
            self.display_size_combo.addItem(str(s), s)
        try:
            idx = sizes.index(DISPLAY_FONT_DEFAULT)
        except ValueError:
            idx = max(0, sizes.index(14) if 14 in sizes else 0)
        self.display_size_combo.setCurrentIndex(idx)
        self.size_combo = self.display_size_combo   # 兼容旧引用：同一字号下拉框
        self.size_combo.currentIndexChanged.connect(self.on_font_size)
        # 再次点选同一字号也要生效（例如光标处显示 14 时仍选择 14 号）
        self.size_combo.activated[int].connect(lambda idx: self.on_font_size())
        try:
            from PyQt5.QtGui import QIntValidator
            self.size_combo.setValidator(QIntValidator(6, 400, self.size_combo))
            self.size_combo.lineEdit().editingFinished.connect(self._on_custom_size_entered)
        except Exception:
            pass
        self.display_size_combo.setToolTip("字号：只作用于选中的文字；未选中时作用于之后输入的文字（可直接输入自定义字号）")
        self.display_size_combo.setMinimumWidth(64)
        fbl.addWidget(self.display_size_combo); fbl.addSpacing(6)
        for text, tip, fn, name in [
            ("B", "加粗 (Ctrl+B)", self.toggle_bold, "fmtBtnBold"),
            ("I", "斜体 (Ctrl+I)", self.toggle_italic, "fmtBtnItalic"),
            ("U", "下划线 (Ctrl+U)", self.toggle_underline, "fmtBtnUnderline"),
        ]:
            b = QPushButton(text); b.setObjectName(name); b.setCheckable(True)
            b.setToolTip(tip); b.clicked.connect(fn)
            fbl.addWidget(b); setattr(self, name, b)
        fbl.addSpacing(6)
        color_btn = QPushButton("A"); color_btn.setObjectName("fmtColor")
        color_btn.setToolTip("字体颜色")
        color_btn.clicked.connect(lambda: self.show_color_palette(color_btn, "fg"))
        fbl.addWidget(color_btn)
        bg_btn = QPushButton("▨"); bg_btn.setObjectName("fmtBg")
        bg_btn.setToolTip("文字底纹（背景色）")
        bg_btn.clicked.connect(lambda: self.show_color_palette(bg_btn, "bg"))
        fbl.addWidget(bg_btn)
        brush_btn = QPushButton("🖌"); brush_btn.setObjectName("fmtBrush")
        brush_btn.setToolTip("格式刷：选中文字后点此，再选中目标文字即可套用格式")
        brush_btn.setCheckable(True); brush_btn.clicked.connect(self.on_brush_toggle)
        self.brush_btn = brush_btn; fbl.addWidget(brush_btn)
        clear_btn = QPushButton("清格式"); clear_btn.setObjectName("fmtClear")
        clear_btn.setToolTip("清除所选文字的格式"); clear_btn.clicked.connect(self.clear_format)
        fbl.addWidget(clear_btn); fbl.addSpacing(12)
        # Markdown：当前文件按 Markdown 解析（自动识别为 Markdown 时会自动点亮）
        self.md_btn = QPushButton("M↓ Markdown"); self.md_btn.setObjectName("fmtMd")
        self.md_btn.setCheckable(True)
        self.md_btn.setToolTip("Markdown 模式：标题 / 列表 / 表格 / 代码块在预览时按 Markdown 渲染")
        self.md_btn.clicked.connect(self.toggle_md_mode)
        fbl.addWidget(self.md_btn)
        self.code_btn = QPushButton("</> 代码块"); self.code_btn.setObjectName("fmtCode")
        self.code_btn.setToolTip("插入代码块（可写语言名，留空则自动识别）")
        self.code_btn.clicked.connect(self.insert_code_block)
        fbl.addWidget(self.code_btn)
        self.img_btn = QPushButton("🖼 图片"); self.img_btn.setObjectName("fmtImg")
        self.img_btn.setToolTip("插入图片：从本地选择图片（也可直接 Ctrl+V 粘贴截图，或把图片拖进正文）")
        self.img_btn.clicked.connect(self.insert_image_dialog)
        fbl.addWidget(self.img_btn)
        self.table_btn = QPushButton("▦ 表格"); self.table_btn.setObjectName("fmtTable")
        self.table_btn.setToolTip("插入自定义表格：可选择行列数与宽度模式（适应窗口 / 按内容调整）；"
                                  "右键表格可切换模式、增删行列")
        self.table_btn.clicked.connect(self.insert_table_dialog)
        fbl.addWidget(self.table_btn)
        fbl.addStretch(1)
        il.addWidget(fmt_bar)

        if IMG_AVAILABLE:
            self.content = RichTextEdit(base_dir=WORK_DIR)
            # 粘贴 / 拖入的图片交给主窗口落盘并插入
            self.content.image_paster = self.insert_image_object
            self.content.image_files_handler = self.insert_image_files
            self.content.menu_hook = self._content_menu_hook
        else:
            self.content = QTextEdit()
        self.content.setObjectName("content")
        self.content.setPlaceholderText("写下今天发生的事…")
        self.content.setAcceptRichText(True)
        self.content.setTabStopDistance(24)
        # 正文框双向铺满：横向随窗口拉伸，纵向占满剩余高度
        self.content.setSizePolicy(QSizePolicy.Expanding, QSizePolicy.Expanding)
        self.content.setMinimumHeight(200)
        self.content.selectionChanged.connect(self.sync_format_buttons)
        il.addWidget(self.content, 1)
        editor.setWidget(inner); rl.addWidget(editor, 1)

        footer = QWidget(); footer.setFixedHeight(26)
        fl = QHBoxLayout(footer); fl.setContentsMargins(16, 0, 16, 3)
        self.word_count = QLabel(); self.word_count.setObjectName("footer")
        self.footer_tip = QLabel("数据保存在程序所在目录 · Ctrl+S 立即保存")
        self.footer_tip.setObjectName("footer")
        fl.addWidget(self.word_count); fl.addStretch(1); fl.addWidget(self.footer_tip)
        rl.addWidget(footer)
        return page

    # ---------- 菜单栏 ----------
    def _build_menus(self, layout):
        def add_menu(title, items):
            btn = QPushButton(title); btn.setObjectName("menuBtn")
            m = QMenu(btn)
            for it in items:
                if it == "-":
                    m.addSeparator(); continue
                label, fn = it[0], it[1]
                key = it[2] if len(it) > 2 else None
                a = m.addAction(label + ("\t" + key if key else ""))
                if fn:
                    a.triggered.connect(fn)
                else:
                    a.setEnabled(False)
            btn.setMenu(m)
            layout.addWidget(btn)
            return m

        add_menu("文件", [
            ("新建日记…", lambda: (self.on_nav("diary"), self.tree_new_file())),
            ("新建文档…", lambda: (self.on_nav("doc"), self.tree_new_file())),
            ("新建目录…", lambda: self.tree_new_folder()),
            "-",
            ("保存", lambda: self.flush_save(repaint=False), "Ctrl+S"),
            ("隐藏窗口并锁定", self.hide_to_tray),
            "-",
            ("打印…", self.print_diary, "Ctrl+P"),
            "-",
            ("导入文件…", lambda: (self.on_nav("doc"), self.import_files_to_tree())),
            ("导入目录…", lambda: (self.on_nav("doc"), self.import_folder_to_tree())),
            ("导入备份…", self.import_data),
            ("插入图片…", self.insert_image_dialog, "Ctrl+Shift+G"),
            ("导出当前文档…", lambda: self.export_current_doc()),
            ("导出目录…", lambda: self.export_folder_tree()),
            ("导出当前文档的图片…", self.export_doc_images),
            ("清理内嵌文件（释放空间）…", self.clean_embedded_files),
            ("清理未使用的图片（释放空间）…", self.clean_orphan_images),
            "-",
            ("加密导出（全部数据）…", self.export_encrypted, "Ctrl+Shift+E"),
            ("加密导入（全部数据）…", self.import_encrypted, "Ctrl+Shift+I"),
            "-",
            ("账号…", self.open_my_info),
            "-",
            ("加密仓库信息…", self.show_vault_info),
            ("加载其它加密仓库…", self.load_other_vault),
            ("另存仓库副本…", self.copy_vault),
            "-",
            ("退出", self.quit_app),
        ])
        add_menu("编辑", [
            ("撤销", lambda: self.content.undo(), "Ctrl+Z"),
            ("重做", lambda: self.content.redo(), "Ctrl+Y"),
            "-",
            ("剪切", lambda: self.content.cut(), "Ctrl+X"),
            ("复制", lambda: self.content.copy(), "Ctrl+C"),
            ("粘贴", lambda: self.content.paste(), "Ctrl+V"),
            ("粘贴剪贴板图片", self.paste_image),
            ("全选", lambda: self.content.selectAll(), "Ctrl+A"),
            "-",
            ("插入图片…", self.insert_image_dialog, "Ctrl+Shift+G"),
            ("插入表格…", self.insert_table_dialog, "Ctrl+Shift+T"),
            ("清除格式", self.clear_format),
        ])
        view_menu = add_menu("视图", [
            ("预览模式（只读）", lambda: self.set_view_mode("preview")),
            ("编辑模式", lambda: self.set_view_mode("edit")),
            "-",
            ("Markdown 模式（当前文件）", self.toggle_md_mode),
            ("插入代码块", self.insert_code_block),
            "-",
            ("展开全部", lambda: self._active_browser().expandAll()),
            ("折叠全部", lambda: self._active_browser().collapseAll()),
            "-",
            ("专注全屏（只留正文）", self.toggle_fullscreen, "F11"),
            ("刷新", self._refresh_current_view),
        ])
        # 技术支持：紧跟「视图」菜单右侧，点击弹窗显示联系 QQ
        self.tech_btn = QPushButton(TECH_SUPPORT); self.tech_btn.setObjectName("menuBtn")
        self.tech_btn.setToolTip("点击查看技术支持联系方式")
        self.tech_btn.clicked.connect(self.show_tech_support)
        layout.addWidget(self.tech_btn)

        # 界面风格：10 套主题，单选，立即生效并记忆
        style_menu = view_menu.addMenu("界面风格")
        self.theme_group = QActionGroup(self)
        self.theme_group.setExclusive(True)
        self.theme_actions = {}
        for _key, _label in THEME_NAMES:
            act = style_menu.addAction(_label)
            act.setCheckable(True)
            act.setChecked(_key == getattr(self, "theme_key", DEFAULT_THEME))
            act.triggered.connect(lambda checked=False, k=_key: self.apply_theme(k))
            self.theme_group.addAction(act)
            self.theme_actions[_key] = act

    # ---------- 首页概览 ----------
    def _build_overview(self):
        page = QWidget(); page.setObjectName("overview")
        v = QVBoxLayout(page); v.setContentsMargins(36, 26, 36, 26); v.setSpacing(14)

        title = QLabel("我的记事本"); title.setObjectName("ovTitle")
        v.addWidget(title)
        self.ov_date = QLabel(); self.ov_date.setObjectName("ovDate")
        v.addWidget(self.ov_date)

        cards = QHBoxLayout(); cards.setSpacing(12)
        self.ov_cards = {}
        for key, cap in [("diary", "日记（篇）"), ("doc", "文档（个）"), ("words", "总字数")]:
            card = QWidget(); card.setObjectName("ovCard")
            cv = QVBoxLayout(card); cv.setContentsMargins(16, 12, 16, 12); cv.setSpacing(2)
            num = QLabel("0"); num.setObjectName("ovNum")
            lb = QLabel(cap); lb.setObjectName("ovCap")
            cv.addWidget(num); cv.addWidget(lb)
            cards.addWidget(card, 1)
            self.ov_cards[key] = num
        v.addLayout(cards)

        acts = QHBoxLayout(); acts.setSpacing(10)
        b_today = QPushButton("✍  写今天的日记"); b_today.setObjectName("ovPrimary")
        b_today.clicked.connect(self._ov_today)
        b_doc = QPushButton("📄  新建文档"); b_doc.setObjectName("ovGhost")
        b_doc.clicked.connect(lambda: (self.on_nav("doc"), self.tree_new_file()))
        acts.addWidget(b_today); acts.addWidget(b_doc)
        acts.addStretch(1)
        v.addLayout(acts)

        sub = QLabel("最近日记"); sub.setObjectName("ovSub")
        v.addWidget(sub)
        self.ov_recent = QListWidget(); self.ov_recent.setObjectName("ovRecent")
        self.ov_recent.itemClicked.connect(self._ov_open_recent)
        v.addWidget(self.ov_recent, 1)
        self.ov_version = QLabel("版本 %s · 更新日期 %s" % (APP_VERSION, APP_UPDATE_DATE))
        self.ov_version.setObjectName("ovCap")
        v.addWidget(self.ov_version)
        return page

    def _refresh_overview(self):
        today = date.today()
        self.ov_date.setText("%d 年 %d 月 %d 日   %s" % (
            today.year, today.month, today.day, WEEKDAYS[today.weekday()]))
        if not TREE_AVAILABLE:
            return
        diaries = [n for n in self.diary_tree.nodes.values() if n.kind == "diary"]
        docs = [n for n in self.doc_tree.nodes.values() if n.kind == "doc"]
        words = sum(len((n.data or {}).get("content") or "") for n in diaries)
        self.ov_cards["diary"].setText(str(len(diaries)))
        self.ov_cards["doc"].setText(str(len(docs)))
        self.ov_cards["words"].setText(str(words))
        self.ov_recent.clear()
        items = sorted(diaries, key=lambda n: ((n.data or {}).get("updatedAt") or 0),
                       reverse=True)[:12]
        for n in items:
            d = n.data or {}
            title = d.get("title") or "（无标题）"
            prev = (d.get("content") or "").replace("\n", " ").strip()[:26]
            it = QListWidgetItem("📖  %s    %s    %s" % (n.name, title, prev))
            it.setData(Qt.UserRole, n.name)
            self.ov_recent.addItem(it)
        if not items:
            it = QListWidgetItem("还没有日记，点击上方「写今天的日记」开始记录吧")
            it.setData(Qt.UserRole, "")
            self.ov_recent.addItem(it)

    def _ov_today(self):
        self.on_nav("diary")
        self.open_date(date.today().strftime(TIME_FMT))

    def _ov_open_recent(self, item):
        key = item.data(Qt.UserRole)
        if key:
            self.on_nav("diary")
            self.open_date(key)

    # ---------- 导航 ----------
    def _set_nav(self, key):
        for k, b in self.nav_buttons.items():
            if b.isCheckable():
                b.setChecked(k == key)

    def on_nav(self, key):
        """左侧图标栏：账号 / 首页 / 日记 / 文档（日历模块已移除）。"""
        if key == "account":
            self.open_my_info()
            return
        if key == "home":
            self.show_overview()
            return
        # 兼容旧入口：曾有「日历」导航，移除后统一落到日记模块，不再显示月历。
        if key == "calendar":
            key = "diary"
        self.switch_module("diary" if key == "diary" else "doc")

    def show_overview(self):
        self.flush_save(repaint=False)
        self._refresh_overview()
        self.stack.setCurrentIndex(1)
        self._set_nav("home")

    def _refresh_current_view(self):
        if self.current_module == "diary":
            self.open_date(self.current)
            return
        if self.current_node:
            self.doc_browser.reveal_node(self.current_node)
        else:
            self.doc_browser.refresh()

    def _reload_after_vault_switch(self):
        """切换/加载其它加密仓库后，从工作目录重新载入内存数据并刷新界面。

        之前只刷新界面视图，内存里的 entries / diary_tree / doc_tree 仍是旧仓库，
        之后任何保存或退出回写都会把刚加载的新仓库覆盖回旧数据。
        """
        self.loading = True
        try:
            self.entries = self.load_data()
            if TREE_AVAILABLE:
                # 重新读取刚还原到工作目录的树文件，并替换两个浏览器的数据源
                self.diary_tree = TreeStore(DIARY_TREE_FILE)
                self.doc_tree = TreeStore(DOC_TREE_FILE)
                self.diary_browser.store = self.diary_tree
                self.doc_browser.store = self.doc_tree
            self.current = date.today().strftime(TIME_FMT)
            self.view_year, self.view_month = date.today().year, date.today().month
            self.current_node = None
            self.md_source = None
            self.md_mode = False
            self.view_mode = "edit"
            self._dirty = self._content_dirty = False
        finally:
            self.loading = False
        if hasattr(self, "save_timer"):
            self.save_timer.stop()
        # 复用模块切换逻辑：重建日期节点、日历、目录树与编辑器状态
        self.switch_module(self.current_module)

    def prev_day(self):
        if self.current_module != "diary":
            return
        try:
            d = datetime.strptime(self.current, TIME_FMT).date() - timedelta(days=1)
            self.open_date(d.strftime(TIME_FMT))
        except Exception:
            pass

    def next_day(self):
        if self.current_module != "diary":
            return
        try:
            d = datetime.strptime(self.current, TIME_FMT).date() + timedelta(days=1)
            self.open_date(d.strftime(TIME_FMT))
        except Exception:
            pass

    # ---------- 预览 / 编辑 双模式 ----------
    def toggle_view_mode(self, checked=None):
        """点击模式按钮：编辑 <-> 预览（预览只读，日记与文档通用）。"""
        if self.view_mode == "edit":
            self.flush_save(repaint=False)   # 进入预览前先落盘
            self.set_view_mode("preview")
        else:
            self.set_view_mode("edit")

    def set_view_mode(self, mode):
        self.view_mode = "preview" if mode == "preview" else "edit"
        self._apply_view_mode()

    def _apply_view_mode(self):
        preview = (self.view_mode == "preview")
        # Markdown / 代码：预览时渲染，回到编辑时还原纯文本源码
        if preview:
            self._render_md_preview()
        else:
            self._restore_md_edit()
        # 内容区：预览模式全部只读
        # 状态没变就不要重设：对 1MB 级文档，重复 setReadOnly / setStyleSheet
        # 会触发整篇重新排版（实测 600ms+），是「打开大文档卡一下」的主因。
        if self.content.isReadOnly() != preview:
            self.content.setReadOnly(preview)
        self.title_edit.setReadOnly(preview)
        self.tags_edit.setReadOnly(preview)
        for b in self.mood_buttons.values():
            b.setEnabled(not preview)
        self.fmt_bar.setEnabled(not preview)
        self.size_combo.setEnabled(not preview)
        self.brush_btn.setEnabled(not preview)
        self.mode_btn.setChecked(preview)
        self.mode_btn.setText("👁 预览中 · 只读" if preview else "✎ 编辑中")
        pal = THEMES.get(getattr(self, "theme_key", DEFAULT_THEME), THEMES[DEFAULT_THEME])
        sheet = ("QTextEdit{background:%s;color:%s;}" % (pal["panel"], pal["text"])
                 if preview else "")
        if getattr(self, "_editor_sheet", None) != sheet:
            self._editor_sheet = sheet
            self.content.setStyleSheet(sheet)
        self.save_state.setText("预览模式 · 只读" if preview else "编辑模式")
        if TREE_AVAILABLE:
            # 预览模式禁止拖拽移动节点
            self.diary_browser.setDragEnabled(not preview)
            self.doc_browser.setDragEnabled(not preview)

    # ---------- Markdown / 代码 ----------
    def _md_palette(self):
        return THEMES.get(getattr(self, "theme_key", DEFAULT_THEME), THEMES[DEFAULT_THEME])

    def _is_md_doc(self, data):
        """是否按 Markdown 处理：手动标记 > .md 后缀 > 内容自动识别。"""
        if not MD_AVAILABLE or not isinstance(data, dict):
            return False
        if isinstance(data.get("md"), bool):
            return data["md"]
        if (data.get("ext") or "").lower() in (".md", ".markdown", ".mdown", ".mkd"):
            return True
        return looks_like_markdown(data.get("content") or "")

    def _sync_md_state(self, data=None):
        """打开文件时同步 Markdown 状态与按钮/提示文案。"""
        if not hasattr(self, "md_btn"):
            return
        data = data if isinstance(data, dict) else {}
        self.md_mode = self._is_md_doc(data)
        self.md_btn.setChecked(self.md_mode)
        body = data.get("content") or ""
        code_hint = (not self.md_mode) and MD_AVAILABLE and looks_like_code(body)
        if self.md_mode:
            tip = "Markdown 已开启：预览时渲染标题 / 列表 / 表格 / 代码块（点击可关闭）"
        elif code_hint:
            tip = "检测到代码/配置内容：预览时按代码块显示；点此可切换为 Markdown 模式"
        else:
            tip = "Markdown 模式：把当前文件按 Markdown 解析，预览时渲染"
        self.md_btn.setToolTip(tip)
        self.content.setPlaceholderText(
            "支持 Markdown：# 标题、- 列表、**加粗**、`代码`、```代码块```"
            if self.md_mode else "写下今天发生的事…")

    def _render_md_preview(self):
        """预览态：Markdown 渲染 / 代码块渲染。成功替换则返回 True。"""
        if not MD_AVAILABLE or self.md_source is not None:
            return False
        pal = self._md_palette()
        raw = self.content.toPlainText()
        if self.md_mode:
            html_text = md_render_markdown(raw, pal)
        elif looks_like_code(raw):
            html_text = md_render_code(raw, pal)
        else:
            return False
        self.md_source = raw
        self.content.setHtml(html_text)
        if IMG_AVAILABLE:
            try:
                image_support.cap_document_images(
                    self.content.document(), self._img_max_width())
            except Exception:
                pass
        self.content.setReadOnly(True)
        return True

    def _restore_md_edit(self):
        """从预览（渲染后）回到可编辑的纯文本源码。"""
        if self.md_source is None:
            return
        raw = self.md_source
        self.md_source = None
        self.loading = True
        try:
            self.content.setPlainText(raw)
        finally:
            self.loading = False

    def toggle_md_mode(self):
        """手动切换当前文件的 Markdown 模式（结果会记住）。"""
        if not MD_AVAILABLE:
            QMessageBox.information(self, "提示", "Markdown 组件不可用。")
            return
        if self.view_mode == "preview":
            self.set_view_mode("edit")
        self.md_mode = not self.md_mode
        self.md_source = None
        if self.md_mode:
            # Markdown 基于纯文本：保留文字，去掉富文本格式；图片转成 ![](路径) 语法
            plain = self.content.toPlainText()
            if IMG_AVAILABLE and self._doc_has_images():
                plain = self._doc_text_with_md_images()
            self.loading = True
            try:
                self.content.setPlainText(plain)
            finally:
                self.loading = False
        data = self.current_entry()
        if isinstance(data, dict):
            data["md"] = self.md_mode
        self.save_data()
        self._sync_md_state(data)
        self._apply_view_mode()
        self.save_state.setText("Markdown 已开启" if self.md_mode else "已切回普通文本")

    def insert_code_block(self):
        """插入 ``` 代码块；有选区则把选区包进代码块。"""
        if self.view_mode == "preview":
            self.set_view_mode("edit")
        if MD_AVAILABLE and not self.md_mode:
            self.toggle_md_mode()
        cur = self.content.textCursor()
        sel = cur.selectedText().replace("\u2029", "\n")
        if sel:
            cur.insertText("```\n%s\n```" % sel)
        else:
            cur.insertText("```\n\n```")
            cur.movePosition(QTextCursor.PreviousBlock)
            cur.movePosition(QTextCursor.EndOfBlock)
        self.content.setTextCursor(cur)
        self.content.setFocus()

    # ---------- 表格：插入 / 两种宽度模式 / 行列增删 ----------
    # 模式一 fit（适应窗口宽度）：表格宽 100%，各列等分百分比，窗口缩放时自动跟随；
    # 模式二 content（按内容调整）：表格与列宽都按单元格文字自动伸缩。
    # 两种模式都会随 Qt 的 toHtml → setHtml 原样恢复（width="100%" / 无固定宽度）。
    def _table_mode_format(self, base, cols, mode):
        try:
            f = QTextTableFormat(base)
        except Exception:
            f = QTextTableFormat()
        cols = max(1, int(cols or 1))
        if mode == "fit":
            f.setWidth(QTextLength(QTextLength.PercentageLength, 100))
            f.setColumnWidthConstraints(
                [QTextLength(QTextLength.PercentageLength, 100.0 / cols)] * cols)
        else:
            f.setWidth(QTextLength(QTextLength.VariableLength, 0))
            f.setColumnWidthConstraints(
                [QTextLength(QTextLength.VariableLength, 0)] * cols)
        return f

    def _table_mode_of(self, table):
        try:
            w = table.format().width()
            if w.type() == QTextLength.PercentageLength and w.rawValue() >= 99:
                return "fit"
        except Exception:
            pass
        return "content"

    def insert_table_dialog(self):
        """工具栏 / 菜单：弹出插入表格对话框（自定义行列 + 宽度模式）。"""
        if not hasattr(self, "content"):
            return
        self._ensure_edit_mode()
        dlg = QDialog(self)
        dlg.setWindowTitle("插入表格")
        dlg.setStyleSheet(STYLE)
        v = QVBoxLayout(dlg); v.setSpacing(10)
        tip = QLabel("自定义表格：设置行数与列数，并选择表格宽度模式（插入后也可在表格上右键随时切换 / 增删行列）。")
        tip.setWordWrap(True)
        v.addWidget(tip)
        form = QGridLayout(); form.setHorizontalSpacing(10); form.setVerticalSpacing(8)
        form.addWidget(QLabel("行数："), 0, 0)
        rows_spin = QSpinBox(); rows_spin.setRange(1, 100); rows_spin.setValue(3)
        form.addWidget(rows_spin, 0, 1)
        form.addWidget(QLabel("列数："), 0, 2)
        cols_spin = QSpinBox(); cols_spin.setRange(1, 30); cols_spin.setValue(3)
        form.addWidget(cols_spin, 0, 3)
        form.addWidget(QLabel("宽度模式："), 1, 0)
        mode_combo = QComboBox()
        mode_combo.addItem("适应窗口宽度（随窗口大小自动调整）", "fit")
        mode_combo.addItem("按内容调整（列宽随单元格内容自动调整）", "content")
        form.addWidget(mode_combo, 1, 1, 1, 3)
        header_chk = QCheckBox("首行作为表头（加粗并加底色）")
        header_chk.setChecked(True)
        form.addWidget(header_chk, 2, 0, 1, 4)
        v.addLayout(form)
        btns = QHBoxLayout(); btns.addStretch(1)
        okb = QPushButton("插入"); okb.setObjectName("modeBtn"); okb.setDefault(True)
        okb.clicked.connect(dlg.accept)
        cb = QPushButton("取消"); cb.setObjectName("modeBtn"); cb.clicked.connect(dlg.reject)
        btns.addWidget(okb); btns.addWidget(cb)
        v.addLayout(btns)
        if dlg.exec_() != QDialog.Accepted:
            return
        self.insert_table(rows_spin.value(), cols_spin.value(),
                          mode=mode_combo.currentData() or "fit",
                          header=header_chk.isChecked())

    def insert_table(self, rows, cols, mode="fit", header=True):
        """在光标处插入表格（Markdown 模式插入管道表格源码，富文本模式插入真表格）。"""
        if not hasattr(self, "content"):
            return
        rows = max(1, min(int(rows or 1), 200))
        cols = max(1, min(int(cols or 1), 40))
        if self.view_mode == "preview":
            self.set_view_mode("edit")
        if self.md_mode and MD_AVAILABLE:
            lines = []
            if header:
                lines.append("| " + " | ".join("列%d" % (c + 1) for c in range(cols)) + " |")
            else:
                lines.append("| " + " | ".join("  " for _ in range(cols)) + " |")
            lines.append("| " + " | ".join("---" for _ in range(cols)) + " |")
            for _ in range(max(0, rows - 1)):
                lines.append("| " + " | ".join("  " for _ in range(cols)) + " |")
            cur = self.content.textCursor()
            prefix = "" if cur.atBlockStart() else "\n"
            suffix = "" if cur.atBlockEnd() else "\n"
            cur.insertText(prefix + "\n".join(lines) + suffix)
            self.content.setTextCursor(cur)
            self.content.setFocus()
            return
        cur = self.content.textCursor()
        fmt = QTextTableFormat()
        fmt.setBorder(1)
        fmt.setCellPadding(5)
        fmt.setCellSpacing(0)
        fmt.setMargin(2)
        fmt = self._table_mode_format(fmt, cols, mode)
        try:
            table = cur.insertTable(rows, cols, fmt)
        except Exception as e:
            QMessageBox.warning(self, "提示", "插入表格失败：%s" % e)
            return
        # 部分 Qt 版本 insertTable 会重置列宽约束，插入后再确认一次模式
        try:
            table.setFormat(self._table_mode_format(table.format(), cols, mode))
        except Exception:
            pass
        if header:
            try:
                pal = self._md_palette()
                bg = QColor(pal.get("hover", "#f3ece4")); bg.setAlpha(255)
                for c in range(cols):
                    cell = table.cellAt(0, c)
                    cf = QTextTableCellFormat()
                    cf.setBackground(bg)
                    cell.setFormat(cf)
                    cc = cell.firstCursorPosition()
                    bf = QTextCharFormat()
                    bf.setFontWeight(QFont.Bold)
                    cc.setBlockCharFormat(bf)
            except Exception:
                pass
        try:
            self.content.setTextCursor(table.cellAt(0, 0).firstCursorPosition())
        except Exception:
            pass
        self._dirty = True
        self._content_dirty = True
        self.schedule_save()
        self.content.setFocus()

    def _table_pos_at(self, pos):
        """光标/点击位置所在表格的起始位置；不在表格里返回 -1。"""
        try:
            doc = self.content.document()
            cur = QTextCursor(doc)
            cur.setPosition(max(0, min(int(pos), max(0, doc.characterCount() - 1))))
            tbl = cur.currentTable()
            if tbl is not None:
                return tbl.firstPosition()
        except Exception:
            pass
        return -1

    def _table_by_pos(self, table_pos):
        try:
            doc = self.content.document()
            cur = QTextCursor(doc)
            cur.setPosition(max(0, int(table_pos)))
            return cur.currentTable()
        except Exception:
            return None

    def set_table_mode(self, table_pos, mode):
        """切换表格宽度模式：fit=适应窗口宽度 / content=按单元格内容调整。"""
        tbl = self._table_by_pos(table_pos)
        if tbl is None:
            return
        mode = "fit" if mode == "fit" else "content"
        try:
            tbl.setFormat(self._table_mode_format(tbl.format(), tbl.columns(), mode))
        except Exception:
            return
        self._dirty = True
        self._content_dirty = True
        self.schedule_save()
        self.save_state.setText("表格宽度：%s" % ("适应窗口" if mode == "fit" else "按内容调整"))

    def _edit_table(self, table_pos, action, row=None, col=None):
        """表格行列操作：add_row_below / add_row_above / add_col_right /
        add_col_left / del_row / del_col / del_table。"""
        tbl = self._table_by_pos(table_pos)
        if tbl is None:
            return
        doc = self.content.document()
        mode = self._table_mode_of(tbl)
        if row is None or col is None:
            cur_pos = self.content.textCursor().position()
            cur = QTextCursor(doc)
            cur.setPosition(max(0, min(cur_pos, max(0, doc.characterCount() - 1))))
            cell = None
            try:
                cell = tbl.cellAt(cur)
                if not cell.isValid():
                    cell = None
            except Exception:
                cell = None
            row = cell.row() if cell is not None else 0
            col = cell.column() if cell is not None else 0
        row = max(0, min(int(row), tbl.rows() - 1))
        col = max(0, min(int(col), tbl.columns() - 1))
        rows, cols = tbl.rows(), tbl.columns()
        anchor_pos = -1
        try:
            if action == "add_row_below":
                tbl.insertRows(row + 1, 1)
            elif action == "add_row_above":
                tbl.insertRows(row, 1)
            elif action == "add_col_right":
                tbl.insertColumns(col + 1, 1)
            elif action == "add_col_left":
                tbl.insertColumns(col, 1)
            elif action == "del_row":
                if rows <= 1:
                    action = "del_table"
                else:
                    tbl.removeRows(row, 1)
            elif action == "del_col":
                if cols <= 1:
                    action = "del_table"
                else:
                    tbl.removeColumns(col, 1)
            if action == "del_table":
                # 整表删除：从表格起始位置选到末尾后删除（不破坏表格前后段落）
                c = QTextCursor(doc)
                c.setPosition(tbl.firstPosition())
                c.setPosition(tbl.lastPosition() + 1, QTextCursor.KeepAnchor)
                c.removeSelectedText()
                anchor_pos = -1
            else:
                # 行列数变化后按原模式重设列宽约束（适应窗口重新等分 / 内容模式保持自动）
                try:
                    tbl.setFormat(self._table_mode_format(tbl.format(), tbl.columns(), mode))
                except Exception:
                    pass
                r2 = min(row, tbl.rows() - 1)
                c2 = min(col, tbl.columns() - 1)
                anchor_pos = tbl.cellAt(max(0, r2), max(0, c2)).firstCursorPosition().position()
        except Exception as e:
            QMessageBox.warning(self, "提示", "表格操作失败：%s" % e)
            return
        if anchor_pos >= 0:
            try:
                cc = QTextCursor(doc)
                cc.setPosition(anchor_pos)
                self.content.setTextCursor(cc)
            except Exception:
                pass
        self._dirty = True
        self._content_dirty = True
        self.schedule_save()
        self.content.setFocus()

    # ---------- 图片：插入 / 粘贴 / 另存为 ----------
    def _img_max_width(self):
        """正文允许的图片最大显示宽度（随窗口自适应，避免撑出横向滚动条）。"""
        try:
            w = self.content.viewport().width() - 56
        except Exception:
            w = image_support.MAX_INSERT_WIDTH
        return max(220, min(image_support.MAX_INSERT_WIDTH, w))

    def _doc_has_images(self, plain=None):
        """当前正文里是否含图片对象（先用对象符快速排除，避免逐段扫描大文档）。"""
        if not IMG_AVAILABLE:
            return False
        try:
            if plain is None:
                plain = self.content.toPlainText()
            if "\ufffc" not in plain:
                return False
        except Exception:
            pass
        try:
            doc = self.content.document()
            blk = doc.begin()
            while blk.isValid():
                it = blk.begin()
                while not it.atEnd():
                    fr = it.fragment()
                    if fr.isValid() and fr.charFormat().objectType() == QTextFormat.ImageObject:
                        return True
                    it += 1
                blk = blk.next()
        except Exception:
            pass
        return False

    def _doc_text_with_md_images(self):
        """把正文转成纯文本，图片位置写成 ![](图片/xxx.png)，用于切到 Markdown 模式。"""
        out = []
        try:
            doc = self.content.document()
            blk = doc.begin()
            while blk.isValid():
                parts = []
                it = blk.begin()
                while not it.atEnd():
                    fr = it.fragment()
                    if fr.isValid():
                        if fr.charFormat().objectType() == QTextFormat.ImageObject:
                            name = fr.charFormat().toImageFormat().name()
                            parts.append("![](%s)" % name)
                        else:
                            parts.append(fr.text())
                    it += 1
                out.append("".join(parts))
                blk = blk.next()
        except Exception:
            return self.content.toPlainText()
        return "\n".join(out)

    def _ensure_edit_mode(self):
        """插入图片前先回到编辑态（预览态是只读的）。"""
        if self.view_mode == "preview":
            self.set_view_mode("edit")

    def insert_image_dialog(self):
        """工具栏 / 菜单：从本地选择图片插入到正文（可多选）。"""
        if not IMG_AVAILABLE:
            QMessageBox.information(self, "提示", "图片组件不可用。")
            return
        self._ensure_edit_mode()
        paths, _ = QFileDialog.getOpenFileNames(
            self, "插入图片（可多选）", "",
            "图片 (*.png *.jpg *.jpeg *.gif *.bmp *.webp *.tif *.tiff);;所有文件 (*)")
        if not paths:
            return
        n = self.insert_image_files(paths)
        if n:
            self.save_state.setText("已插入 %d 张图片" % n)
        else:
            QMessageBox.warning(self, "提示", "这些文件不是可识别的图片格式。")

    def insert_image_files(self, paths):
        """把本地图片文件复制进 图片/ 目录并插入正文，返回成功张数。"""
        if not IMG_AVAILABLE or not paths:
            return 0
        self._ensure_edit_mode()
        n = 0
        for p in paths:
            saved = image_support.import_file(p)
            if saved and self._insert_saved_image(saved):
                n += 1
        return n

    def insert_image_object(self, img):
        """插入一张位图（剪贴板截图 / 粘贴的图片）。"""
        if not IMG_AVAILABLE or img is None:
            return False
        self._ensure_edit_mode()
        saved = image_support.save_qimage(img)
        if not saved:
            return False
        return self._insert_saved_image(saved)

    def _insert_saved_image(self, saved):
        """把已经落盘的图片插入光标处：Markdown 模式写语法，普通模式插图片对象。"""
        if not saved:
            return False
        rel = image_support.rel_path(saved)
        cur = self.content.textCursor()
        if self.md_mode:
            # Markdown 以纯文本保存，图片写成 ![](图片/xxx.png)，预览时再渲染
            prefix = "" if cur.atBlockStart() else "\n"
            suffix = "" if cur.atBlockEnd() else "\n"
            cur.insertText("%s![](%s)%s" % (prefix, rel, suffix))
            self.content.setTextCursor(cur)
            if self.view_mode == "preview":
                self._render_md_preview()
            return True
        w, h = image_support.image_size(saved)
        nw, nh = image_support.fit_size(w, h, self._img_max_width())
        fmt = QTextImageFormat()
        fmt.setName(rel)
        if nw:
            fmt.setWidth(nw)
            fmt.setHeight(nh)
        # 图片独占一段，上下各留一行，避免和大段文字挤在一起
        if cur.block().text().strip():
            cur.insertBlock()
        cur.insertImage(fmt)
        cur.insertBlock()
        cur.setCharFormat(QTextCharFormat())
        self.content.setTextCursor(cur)
        self.content.setFocus()
        return True

    def paste_image(self):
        """菜单项「粘贴图片」：把剪贴板里的图片（或图片文件）插入正文。"""
        if not IMG_AVAILABLE:
            return
        cb = QApplication.clipboard()
        md = cb.mimeData()
        if md is not None and md.hasImage():
            img = QImage(md.imageData())
            if not img.isNull() and self.insert_image_object(img):
                self.save_state.setText("已粘贴图片")
                return
        if md is not None and md.hasUrls():
            paths = [u.toLocalFile() for u in md.urls()
                     if u.isLocalFile() and image_support.is_image_file(u.toLocalFile())]
            if paths and self.insert_image_files(paths):
                return
        QMessageBox.information(
            self, "提示",
            "剪贴板里没有图片。\n\n截图或复制图片后，直接在正文里按 Ctrl+V 即可粘贴。")

    def _content_menu_hook(self, menu, cursor):
        """正文右键菜单：在表格里追加「宽度模式 / 行列增删」，在图片上追加图片操作。"""
        if cursor is None:
            return
        if self.view_mode != "preview":
            table_pos = self._table_pos_at(cursor.position())
            if table_pos >= 0:
                tbl = self._table_by_pos(table_pos)
                mode = self._table_mode_of(tbl) if tbl is not None else "fit"
                row = col = 0
                try:
                    cc = QTextCursor(self.content.document())
                    cc.setPosition(cursor.position())
                    cell = tbl.cellAt(cc)
                    if cell.isValid():
                        row, col = cell.row(), cell.column()
                except Exception:
                    pass
                menu.addSeparator()
                sub = menu.addMenu("表格宽度模式")
                a_fit = sub.addAction("适应窗口宽度（随窗口自动伸缩）")
                a_fit.setCheckable(True); a_fit.setChecked(mode == "fit")
                a_fit.triggered.connect(
                    lambda checked=False, p=table_pos: self.set_table_mode(p, "fit"))
                a_cnt = sub.addAction("按内容调整（列宽随单元格内容）")
                a_cnt.setCheckable(True); a_cnt.setChecked(mode == "content")
                a_cnt.triggered.connect(
                    lambda checked=False, p=table_pos: self.set_table_mode(p, "content"))
                menu.addSeparator()
                for label, act in [
                    ("在上方插入行", "add_row_above"),
                    ("在下方插入行", "add_row_below"),
                    ("在左侧插入列", "add_col_left"),
                    ("在右侧插入列", "add_col_right"),
                ]:
                    a = menu.addAction(label)
                    a.triggered.connect(
                        lambda checked=False, p=table_pos, act=act, r=row, c=col:
                        self._edit_table(p, act, r, c))
                menu.addSeparator()
                for label, act in [
                    ("删除当前行", "del_row"),
                    ("删除当前列", "del_col"),
                    ("删除整个表格", "del_table"),
                ]:
                    a = menu.addAction(label)
                    a.triggered.connect(
                        lambda checked=False, p=table_pos, act=act, r=row, c=col:
                        self._edit_table(p, act, r, c))
        if not IMG_AVAILABLE:
            return
        fmt, pos = image_format_at(self.content.document(), cursor.position())
        if fmt is None:
            return
        name = fmt.name()
        menu.addSeparator()
        a1 = menu.addAction("图片另存为…")
        a1.triggered.connect(lambda: self.save_image_as(name))
        a2 = menu.addAction("复制图片")
        a2.triggered.connect(lambda: self.copy_image_to_clipboard(name))
        menu.addSeparator()
        a3 = menu.addAction("适应窗口宽度")
        a3.triggered.connect(lambda: self.set_image_width(pos, self._img_max_width()))
        a4 = menu.addAction("原始大小")
        a4.triggered.connect(lambda: self.set_image_width(pos, 0))
        menu.addSeparator()
        a5 = menu.addAction("删除这张图片")
        a5.triggered.connect(lambda: self.delete_image_at(pos))

    def set_image_width(self, pos, width):
        """调整图片显示尺寸（width<=0 表示原图尺寸）。"""
        doc = self.content.document()
        fmt, p = image_format_at(doc, pos)
        if fmt is None:
            return
        name = fmt.name()
        w, h = image_support.image_size(name)
        if not w:
            w, h = fmt.width(), fmt.height()
        if width and width > 0:
            nw, nh = image_support.fit_size(w, h, width)
        else:
            nw, nh = w, h
        nf = QTextImageFormat()
        nf.setName(name)
        if nw:
            nf.setWidth(nw)
            nf.setHeight(nh)
        cur = QTextCursor(doc)
        cur.setPosition(pos)
        cur.setPosition(pos + 1, QTextCursor.KeepAnchor)
        cur.setCharFormat(nf)
        self.content.setTextCursor(cur)
        self.flush_save(repaint=False)

    def delete_image_at(self, pos):
        doc = self.content.document()
        cur = QTextCursor(doc)
        cur.setPosition(pos)
        cur.setPosition(pos + 1, QTextCursor.KeepAnchor)
        cur.removeSelectedText()
        self.flush_save(repaint=False)

    def copy_image_to_clipboard(self, src):
        img = image_support.load_image(src)
        if img is None or img.isNull():
            QMessageBox.information(self, "提示", "图片已丢失，无法复制。")
            return
        QApplication.clipboard().setImage(img)
        self.save_state.setText("图片已复制到剪贴板")

    def save_image_as(self, src):
        """把正文里的某张图片另存到本地电脑。"""
        img = image_support.load_image(src)
        if img is None or img.isNull():
            QMessageBox.warning(self, "提示", "图片文件已丢失，无法另存。")
            return
        disk_path = image_support.resolve_path(src)
        base = os.path.basename(disk_path) if disk_path else "图片.png"
        try:
            from PyQt5.QtCore import QStandardPaths
            pics = QStandardPaths.writableLocation(QStandardPaths.PicturesLocation)
        except Exception:
            pics = ""
        start = os.path.join(pics, base) if pics else os.path.join(os.path.expanduser("~"), base)
        path, _ = QFileDialog.getSaveFileName(
            self, "图片另存为", start,
            "PNG (*.png);;JPEG (*.jpg);;BMP (*.bmp);;所有文件 (*)")
        if not path:
            return
        try:
            ext = os.path.splitext(path)[1].lower()
            if disk_path and ext == os.path.splitext(disk_path)[1].lower():
                shutil.copyfile(disk_path, path)          # 同格式：直接复制，零损失
            elif not img.save(path):
                img.save(path + ".png")
                path = path + ".png"
            QMessageBox.information(self, "完成", "图片已保存到：\n%s" % path)
        except Exception as e:
            QMessageBox.warning(self, "错误", "保存失败：%s" % e)

    def _doc_image_sources(self):
        """收集当前文档里所有图片的 src（富文本 + Markdown 两种来源）。

        富文本部分直接遍历文档片段的 ImageObject 取 name，避免为大文档调用
        content.toHtml() 重新序列化整篇 HTML。
        """
        srcs = []
        if IMG_AVAILABLE:
            try:
                doc = self.content.document()
                blk = doc.begin()
                while blk.isValid():
                    it = blk.begin()
                    while not it.atEnd():
                        fr = it.fragment()
                        if (fr.isValid()
                                and fr.charFormat().objectType() == QTextFormat.ImageObject):
                            name = fr.charFormat().toImageFormat().name()
                            if name:
                                srcs.append(name)
                        it += 1
                    blk = blk.next()
            except Exception:
                try:
                    srcs.extend(list(image_support.iter_img_srcs(self.content.toHtml() or "")))
                except Exception:
                    pass
        md = None
        if self.md_source is not None:
            md = self.md_source
        elif self.md_mode:
            md = self.content.toPlainText()
        elif self.current_node:
            try:
                store = self.diary_tree if self.current_module == "diary" else self.doc_tree
                node = store.get(self.current_node) if store else None
                md = (node.data or {}).get("content") if node else None
            except Exception:
                md = None
        if md:
            srcs.extend(re.findall(r'!\[[^\]]*\]\(([^)\s]+)\)', md))
        out = []
        for s in srcs:
            p = image_support.resolve_path(s)
            if p and p not in out:
                out.append(p)
        return out

    def export_doc_images(self):
        """把当前文档里的全部图片一次性导出到本地文件夹。"""
        if not IMG_AVAILABLE:
            return
        self.flush_save(repaint=False)
        paths = self._doc_image_sources()
        if not paths:
            QMessageBox.information(self, "提示", "当前文档里没有图片。")
            return
        try:
            from PyQt5.QtCore import QStandardPaths
            home = QStandardPaths.writableLocation(QStandardPaths.PicturesLocation)
        except Exception:
            home = ""
        out_dir = QFileDialog.getExistingDirectory(self, "选择保存图片的文件夹", home or "")
        if not out_dir:
            return
        n = 0
        for p in paths:
            try:
                name = os.path.basename(p)
                dst = os.path.join(out_dir, name)
                i = 1
                while os.path.exists(dst) and os.path.abspath(dst) != os.path.abspath(p):
                    stem, ext = os.path.splitext(name)
                    dst = os.path.join(out_dir, "%s_%d%s" % (stem, i, ext))
                    i += 1
                shutil.copyfile(p, dst)
                n += 1
            except Exception:
                continue
        QMessageBox.information(self, "完成", "已导出 %d 张图片到：\n%s" % (n, out_dir))

    def clean_orphan_images(self):
        """删除没有被任何文件引用的图片，释放空间。"""
        if not IMG_AVAILABLE:
            return
        self.flush_save(repaint=False)
        files = image_support.list_files()
        if not files:
            QMessageBox.information(self, "提示", "图片目录里还没有图片。")
            return
        blob = []
        for store in (self.doc_tree, self.diary_tree):
            if not store:
                continue
            for nd in store.nodes.values():
                d = nd.data or {}
                try:
                    blob.append(json.dumps(d, ensure_ascii=False, default=str))
                except Exception:
                    pass
                # 正文 HTML 超过阈值会被压缩成 z1:base64，图片引用不在 JSON 明文里；
                # 必须解包后一并参与引用匹配，否则只被压缩 HTML 引用的图片会被误删。
                if isinstance(d, dict):
                    h = d.get("content_html")
                    if html_store.is_packed(h):
                        try:
                            blob.append(html_store.unpack(h))
                        except Exception:
                            pass
        for f in (DIARY_TREE_FILE, DOC_TREE_FILE, DATA_FILE, DOC_FILE):
            try:
                with open(f, "r", encoding="utf-8") as fh:
                    blob.append(fh.read())
            except Exception:
                pass
        text = "\n".join(blob)
        orphans = [p for p in files if os.path.basename(p) not in text]
        if not orphans:
            QMessageBox.information(
                self, "提示", "共 %d 张图片，全部都在使用中，无需清理。" % len(files))
            return
        total = sum(os.path.getsize(p) for p in orphans if os.path.exists(p))
        if QMessageBox.question(
                self, "清理未使用的图片",
                "图片目录共 %d 张图片，其中 %d 张没有被任何日记/文档引用，"
                "合计 %s。\n\n是否删除这些图片？" % (len(files), len(orphans), human_size(total)),
                QMessageBox.Yes | QMessageBox.No) != QMessageBox.Yes:
            return
        dead = 0
        for p in orphans:
            try:
                os.remove(p)
                dead += 1
            except OSError:
                continue
        QMessageBox.information(self, "完成", "已删除 %d 张图片，释放 %s。"
                                % (dead, human_size(total)))

    # ---------- 界面风格（10 套主题） ----------
    def apply_theme(self, key, persist=True):
        """切换界面风格：立即生效、全局应用，并记住选择。

        性能要点：QSS 由 QApplication 统一持有，主窗口不再保留一份自身的
        样式表（否则每次切换要做两次全量 polish，1MB 级文档下会触发富文本
        整篇重排，10 套主题连切实测 >3.5s）；样式内容没变时直接跳过设置，
        正文字色也用脏标记避免重复排版。
        """
        global STYLE, CURRENT_THEME
        if key not in THEMES:
            return
        STYLE = build_style(key)
        CURRENT_THEME = key
        self.theme_key = key
        self.colors = THEMES[key]
        app = QApplication.instance()
        if app is not None:
            if app.styleSheet() != STYLE:
                app.setStyleSheet(STYLE)   # 全局一次即可覆盖主窗口及所有子控件，
                                           # 之后新建的对话框/弹窗也自动跟随
            # 兼容旧版本曾在主窗口上设过 QSS：清空一次，之后完全交给 app 级，
            # 避免窗口级旧样式覆盖新主题，也避免每次切换重复全量重算。
            if self.styleSheet():
                self.setStyleSheet("")
        elif self.styleSheet() != STYLE:
            self.setStyleSheet(STYLE)
        if persist:
            save_theme_key(key)
        # 勾选状态
        for k, act in getattr(self, "theme_actions", {}).items():
            act.setChecked(k == key)
        if hasattr(self, "menu_hint"):
            self.menu_hint.setText("风格：%s · 数据：日记数据.json" % theme_label(key))
        if hasattr(self, "content"):
            # 只更新正文底色（预览模式有独立底色），不打断“已保存”状态文字；
            # 用脏标记避免相同样式反复触发大文档重新排版。
            pal = THEMES.get(key, THEMES[DEFAULT_THEME])
            sheet = ("QTextEdit{background:%s;color:%s;}" % (pal["panel"], pal["text"])
                     if self.view_mode == "preview" else "")
            if getattr(self, "_editor_sheet", None) != sheet:
                self._editor_sheet = sheet
                self.content.setStyleSheet(sheet)
            # 预览中的 Markdown / 代码按新主题重新配色
            if self.md_source is not None:
                raw = self.md_source
                self.md_source = None
                self.loading = True
                try:
                    self.content.setPlainText(raw)
                finally:
                    self.loading = False
                self._render_md_preview()
        if hasattr(self, "titlebar"):
            self.titlebar.update()

    def _update_entry_count(self):
        """刷新左侧标题右侧的条目计数（日记/文档分别统计）。"""
        if not TREE_AVAILABLE:
            return
        tree = self._active_tree()
        if not tree:
            return
        n = sum(1 for node in tree.nodes.values() if node.kind in ("diary", "doc"))
        self.entry_count.setText("共 %d 项" % n)

    def _current_folder(self, browser=None, tree=None):
        """当前选中的目录层级：选中目录→该目录；选中文件→其父目录；无选中→根。"""
        tree = tree or (self.diary_tree if self.current_module == "diary" else self.doc_tree)
        if not tree:
            return None
        if browser is None:
            browser = self.diary_browser if self.current_module == "diary" else self.doc_browser
        item = browser.currentItem() if browser else None
        node = tree.get(getattr(item, "node_id", None)) if item else None
        if not node:
            return tree.root
        return node.id if node.kind == "folder" else (node.parent or tree.root)

    # ---------- 模块切换 ----------
    def switch_module(self, module, _skip_open=False):
        """切换 日记 / 文档（栈回到编辑器页）。

        _skip_open=True 供 open_date 切入日记模块时使用，避免先打开旧日期再打开新日期。
        """
        self.flush_save(repaint=False)
        if hasattr(self, "stack"):
            self.stack.setCurrentIndex(0)
        if module == "me":
            # 兼容旧入口：弹出账号面板
            self.open_my_info()
            return
        self.current_module = module
        for k in ("diary", "doc"):
            if k in self.nav_buttons:
                self.nav_buttons[k].setChecked(k == module)
        if module == "diary":
            # 日记模式：显示 eDiary 风格日期盘；文档模式才隐藏。
            self.cal_head.show(); self.cal_widget.show()
            self.render_calendar()
            self.date_title.show(); self.date_week.show()
            self.btn_prev_day.show(); self.btn_next_day.show()
            self.list_title.setText("日记列表")
            self.doc_export_btn.hide()
            self.title_edit.setPlaceholderText("给今天起个标题…")
            self.footer_tip.setText("日记按天生成 · Ctrl+S 立即保存")
            if TREE_AVAILABLE:
                self.doc_browser.hide(); self.diary_browser.show()
                self._ensure_today_node()
                if not _skip_open:
                    self.open_date(self.current)
                self.diary_browser.expandAll()   # 按目录层级完整显示
            else:
                self.render_list()
            self._update_entry_count()
        else:
            self.cal_head.hide(); self.cal_widget.hide()
            # 文档不设置日期：隐藏日历、星期与前后日切换；标题区显示文档名（非日期）
            self.date_title.show(); self.date_week.hide()
            self.btn_prev_day.hide(); self.btn_next_day.hide()
            self.list_title.setText("文档目录")
            self.doc_export_btn.show()
            self.title_edit.setPlaceholderText("文档标题")
            self.footer_tip.setText("支持目录层级、右键导入导出、移动与合并 · Ctrl+S 立即保存")
            if TREE_AVAILABLE:
                self.diary_browser.hide(); self.doc_browser.show()
                self.doc_browser.refresh()
                self.doc_browser.expandAll()
                # 当前打开的节点不属于文档树时（刚从日记切过来）：清空编辑器并
                # 解除 current_node，避免编辑内容写不到任何节点而静默丢失。
                if not (self.doc_tree and self.current_node
                        and self.doc_tree.get(self.current_node)):
                    self.current_node = None
                    self.md_source = None
                    self.md_mode = False
                    self._sync_md_state({})
                    self.loading = True
                    try:
                        self.title_edit.clear()
                        self.tags_edit.clear()
                        self.content.clear()
                    finally:
                        self.loading = False
                    self._dirty = self._content_dirty = False
            self.date_title.setText("")
            self.date_week.setText("")
            self._update_entry_count()
            self._apply_view_mode()
            if TREE_AVAILABLE and self.current_node is None:
                self.save_state.setText("请选择或导入一个文档")

    def _ensure_today_node(self):
        """确保今天有日记节点（日记按天生成）。"""
        if not self.diary_tree:
            return
        key = date.today().strftime(TIME_FMT)
        node = self.diary_tree.find_by_name(key, "diary")
        if not node:
            node = self.diary_tree.add(key, "diary", self.diary_tree.root,
                                       {"date": key, "title": "", "content": "",
                                        "content_html": "", "tags": "", "mood": "",
                                        "updatedAt": 0})
            self.diary_tree.save()
            self.diary_browser.refresh()
        self.current = key
        self.current_node = node.id

    def on_tree_open(self, node_id, node):
        """树节点点击：加载对应内容到编辑器。"""
        self.flush_save(repaint=False)
        # 容错：调用方可能只给 id（或传入失效节点），统一从当前模块的树里取
        if node is None:
            store = self.diary_tree if self.current_module == "diary" else self.doc_tree
            node = store.get(node_id) if store else None
        if node is None:
            return
        self.current_node = node.id
        self.loading = True
        data = node.data or {}
        self.title_edit.setText(data.get("title", ""))
        self.tags_edit.setText(data.get("tags", ""))
        html_text = html_store.unpack(data.get("content_html") or "")
        repaired = False
        if IMG_AVAILABLE and isinstance(data, dict) and data:
            # 打开时顺手修复历史数据里内嵌 data:image（落盘为 图片/xxx）
            # 及旧版导入损坏的图片文档（用原文件/原始 base64 恢复显示）
            try:
                ext = (data.get("ext") or "").lower()
                is_img = bool(data.get("img")) or bool(
                    ext and image_support.is_image_file("x" + ext))
                if is_img or "data:image" in html_text.lower():
                    if repair_embedded_images_in_data(data):
                        html_text = html_store.unpack(data.get("content_html") or "")
                        repaired = True
            except Exception:
                pass
        if html_text:
            self.content.setHtml(html_text)
        else:
            self.content.setPlainText(data.get("content", ""))
        if IMG_AVAILABLE and not data.get("md") and "<img" in html_text:
            # 老数据里的图片可能没有宽度（内嵌 base64 / 原始尺寸），统一缩到可视宽度
            try:
                image_support.cap_document_images(
                    self.content.document(), self._img_max_width())
            except Exception:
                pass
        self.loading = False
        # 刚加载完的节点是「干净」的，清掉脏标记，避免下次保存无谓地写盘
        self._dirty = self._content_dirty = False
        if repaired:
            try:
                store = self.diary_tree if self.current_module == "diary" else self.doc_tree
                if store:
                    store.mark_dirty()
                    store.save()
            except Exception:
                pass
        # Markdown：自动识别（.md 后缀 / 明确的 Markdown 结构 / 上次手动选择）
        self.md_source = None
        self._sync_md_state(data)
        if self.current_module == "diary":
            self.date_title.setText(node.name)
            # 日期节点才更新日历/星期；万一是异常命名的节点，只显示名称，不让程序崩
            try:
                d = datetime.strptime(node.name, TIME_FMT).date()
                self.current = node.name
                self.view_year, self.view_month = d.year, d.month
                self.date_week.setText(WEEKDAYS[d.weekday()])
            except ValueError:
                self.date_week.setText("")
            self.render_moods()
            self.render_calendar()
        else:
            # 文档模块不设置日期：只显示文档名称，不显示日期/星期
            self.date_title.setText("📄 " + node.name)
            self.date_week.setText("")
        self._apply_view_mode()
        self.update_wordcount()
        self._update_entry_count()
        if TREE_AVAILABLE and self.current_node:
            try:
                browser = self.diary_browser if self.current_module == "diary" else self.doc_browser
                browser.select_node(node_id)   # 让当前打开的节点在树中高亮
            except Exception:
                pass

    def on_node_renamed(self, node):
        """树里改名后：如果改的正是当前打开的文件，同步标题/日期区显示。"""
        if node is None or node.id != self.current_node:
            return
        self.loading = True
        try:
            if self.current_module == "diary" and node.kind == "diary":
                self.current = node.name
                self.date_title.setText(node.name)
                try:
                    d = datetime.strptime(node.name, TIME_FMT).date()
                    self.view_year, self.view_month = d.year, d.month
                    self.date_week.setText(WEEKDAYS[d.weekday()])
                except Exception:
                    pass
                self.render_calendar()
            elif self.current_module == "doc":
                self.title_edit.setText(node.name)
                self.date_title.setText("📄 " + node.name)
        finally:
            self.loading = False

    def on_external_drop(self, node_id, source_module, target_parent):
        """跨模块拖拽：把节点从一个模块移动到另一个模块。"""
        src = self.diary_tree if source_module == "diary" else self.doc_tree
        dst = self.doc_tree if source_module == "diary" else self.diary_tree
        node = src.get(node_id)
        if not node:
            return False
        # 日记仅接受 diary 类型，文档仅接受 doc 类型
        if source_module == "diary" and node.kind != "diary":
            QMessageBox.information(self, "提示", "日记模块只能移动日记节点。")
            return False
        if source_module == "doc" and node.kind not in ("doc", "folder"):
            return False
        src.nodes.pop(node_id, None)
        node.parent = target_parent
        dst.nodes[node_id] = node
        # 直接改了 nodes 字典，必须显式标脏，否则 TreeStore.save() 的脏标记
        # 优化会跳过写盘，跨模块拖拽的结果重启后就丢了。
        src.mark_dirty(); dst.mark_dirty()
        src.save(); dst.save()
        return True

    def _active_tree(self):
        return self.diary_tree if self.current_module == "diary" else self.doc_tree

    def _active_browser(self):
        return self.diary_browser if self.current_module == "diary" else self.doc_browser

    def tree_new_folder(self):
        tree, browser = self._active_tree(), self._active_browser()
        if not tree:
            return
        if TREE_AVAILABLE:
            dlg = RenameDialog(self, "新建目录", "目录名称：", "")
            if dlg.exec_() != QDialog.Accepted or not dlg.value():
                return
            name = dlg.value()
        else:
            name, ok = QInputDialog.getText(self, "新建目录", "目录名称：")
            if not ok or not name.strip():
                return
        n = tree.add_folder(name.strip(), self._current_folder(browser, tree))
        tree.save(); browser.reveal_node(n.id)

    def tree_new_file(self):
        tree, browser = self._active_tree(), self._active_browser()
        if not tree:
            return
        parent = self._current_folder(browser, tree)
        if self.current_module == "diary":
            default = date.today().strftime(TIME_FMT)
            if TREE_AVAILABLE:
                dlg = RenameDialog(self, "新建日记", "日记日期（YYYY-MM-DD）：", default)
                if dlg.exec_() != QDialog.Accepted:
                    return
                name = dlg.value()
            else:
                name, ok = QInputDialog.getText(
                    self, "新建日记", "日记日期（YYYY-MM-DD，留空=今天）：")
                if not ok:
                    return
            name = (name or "").strip() or default
            try:
                datetime.strptime(name, TIME_FMT)
            except ValueError:
                QMessageBox.warning(self, "提示", "日期格式应为 YYYY-MM-DD，例如 2026-11-23。")
                return
            node = self.diary_tree.find_by_name(name, "diary")
            if not node:
                node = self.diary_tree.add(name, "diary", parent,
                    {"date": name, "title": "", "content": "", "content_html": "",
                     "tags": "", "mood": "", "updatedAt": 0})
                self.diary_tree.save()
        else:
            if TREE_AVAILABLE:
                dlg = RenameDialog(self, "新建文档", "文档名称：", "")
                if dlg.exec_() != QDialog.Accepted or not dlg.value():
                    return
                name = dlg.value()
            else:
                name, ok = QInputDialog.getText(self, "新建文档", "文档名称：")
                if not ok or not name.strip():
                    return
            node = self.doc_tree.add(name.strip(), "doc", parent,
                                     {"title": name.strip(), "content": "",
                                      "content_html": "", "orig_b64": "", "ext": ".txt"})
            self.doc_tree.save()
        browser.reveal_node(node.id)
        self.on_tree_open(node.id, node)

    def _image_node_record(self, path):
        """把一张本地图片做成「图片文档」节点：文件进 图片/ 目录，正文引用相对路径。"""
        saved = image_support.import_file(path)
        if not saved:
            return None
        rel = image_support.rel_path(saved)
        w, h = image_support.image_size(saved)
        nw, nh = image_support.fit_size(w, h, image_support.MAX_INSERT_WIDTH)
        if nw:
            tag = ('<p align="center"><img src="%s" width="%d" height="%d" /></p>'
                   % (rel, nw, nh))
        else:
            tag = '<p align="center"><img src="%s" /></p>' % rel
        try:
            size = os.path.getsize(saved)
        except OSError:
            size = 0
        return {
            "title": os.path.splitext(os.path.basename(path))[0],
            "name": os.path.basename(path),
            "content": "", "content_html": tag,
            "orig_b64": "", "readonly": False,
            "ext": os.path.splitext(path)[1].lower(),
            "orig_path": saved, "orig_size": size, "img": True,
        }

    def import_files_to_tree(self, parent_id=None, items=None, tree=None, browser=None):
        """流式导入文件（大文件分块 + 逐页让出 UI + 可取消）。

        items 为 None 时弹文件对话框；传入 [(路径, 目标父节点id), ...]
        时用于「整体导入文件夹」——按原目录结构建树后逐文件导入。
        tree/browser 不传时取当前模块的活动树，因此日记与文档模块都可用。
        """
        import stream_support as SS
        if isinstance(parent_id, bool):
            parent_id = None
        tree = tree or self._active_tree()
        browser = browser or self._active_browser()
        if not tree:
            return
        parent_id = parent_id or self._current_folder(browser, tree)
        if items is None:
            paths, _ = QFileDialog.getOpenFileNames(self, "导入文件（可多选）", "",
                "支持的文件 (*.txt *.md *.html *.docx *.xlsx *.pdf *.png *.jpg *.jpeg *.jfif *.gif *.bmp *.webp *.tif *.tiff *.ico *.svg);;所有文件 (*)")
            if not paths:
                return
            items = [(p, parent_id) for p in paths]
        if not items:
            return
        ok_n, last, external, truncated = 0, None, 0, 0
        failed_imgs = []       # 无法解码的图片文件（明确提示，不再静默跳过）
        pdf_info = []          # PDF 导入的解析摘要（页数/表格/OCR）
        cancelled = False
        with SS.StreamTask(self, "正在导入文件", label="准备中…") as st:
            for idx, (path, target_parent) in enumerate(items):
                try:
                    st.tick(0, "导入 %d / %d：%s" %
                            (idx + 1, len(items), os.path.basename(path)))
                    ext = os.path.splitext(path)[1].lower()
                    # 图片：复制进 图片/ 目录，正文只放相对路径（不再 base64 塞进 JSON）
                    if IMG_AVAILABLE and image_support.is_image_file(path):
                        rec = self._image_node_record(path)
                        if rec is None:
                            failed_imgs.append(os.path.basename(path))
                            continue
                        last = tree.add(rec["title"], "doc", target_parent, rec)
                        ok_n += 1
                        continue
                    info = parse_file(path, image_dir=IMAGE_DIR, progress=st)
                    b64 = info.get("orig_b64") or ""
                    raw_size = (len(b64) * 3 // 4) or info.get("orig_size", 0)
                    rec = {
                        "title": info["title"], "name": os.path.basename(path),
                        "content": info["content"], "content_html": info["content_html"],
                        "orig_b64": b64, "readonly": info["readonly"],
                        "ext": ext,
                    }
                    if info.get("img"):
                        rec["img"] = True
                    if info.get("md"):
                        rec["md"] = True
                    if info.get("truncated"):
                        truncated += 1
                    if info.get("pdf"):
                        rec["pdf"] = True
                        pdf_info.append(
                            "%s：%d 页，%d 个表格%s" % (
                                info["title"], info.get("page_count", 0),
                                info.get("table_count", 0),
                                ("，%d 页 OCR 识别" % info["ocr_pages"])
                                if info.get("ocr_pages") else ""))
                    # 大文件不再 base64 塞进 JSON：一律分块复制外置到「原文件」。
                    # 超过 4MB 时 parse_file 已标记 externalized（连预览都只读前
                    # 1MB），这里用 stream_copy 保存完整文件，不再二次整读。
                    need_external = bool(info.get("externalized")) or (
                        raw_size > EMBED_LIMIT and
                        (ext == ".pdf" or "base64," not in (info["content_html"] or "")))
                    if need_external:
                        saved = save_attachment_stream(path, info["title"], ext, task=st)
                        if saved:
                            rec["orig_b64"] = ""
                            rec["orig_path"] = saved
                            rec["orig_size"] = info.get("orig_size") or raw_size
                            external += 1
                    last = tree.add(info["title"], "doc", target_parent, rec)
                    ok_n += 1
                except SS.StreamCancelled:
                    cancelled = True
                    break
                except Exception as e:
                    print("导入失败 %s: %s" % (path, e))
        if ok_n:
            tree.save()
        if cancelled:
            QMessageBox.information(self, "已取消",
                                    "已取消导入，成功导入 %d 个文件。" % ok_n)
            return
        if last:
            browser.reveal_node(last.id)
            self.on_tree_open(last.id, last)
        else:
            browser.refresh()
        msg = "已导入 %d 个文件到当前目录。" % ok_n
        if pdf_info:
            msg += "\n\nPDF 解析（保留原有格式与表格）：\n" + "\n".join(pdf_info[:6])
        if external:
            msg += "\n\n其中 %d 个大文件已保存到「原文件」目录，不再内嵌进数据库。" % external
        if truncated:
            msg += ("\n\n其中 %d 个文件内容过大，界面仅显示前约 500 KB，"
                    "完整文件可用「导出原始文件」获取。" % truncated)
        if failed_imgs:
            msg += ("\n\n以下 %d 个图片文件无法识别或已损坏，未能导入：\n%s"
                    % (len(failed_imgs), "、".join(failed_imgs[:6])
                       + ("…" if len(failed_imgs) > 6 else "")))
        QMessageBox.information(self, "完成", msg)

    def import_folder_to_tree(self, parent_id=None, tree=None, browser=None):
        """整体导入文件夹：按磁盘目录结构建立同名目录并导入全部文件。

        不传 tree/browser 时取当前模块的活动树，日记与文档模块均可用。
        """
        if isinstance(parent_id, bool):
            parent_id = None
        tree = tree or self._active_tree()
        browser = browser or self._active_browser()
        if not tree:
            return
        folder = QFileDialog.getExistingDirectory(self, "选择要整体导入的文件夹", "")
        if not folder or not os.path.isdir(folder):
            return
        parent_id = parent_id or self._current_folder(browser, tree)
        SUPPORTED = {".txt", ".md", ".html", ".htm", ".docx", ".xlsx", ".pdf",
                     ".png", ".jpg", ".jpeg", ".gif", ".bmp", ".webp"}
        items = []
        visited = set()          # 防符号链接/Junction 造成的目录环与重复导入

        def _dir_key(disk_dir):
            try:
                st = os.stat(disk_dir)
                if st.st_ino:
                    return (st.st_dev, st.st_ino)
            except OSError:
                pass
            return os.path.normcase(os.path.realpath(disk_dir))

        def walk(disk_dir, tree_parent, depth=0):
            if depth > 32:
                return
            key = _dir_key(disk_dir)
            if key in visited:
                return
            visited.add(key)
            try:
                entries = sorted(os.listdir(disk_dir), key=lambda x: x.lower())
            except OSError:
                return
            # 先建子目录（作为文档树 folder 节点）
            for name in entries:
                sub = os.path.join(disk_dir, name)
                if not os.path.isdir(sub):
                    continue
                if name.lower() in ("backup", "原文件", "图片"):
                    continue
                existing = next((n for n in tree.children(tree_parent, ["folder"])
                                 if n.name == name), None)
                node = existing or tree.add_folder(name, tree_parent)
                walk(sub, node.id, depth + 1)
            # 再导入本层文件
            for name in entries:
                fp = os.path.join(disk_dir, name)
                if os.path.isfile(fp) and os.path.splitext(name)[1].lower() in SUPPORTED:
                    items.append((fp, tree_parent))

        walk(folder, parent_id)
        if not items:
            QMessageBox.information(self, "提示", "该文件夹中没有可导入的文件。")
            return
        self.import_files_to_tree(parent_id=parent_id, items=items,
                                  tree=tree, browser=browser)

    def _choose_export_folder(self, tree, browser):
        """弹出目录选择对话框，让用户挑要导出的目录节点。

        返回 (folder_id, name)；取消返回 (None, None)。列表用完整路径避免同名混淆。
        """
        folders = [n for n in tree.nodes.values() if n.kind == "folder"]
        folders.sort(key=lambda n: "/".join(tree.path_of(n.id)))
        if not folders:
            return None, None
        labels = ["/".join(tree.path_of(n.id)) or n.name for n in folders]
        current = self._current_folder(browser, tree)
        cur_idx = next((i for i, n in enumerate(folders) if n.id == current), 0)
        label, ok = QInputDialog.getItem(
            self, "选择目录", "请选择要导出的目录：", labels, cur_idx, False)
        if not ok or not label:
            return None, None
        idx = labels.index(label)
        return folders[idx].id, folders[idx].name

    def export_folder_tree(self, folder_id=None, tree=None, browser=None):
        """整体导出：把目录子树按原结构导出到磁盘文件夹。

        不传 folder_id 时弹窗让用户选择要导出的目录；tree/browser 不传取当前
        模块的活动树，日记与文档模块均可用。
        """
        if isinstance(folder_id, bool):
            folder_id = None
        tree = tree or self._active_tree()
        browser = browser or self._active_browser()
        if not tree:
            return
        self.flush_save(repaint=False)
        if not folder_id:
            folder_id, _ = self._choose_export_folder(tree, browser)
            if not folder_id:
                return
        node = tree.get(folder_id)
        if not node:
            QMessageBox.information(self, "提示", "请先选择要导出的目录。")
            return
        root = QFileDialog.getExistingDirectory(self, "选择导出到的文件夹", "")
        if not root:
            return

        def safe(name):
            return re.sub(r'[\\/:*?"<>|]', "_", name or "未命名").strip() or "未命名"

        # 先清洗目录名再建目录：非法字符会让 os.makedirs 抛未捕获异常
        try:
            out_root = os.path.join(root, safe(node.name))
            os.makedirs(out_root, exist_ok=True)
        except OSError as e:
            QMessageBox.warning(self, "导出失败", "无法创建导出目录：%s" % e)
            return

        exported, failed = 0, []
        stack = [(folder_id, out_root)]
        while stack:
            nid, disk_dir = stack.pop()
            for child in tree.children(nid):
                if child.kind == "folder":
                    sub = os.path.join(disk_dir, safe(child.name))
                    os.makedirs(sub, exist_ok=True)
                    stack.append((child.id, sub))
                else:
                    data = dict(child.data or {})
                    title = safe(data.get("title") or child.name)
                    ext = data.get("ext") or ".txt"
                    if not ext.startswith("."):
                        ext = "." + ext
                    # 原始文件优先原样导出（保留 PDF/Word 等真实格式）
                    orig = None
                    if data.get("orig_path"):
                        cand = data["orig_path"]
                        if not os.path.isabs(cand):
                            cand = os.path.join(ATTACH_DIR, os.path.basename(cand))
                        if os.path.isfile(cand):
                            orig = cand
                    if orig:
                        target = os.path.join(disk_dir, title + ext)
                        try:
                            shutil.copy2(orig, target)
                            exported += 1
                            continue
                        except OSError:
                            pass
                    # 否则按内容导出：Markdown 保持 .md 并打包图片；含图片的
                    # 富文本文档导出为单文件 HTML（图片内嵌，不丢图）；其余仍为 .txt
                    if data.get("md"):
                        fmt = "md"
                    elif DOCS_AVAILABLE and record_has_images(data):
                        fmt = "html"
                    else:
                        fmt = "txt"
                    out_ext = {"md": ".md", "html": ".html"}.get(fmt, ".txt")
                    target = os.path.join(disk_dir, title + out_ext)
                    try:
                        export_doc_stream(data, target, fmt,
                                          image_resolver=(image_support.resolve_path
                                                          if IMG_AVAILABLE else None))
                        exported += 1
                    except Exception as e:
                        failed.append("%s: %s" % (child.name, e))
        msg = "已导出 %d 个文件到：\n%s" % (exported, out_root)
        if failed:
            msg += "\n\n%d 个文件导出失败：\n%s" % (len(failed), "\n".join(failed[:5]))
        QMessageBox.information(self, "完成", msg)

    def export_current_doc(self, node_id=None):
        """导出指定文档节点；不传 node_id 时导出当前打开的文档。"""
        if isinstance(node_id, bool):
            node_id = None
        if self.current_module != "doc" or not self.doc_tree:
            QMessageBox.information(self, "提示", "请先切换到文档模块。")
            return
        self.flush_save(repaint=False)   # 先保存编辑器里可能存在的未落盘修改
        if node_id:
            node = self.doc_tree.get(node_id)
            if not node:
                return
            data = dict(node.data or {})
        else:
            if not self.current_node:
                QMessageBox.information(self, "提示", "请先选择一个文档。")
                return
            node = self.doc_tree.get(self.current_node)
            if not node:
                return
            data = dict(node.data or {})
            data["title"] = self.title_edit.text().strip()
            # 预览态下正文已被渲染成 HTML，导出时取回 Markdown 源码
            data["content"] = (self.md_source if self.md_source is not None
                               else self.content.toPlainText())
            data["content_html"] = self.content.toHtml()
            if self.md_mode:
                data["md"] = True
        opts = [("TXT (*.txt)", "txt"), ("HTML (*.html)", "html")]
        if self.md_mode or (data.get("content") or "").lstrip().startswith("#") \
                or "```" in (data.get("content") or ""):
            opts.insert(0, ("Markdown (*.md)", "md"))
        try:
            from docs_module import DocxDocument
            if DocxDocument:
                opts.append(("Word (*.docx)", "docx"))
        except Exception:
            pass
        if has_orig(data):
            opts.append(("原始文件 (%s)" % (data.get("ext") or ".*"), "orig"))
        dlg = QDialog(self); dlg.setWindowTitle("导出文档"); dlg.setStyleSheet(STYLE)
        v = QVBoxLayout(dlg); v.addWidget(QLabel("选择导出格式："))
        combo = QComboBox()
        for label, fmt in opts:
            combo.addItem(label, fmt)
        v.addWidget(combo)
        h = QHBoxLayout()
        b1 = QPushButton("导出"); b1.clicked.connect(dlg.accept)
        b2 = QPushButton("取消"); b2.clicked.connect(dlg.reject)
        h.addWidget(b1); h.addWidget(b2); v.addLayout(h)
        if dlg.exec_() != QDialog.Accepted:
            return
        fmt = combo.currentData() or "txt"
        base = data.get("title") or "文档"
        suffix = {"txt": ".txt", "html": ".html", "docx": ".docx",
                  "md": ".md"}.get(fmt, data.get("ext", ".bin"))
        path, _ = QFileDialog.getSaveFileName(self, "导出", os.path.join(DATA_DIR, base + suffix),
                                              "文件 (*%s)" % suffix)
        if not path:
            return
        import stream_support as SS
        try:
            # Markdown 文档导出 HTML 时给出渲染后的排版
            if fmt == "html":
                # 存储层可能是压缩过的，导出前先还原成真正的 HTML
                data["content_html"] = html_store.unpack(data.get("content_html") or "")
                if MD_AVAILABLE and data.get("md"):
                    data["content_html"] = md_render_markdown(
                        data.get("content") or "", self._md_palette())
                # 图片内嵌改由 export_doc_stream 流式完成（分块读图 + 分块
                # base64 写入），不再一次性生成数 MB 大字符串拖慢/卡死界面
            with SS.StreamTask(self, "正在导出", label="准备中…") as st:
                export_doc_stream(
                    data, path, fmt,
                    image_resolver=(image_support.resolve_path
                                    if IMG_AVAILABLE else None),
                    task=st)
            QMessageBox.information(self, "完成", "已导出：%s" % path)
        except SS.StreamCancelled:
            QMessageBox.information(self, "已取消", "导出已取消。")
        except Exception as e:
            QMessageBox.warning(self, "错误", "导出失败：%s" % e)

    # ---------- 内嵌原始文件：清理 / 统计 ----------
    def _embedded_targets(self):
        """收集内嵌了原始文件（base64）的文档，覆盖新版树与旧版扁平数据。"""
        out, seen = [], set()
        if self.doc_tree:
            for n in self.doc_tree.nodes.values():
                if n.kind != "doc":
                    continue
                d = n.data if isinstance(n.data, dict) else {}
                if (d.get("orig_b64") or "") and id(d) not in seen:
                    seen.add(id(d))
                    out.append({"label": d.get("title") or n.name or "文档",
                                "data": d, "src": "tree"})
        flat = self._read_json(DOC_FILE)
        for k, d in (flat or {}).items():
            if isinstance(d, dict) and (d.get("orig_b64") or "") and id(d) not in seen:
                seen.add(id(d))
                out.append({"label": d.get("title") or d.get("name") or k,
                            "data": d, "src": "flat"})
        return out, flat

    def embedded_summary(self):
        """返回 (文件数, 合计字节数)，供设置页显示。"""
        targets, _ = self._embedded_targets()
        return len(targets), sum(len(t["data"].get("orig_b64") or "") * 3 // 4 for t in targets)

    def _optimize_stored_data(self, limit=64 * 1024):
        """启动时一次性整理历史遗留数据：压缩超大正文 HTML、外置超大内嵌附件。

        每棵树只遍历一次，且只有真正发生改动的树才强制写盘（带 fsync）。
        压缩是无损的（读取时自动还原）；附件只在成功落盘后清空 base64，失败保持原样。
        """
        changed_stores = []
        for st in (self.doc_tree, self.diary_tree):
            if not st:
                continue
            changed = False
            for n in list(st.nodes.values()):
                if not isinstance(n.data, dict):
                    continue
                d = n.data
                h = d.get("content_html")
                if (isinstance(h, str) and len(h) >= html_store.HTML_PACK_LIMIT
                        and not html_store.is_packed(h)):
                    try:
                        d["content_html"] = html_store.pack(h)
                        changed = True
                    except Exception:
                        pass
                # 历史图片文档修复：内嵌 data:image / 截断损坏的图片正文落盘恢复
                if IMG_AVAILABLE:
                    try:
                        ext = (d.get("ext") or "").lower()
                        raw_h = d.get("content_html") or ""
                        is_img = bool(d.get("img")) or bool(
                            ext and image_support.is_image_file("x" + ext))
                        plain_data_img = (not html_store.is_packed(raw_h)
                                          and "data:image" in raw_h.lower())
                        if (is_img or plain_data_img) and repair_embedded_images_in_data(d):
                            changed = True
                    except Exception:
                        pass
                b = d.get("orig_b64") or ""
                if b and _b64_size(b) >= limit:
                    saved = save_attachment_b64(
                        b, d.get("title") or n.name, d.get("ext") or "")
                    if saved:
                        d["orig_path"] = saved
                        d["orig_size"] = _b64_size(b)
                        d["orig_b64"] = ""
                        changed = True
            if changed:
                st.mark_dirty()
                changed_stores.append(st)
        for st in changed_stores:
            try:
                st.save(force=True, fsync=True)
            except Exception:
                pass
        return len(changed_stores)

    def clean_embedded_files(self):
        """清理内嵌原始文件：释放到 原文件/ 目录后从数据库移除，显著减小数据体积。"""
        self.flush_save(repaint=False)
        targets, flat = self._embedded_targets()
        if not targets:
            QMessageBox.information(
                self, "无需清理",
                "没有发现内嵌的原始文件。\n\n当前文档只保存文本与预览，数据文件体积已是最小。")
            return
        total = sum(len(t["data"].get("orig_b64") or "") * 3 // 4 for t in targets)
        lines = []
        for t in targets[:8]:
            sz = len(t["data"].get("orig_b64") or "") * 3 // 4
            lines.append("· %s　%s" % (t["label"][:28], human_size(sz)))
        if len(targets) > 8:
            lines.append("… 共 %d 个文档" % len(targets))
        box = QMessageBox(self)
        box.setWindowTitle("清理内嵌文件")
        box.setIcon(QMessageBox.Question)
        box.setText("发现 %d 个文档内嵌了原始文件，合计约 %s：\n\n%s\n\n"
                    "推荐「释放到磁盘」：原始文件另存到数据目录下的「原文件」文件夹，"
                    "正文预览保持不变，之后仍可通过右键「导出」取回原始文件。"
                    % (len(targets), human_size(total), "\n".join(lines)))
        b_keep = box.addButton("释放到磁盘并清理", QMessageBox.AcceptRole)
        b_drop = box.addButton("直接删除内嵌文件", QMessageBox.DestructiveRole)
        box.addButton("取消", QMessageBox.RejectRole)
        box.exec_()
        clicked = box.clickedButton()
        if clicked is b_keep:
            keep = True
        elif clicked is b_drop:
            keep = False
        else:
            return
        # 先备份 JSON，任何异常都能回退
        stamp = time.strftime("%Y%m%d_%H%M%S")
        for p in (DOC_TREE_FILE, DOC_FILE):
            try:
                if os.path.exists(p):
                    shutil.copy2(p, "%s.bak_%s" % (p, stamp))
            except Exception:
                pass
        size_before = 0
        try:
            size_before = os.path.getsize(DOC_TREE_FILE) + (
                os.path.getsize(DOC_FILE) if os.path.exists(DOC_FILE) else 0)
        except Exception:
            pass
        busy = self._busy("正在清理内嵌文件，文件较大时请稍候…")
        freed, okn, failed = 0, 0, []
        try:
            for t in targets:
                d = t["data"]
                b = d.get("orig_b64") or ""
                if not b:
                    continue
                size = len(b) * 3 // 4
                if keep:
                    saved = save_attachment_b64(
                        b, d.get("title") or t["label"], d.get("ext") or "")
                    if not saved:
                        failed.append(t["label"])
                        continue
                    d["orig_path"] = saved
                    d["orig_size"] = size
                d["orig_b64"] = ""
                freed += size
                okn += 1
                QApplication.processEvents()
            if self.doc_tree:
                if okn:
                    self.doc_tree.mark_dirty()   # 节点 data 原地修改，必须置脏才会真正写盘
                self.doc_tree.save()
            # 旧版扁平文件：同步清理（有内容才重写，避免无谓地写几十 MB）
            if isinstance(flat, dict) and flat:
                try:
                    tmp = DOC_FILE + ".tmp"
                    with open(tmp, "w", encoding="utf-8") as f:
                        json.dump(flat, f, ensure_ascii=False, separators=(",", ":"))
                        f.flush()
                        os.fsync(f.fileno())
                    os.replace(tmp, DOC_FILE)
                except Exception as e:
                    print("旧版文档数据写入失败：%s" % e)
        except Exception as e:
            QMessageBox.warning(self, "清理失败", "清理未完成：%s" % e)
        finally:
            busy.close()
            busy = None
        size_after = 0
        try:
            size_after = os.path.getsize(DOC_TREE_FILE) + (
                os.path.getsize(DOC_FILE) if os.path.exists(DOC_FILE) else 0)
        except Exception:
            pass
        if self.doc_tree:
            try:
                self.doc_browser.refresh()
            except Exception:
                pass
        msg = "已清理 %d 个文档的内嵌文件，释放约 %s。" % (okn, human_size(freed))
        if size_before and size_after:
            msg += "\n\n数据文件：%s → %s（减少 %s）" % (
                human_size(size_before), human_size(size_after),
                human_size(max(0, size_before - size_after)))
        if keep:
            msg += "\n\n原始文件已保存到：\n%s" % ATTACH_DIR
        if failed:
            msg += "\n\n以下文件写入磁盘失败，已保留原内嵌数据：\n" + "\n".join(failed[:6])
        QMessageBox.information(self, "清理完成", msg)

    def on_search_changed(self):
        """搜索：按名称/标题/正文/标签过滤当前树（子节点命中时保持父目录可见）。"""
        if not TREE_AVAILABLE:
            return self.render_list()
        q = self.search.text().strip().lower()
        browser = self.diary_browser if self.current_module == "diary" else self.doc_browser
        if not q:
            self.render_list()      # 清空搜索：刷新树并恢复月份过滤与计数
            return
        store = self.diary_tree if self.current_module == "diary" else self.doc_tree

        def walk(item):
            hit_below = False
            for i in range(item.childCount()):
                ch = item.child(i)
                node = store.get(ch.node_id) if store else None
                data = (node.data or {}) if node else {}
                text = (ch.text(0) + " " + str(data.get("title", "")) + " " +
                        str(data.get("content", "")) + " " +
                        str(data.get("tags", ""))).lower()
                hit = q in text
                child_hit = walk(ch)
                # 父目录自身不命中但有命中子节点时必须保持可见，否则子节点也被隐藏
                ch.setHidden(not (hit or child_hit))
                if hit or child_hit:
                    hit_below = True
            return hit_below

        walk(browser.invisibleRootItem())

    # ---------- 我的信息 ----------
    def open_my_info(self):
        """左下角「我的信息」：账号 / 密码 / 密保 / 设置。"""
        acc = load_account()
        dlg = QDialog(self); dlg.setWindowTitle("我的信息")
        dlg.setWindowIcon(make_icon()); dlg.setStyleSheet(STYLE)
        screen = QApplication.primaryScreen().availableGeometry()
        dlg.resize(520, 520)
        dlg.move((screen.width() - 520) // 2, (screen.height() - 520) // 2)
        root = QVBoxLayout(dlg); root.setContentsMargins(26, 22, 26, 22)
        title = QLabel("我的信息"); title.setObjectName("dateTitle")
        title.setAlignment(Qt.AlignCenter); root.addWidget(title); root.addSpacing(12)

        tabs = QTabWidget(); root.addWidget(tabs)
        # 账号页
        p1 = QWidget(); v1 = QVBoxLayout(p1); v1.setContentsMargins(18, 18, 18, 18)
        uname = QLabel("用户名：%s" % (acc.get("username", "-") if acc else "-"))
        uname.setObjectName("dateTitle"); v1.addWidget(uname)
        v1.addWidget(QLabel("版本：%s　更新日期：%s" % (APP_VERSION, APP_UPDATE_DATE)))
        created = acc.get("createdAt") if acc else None
        if created:
            try:
                ct = datetime.fromtimestamp(created / 1000).strftime("%Y-%m-%d %H:%M")
                v1.addWidget(QLabel("创建时间：%s" % ct))
            except Exception:
                pass
        # 本机设备信息与最近一次登录
        v1.addWidget(QLabel("设备 MAC：%s" % get_mac_address()))
        v1.addWidget(QLabel("本机 IP：%s" % get_local_ip()))
        last_login = "未知"
        ll = acc.get("lastLoginAt") if acc else None
        if ll:
            try:
                last_login = datetime.fromtimestamp(ll / 1000).strftime("%Y-%m-%d %H:%M")
                dev = acc.get("lastLoginDevice") or ""
                if dev:
                    last_login += "（设备：%s）" % dev
            except Exception:
                pass
        v1.addWidget(QLabel("最近一次登录：%s" % last_login))
        v1.addWidget(QLabel("日记数：%d" % len(self.entries)))
        v1.addWidget(QLabel("文档数：%d" % (len(self.doc_tree.nodes) - 1 if self.doc_tree else 0)))
        v1.addStretch(1)
        tabs.addTab(p1, "账号")

        # 密码页
        p2 = QWidget(); v2 = QVBoxLayout(p2); v2.setContentsMargins(18, 18, 18, 18)
        self.mi_old = QLineEdit(); self.mi_old.setPlaceholderText("当前密码"); self.mi_old.setEchoMode(QLineEdit.Password)
        self.mi_new = QLineEdit(); self.mi_new.setPlaceholderText("新密码（至少 6 位）"); self.mi_new.setEchoMode(QLineEdit.Password)
        self.mi_new2 = QLineEdit(); self.mi_new2.setPlaceholderText("再次输入新密码"); self.mi_new2.setEchoMode(QLineEdit.Password)
        self.mi_err = QLabel(""); self.mi_err.setObjectName("err")
        bp = QPushButton("修改密码"); bp.clicked.connect(self._myinfo_change_password)
        for w in (self.mi_old, self.mi_new, self.mi_new2, self.mi_err, bp):
            v2.addWidget(w); v2.addSpacing(6)
        v2.addStretch(1); tabs.addTab(p2, "密码")

        # 密保页
        p3 = QWidget(); v3 = QVBoxLayout(p3); v3.setContentsMargins(18, 18, 18, 18)
        self.mi_q = QLabel("密保问题：%s" % (acc.get("question", "-") if acc else "-"))
        self.mi_q.setWordWrap(True)
        self.mi_pw = QLineEdit(); self.mi_pw.setPlaceholderText("当前密码（验证身份）"); self.mi_pw.setEchoMode(QLineEdit.Password)
        self.mi_ans = QLineEdit(); self.mi_ans.setPlaceholderText("新的密保答案")
        self.mi_err3 = QLabel(""); self.mi_err3.setObjectName("err")
        bq = QPushButton("修改密保"); bq.clicked.connect(self._myinfo_change_question)
        for w in (self.mi_q, self.mi_pw, self.mi_ans, self.mi_err3, bq):
            v3.addWidget(w); v3.addSpacing(6)
        v3.addStretch(1); tabs.addTab(p3, "密保")

        # 设置页
        p4 = QWidget(); v4 = QVBoxLayout(p4); v4.setContentsMargins(18, 18, 18, 18)
        v4.addWidget(QLabel("数据目录：%s" % DATA_DIR))
        v4.addWidget(QLabel("日记目录：%s" % DIARY_TREE_FILE))
        v4.addWidget(QLabel("文档目录：%s" % DOC_TREE_FILE))
        _n_emb, _sz_emb = self.embedded_summary()
        if _n_emb:
            emb = QLabel("内嵌原始文件：%d 个，约 %s　（建议清理以减小数据体积）"
                         % (_n_emb, human_size(_sz_emb)))
            emb.setObjectName("err")
            v4.addWidget(emb)
            bcl = QPushButton("清理内嵌文件…")
            bcl.clicked.connect(lambda: (dlg.accept(), self.clean_embedded_files()))
            v4.addWidget(bcl)
        else:
            v4.addWidget(QLabel("内嵌原始文件：无（文档仅保存文本与预览）"))
        v4.addSpacing(12)
        v4.addWidget(QLabel("界面风格（10 套，选择后立即生效并记住）"))
        self.mi_theme = QComboBox()
        self.mi_theme.setMinimumWidth(220)
        for _k, _n in THEME_NAMES:
            self.mi_theme.addItem(_n, _k)
        _idx = self.mi_theme.findData(getattr(self, "theme_key", DEFAULT_THEME))
        if _idx >= 0:
            self.mi_theme.setCurrentIndex(_idx)
        self.mi_theme.currentIndexChanged.connect(
            lambda i: self.apply_theme(self.mi_theme.itemData(i)))
        v4.addWidget(self.mi_theme)
        v4.addSpacing(12)
        hint = QLabel("加密备份：左上角「文件」菜单 → 加密导出（全部数据）/ 加密导入（全部数据）\n"
                      "导出为 .data 加密仓库（无需密码，文件本身已加密）；"
                      "导入需验证该文件原用户的登录密码。")
        hint.setWordWrap(True)
        hint.setObjectName("dlgHint")
        v4.addWidget(hint)
        v4.addStretch(1)
        tabs.addTab(p4, "设置")

        dlg.exec_()

    def _myinfo_change_password(self):
        acc = load_account()
        if not acc:
            self.mi_err.setText("账号数据不存在"); return
        old = self.mi_old.text()
        if not old or not verify_password(acc, old):
            self.mi_err.setText("当前密码错误"); self.mi_old.clear(); self.mi_old.setFocus(); return
        p, p2 = self.mi_new.text(), self.mi_new2.text()
        if len(p) < 6:
            self.mi_err.setText("新密码至少 6 位"); return
        if p != p2:
            self.mi_err.setText("两次密码不一致"); return
        # 仓库密钥 = 登录密码：rekey_vault 会先用旧密码校验仓库再重写；
        # 校验失败时回滚账号哈希，避免改完密码后打不开仓库。
        old_salt, old_hash = acc.get("pw_salt"), acc.get("pw_hash")
        acc["pw_salt"] = _new_salt()
        acc["pw_hash"] = _hash_secret(p, acc["pw_salt"])
        try:
            save_account(acc)
        except Exception as e:
            self.mi_err.setText("保存失败：%s" % e); return
        # 用新密码重新加密整个仓库（同时把新账号数据写回仓库内 account.json）
        ok, msg = rekey_vault(old, p)
        if not ok:
            acc["pw_salt"], acc["pw_hash"] = old_salt, old_hash
            try:
                save_account(acc)
            except Exception:
                pass
            self.mi_err.setText(msg)
            return
        QMessageBox.information(self, "成功", "密码已修改。")
        self.mi_old.clear(); self.mi_new.clear(); self.mi_new2.clear(); self.mi_err.setText("")

    def _myinfo_change_question(self):
        acc = load_account()
        if not acc:
            self.mi_err3.setText("账号数据不存在"); return
        old = self.mi_pw.text()
        if not old or not verify_password(acc, old):
            self.mi_err3.setText("当前密码错误"); self.mi_pw.clear(); self.mi_pw.setFocus(); return
        ans = self.mi_ans.text().strip()
        if not ans:
            self.mi_err3.setText("请填写新的密保答案"); return
        acc["qa_salt"] = _new_salt()
        acc["qa_hash"] = _hash_secret(_norm_answer(ans), acc["qa_salt"])
        save_account(acc)
        QMessageBox.information(self, "成功", "密保答案已修改。")
        self.mi_pw.clear(); self.mi_ans.clear(); self.mi_err3.setText("")

    def center(self):
        g = self.frameGeometry()
        scr = QApplication.primaryScreen()
        if scr is None:
            return
        cp = scr.availableGeometry().center()
        g.moveCenter(cp); self.move(g.topLeft())

    # ---------- 渲染 ----------
    def _diary_list_filter(self, node):
        """日记列表只保留当前查看年月的日记；搜索时允许跨月命中。

        日期盘切到 2026 年 12 月，列表就只列 2026-12-*；2027-01-01
        等其它月份的旧节点仍在数据里，但不会出现在当月列表中。
        """
        if node.kind != "diary":
            return True
        if getattr(self, "search", None) and self.search.text().strip():
            return True
        key = (node.data or {}).get("date") or node.name
        prefix = "%04d-%02d-" % (
            getattr(self, "view_year", date.today().year),
            getattr(self, "view_month", date.today().month))
        return isinstance(key, str) and key.startswith(prefix)

    def _diary_dates(self, year=None, month=None):
        """返回已有日记的日期集合（树节点 + 扁平 entries，兼容旧数据）。

        传入 year/month 时只返回该年月的日期：日期盘切到 8 月就只标记 8 月，
        不会把 7 月/9 月的日记画进当月格子。
        """
        dates = set()
        prefix = "%04d-%02d-" % (year, month) if (year and month) else None

        def add_key(key):
            if not isinstance(key, str):
                return
            try:
                datetime.strptime(key, TIME_FMT)
            except (ValueError, TypeError):
                return
            if prefix is None or key.startswith(prefix):
                dates.add(key)

        try:
            for n in (self.diary_tree.nodes.values() if self.diary_tree else []):
                if n.kind == "diary":
                    add_key((n.data or {}).get("date") or n.name)
        except Exception:
            pass
        for k in self.entries:
            add_key(k)
        return dates

    def render_calendar(self):
        """eDiary 风格月历：只显示当月日期与当月日记标记，点日期打开当天日记。"""
        if not hasattr(self, "cal_grid"):
            return
        while self.cal_grid.count():
            it = self.cal_grid.takeAt(0)
            w = it.widget()
            if w:
                w.deleteLater()
        y, m = getattr(self, "view_year", date.today().year), getattr(self, "view_month", date.today().month)
        self.cal_label.setText("%d年%-2d月" % (y, m))
        self.cal_label.setMinimumWidth(72)
        first = date(y, m, 1)
        start = (first.weekday() + 1) % 7      # 周一=0 → 周日列=0
        days = (date(y + (m == 12), (m % 12) + 1, 1) - first).days
        day_font = QFont(UI_FONT_FAMILY, 5)
        day_font.setWeight(QFont.Medium)
        wd_font = QFont(UI_FONT_FAMILY, 6)
        wd_font.setWeight(QFont.Medium)
        # 星期标题：日 一 二 三 四 五 六（与 eDiary 截图一致，只创建一组）
        for col, wd in enumerate(["日", "一", "二", "三", "四", "五", "六"]):
            lb = QLabel(wd); lb.setObjectName("wd")
            lb.setFont(wd_font)
            lb.setAlignment(Qt.AlignCenter)
            self.cal_grid.addWidget(lb, 0, col)
        today = date.today()
        today_key = today.strftime(TIME_FMT)
        selected = getattr(self, "current", today_key)
        marked = self._diary_dates(y, m)
        total = start + days
        rows = (total + 6) // 7     # 实际需要的周数（4~6），不固定 6 行留空白
        for i in range(rows * 7):
            btn = QPushButton()
            btn.setCursor(Qt.PointingHandCursor)
            btn.setFont(day_font)
            # 固定格子尺寸：选中蓝底/今日红框不会被行高压缩裁掉
            btn.setFixedSize(34, 26)
            btn.setSizePolicy(QSizePolicy.Fixed, QSizePolicy.Fixed)
            d = i - start
            if 0 <= d < days:
                btn.setObjectName("day")
                cur = date(y, m, d + 1)
                key = cur.strftime(TIME_FMT)
                btn.setText(str(d + 1))
                btn.setProperty("today", "true" if key == today_key else "false")
                btn.setProperty("selected", "true" if key == selected else "false")
                btn.setProperty("hasEntry", "true" if key in marked else "false")
                btn.clicked.connect(lambda checked=False, k=key: self.on_date_picker_clicked(k))
                btn.setToolTip("%s · 点击打开当天日记" % key
                               + ("（已有日记）" if key in marked else ""))
            else:
                # 非当月格子留空、不可点：当月日期盘不显示也不打开相邻月份的日记
                btn.setObjectName("dayBlank")
                btn.setEnabled(False)
                btn.setFocusPolicy(Qt.NoFocus)
            self.cal_grid.addWidget(btn, 1 + i // 7, i % 7)

    def on_date_picker_clicked(self, key):
        """点击日期盘：打开指定日期的日记，并把月历翻到该日期所在月。"""
        try:
            d = datetime.strptime(key, TIME_FMT).date()
            self.view_year, self.view_month = d.year, d.month
        except (ValueError, TypeError):
            pass
        self.open_date(key)

    def goto_today(self):
        """日期盘「今日」按钮：回到今天的日记界面。"""
        t = date.today()
        self.view_year, self.view_month = t.year, t.month
        key = t.strftime(TIME_FMT)
        self.open_date(key)

    def render_list(self):
        """刷新树列表与计数（新版树形组件）/ 旧版列表。"""
        if TREE_AVAILABLE:
            browser = self.diary_browser if self.current_module == "diary" else self.doc_browser
            store = self.diary_tree if self.current_module == "diary" else self.doc_tree
            browser.refresh()

            def visible_count(item):
                n = 0
                for i in range(item.childCount()):
                    ch = item.child(i)
                    if ch.isHidden():
                        continue
                    node = store.get(ch.node_id) if store else None
                    if node and node.kind in ("diary", "doc"):
                        n += 1
                    n += visible_count(ch)
                return n

            self.entry_count.setText("共 %d 项" % visible_count(browser.invisibleRootItem()))
            return
        self.entry_list.clear()
        q = self.search.text().strip().lower()
        keys = [k for k in self.entries if not q or q in (
            (self.entries[k].get("title", "") + " " +
             self.entries[k].get("content", "") + " " +
             self.entries[k].get("tags", "")).lower())]
        keys.sort(reverse=True)
        self.entry_count.setText("共 %d 篇" % len(keys))
        for k in keys:
            item = QListWidgetItem()
            item.setSizeHint(QSize(250, 48))
            item.setData(Qt.UserRole, k)
            self.entry_list.addItem(item)
            self.entry_list.setItemWidget(item, EntryItem(k, self.entries[k]))

    def render_moods(self):
        # 心情标签已从界面移除；保留空实现以免旧调用报错（历史数据里的 mood 字段不做删除）
        if not getattr(self, "mood_buttons", None):
            return
        mood = self.current_entry().get("mood", "")
        for name, b in self.mood_buttons.items():
            b.setChecked(name == mood)
            b.setProperty("on", name == mood)
            b.style().unpolish(b); b.style().polish(b)

    def update_wordcount(self):
        # 大文档 toPlainText() 会复制整篇字符串（50 万字符也要几十毫秒），
        # 而 QTextDocument 本身就有字符总数，去掉空白/换行只需遍历一次片段。
        try:
            # 逐片段累加长度并扣掉空白；characterCount() 会把每个段落块的
            # 分隔符也算进去，多段文本会多算，所以不能直接拿它减空白。
            doc = self.content.document()
            n = 0
            blk = doc.begin()
            while blk.isValid():
                it = blk.begin()
                while not it.atEnd():
                    fr = it.fragment()
                    if fr.isValid():
                        t = fr.text()
                        n += len(t) - t.count(" ") - t.count("\n")
                    it += 1
                blk = blk.next()
            n = max(0, n)
        except Exception:
            n = len(self.content.toPlainText().replace(" ", "").replace("\n", ""))
        self.word_count.setText("正文字数：%d" % n)

    # ---------- 行为 ----------
    def open_date(self, key):
        """打开某一天的日记（按天生成节点）。"""
        if self.current_module != "diary":
            self.switch_module("diary", _skip_open=True)
        if key != self.current:
            self.flush_save(repaint=False)
            self.current = key
            # 历史数据 / 外部拖入 / 重命名后节点名可能不是合法日期，
            # 不能让 strptime 抛异常打断打开流程。
            try:
                d = datetime.strptime(key, TIME_FMT).date()
                self.view_year, self.view_month = d.year, d.month
            except (ValueError, TypeError):
                pass
        # 确保树中存在该日期节点
        node = None
        if self.diary_tree:
            node = self.diary_tree.find_by_name(key, "diary")
            if not node:
                node = self.diary_tree.add(key, "diary", self.diary_tree.root,
                    {"date": key, "title": "", "content": "", "content_html": "",
                     "tags": "", "mood": "", "updatedAt": 0})
                self.diary_tree.save()
            self.current_node = node.id
            e = node.data or {}
        else:
            e = self.entries.get(self.current) or {}
        if not isinstance(e, dict):
            e = {}
        self.loading = True
        self.title_edit.setText(e.get("title", ""))
        self.tags_edit.setText(e.get("tags", ""))
        if e.get("content_html"):
            self.content.setHtml(html_store.unpack(e["content_html"]))
        else:
            self.content.setPlainText(e.get("content", ""))
        self.loading = False
        self._dirty = self._content_dirty = False
        self.date_title.setText(key)
        try:
            self.date_week.setText(WEEKDAYS[datetime.strptime(key, TIME_FMT).weekday()])
        except (ValueError, TypeError, IndexError):
            self.date_week.setText("")
        # 与 on_tree_open 一致：切换日记后同步 Markdown 识别与预览/编辑状态，
        # 否则上一个文档残留的 md_source 会在预览切换时覆盖当前正文。
        self.md_source = None
        self._sync_md_state(e)
        self._apply_view_mode()
        if self.view_mode != "preview":
            self.save_state.setText("已保存" if (e or {}).get("updatedAt") else "新的一天")
        self.render_moods(); self.update_wordcount()
        self.render_calendar(); self.render_list()
        if self.diary_browser:
            self.diary_browser.select_node(self.current_node)

    def on_item_clicked(self, item):
        key = item.data(Qt.UserRole) if hasattr(item, "data") else item
        self.open_date(key)

    def on_mood(self, m):
        e = self.current_entry()
        e["mood"] = "" if e.get("mood") == m else m
        if self.current_module == "diary" and self.current_node and self.diary_tree:
            self.diary_tree.set_data(self.current_node, e)
        self.render_moods(); self.flush_save()

    def prev_month(self):
        self.view_month -= 1
        if self.view_month == 0: self.view_month = 12; self.view_year -= 1
        self.render_calendar()
        self.render_list()

    def next_month(self):
        self.view_month += 1
        if self.view_month == 13: self.view_month = 1; self.view_year += 1
        self.render_calendar()
        self.render_list()

    def delete_current(self):
        if self.view_mode == "preview":
            QMessageBox.information(self, "提示", "预览模式为只读，请先切换到编辑模式。")
            return
        if self.current_module == "doc" and self.current_node and self.doc_tree:
            node = self.doc_tree.get(self.current_node)
            label = node.name if node else "该文档"
            if QMessageBox.question(self, "确认",
                    "确定删除「%s」？此操作不可恢复。" % label,
                    QMessageBox.Yes | QMessageBox.No) != QMessageBox.Yes:
                return
            self.doc_tree.delete(self.current_node)
            self.current_node = None
            self.save_data(); self.doc_browser.refresh()
            self.title_edit.clear(); self.content.clear()
            return
        if self.current not in self.entries:
            QMessageBox.information(self, "提示", "这一天还没有日记。")
            return
        if QMessageBox.question(self, "确认", "确定删除 %s 的日记？此操作不可恢复。" % self.current,
                                QMessageBox.Yes | QMessageBox.No) != QMessageBox.Yes:
            return
        self.entries.pop(self.current, None)
        if self.diary_tree:
            node = self.diary_tree.find_by_name(self.current, "diary")
            if node:
                self.diary_tree.delete(node.id)
        self.save_data(); self.render_list()

    def import_data(self):
        path, _ = QFileDialog.getOpenFileName(self, "导入备份", ROOT_PAPERS, "JSON 文件 (*.json)")
        if not path: return
        try:
            with open(path, "r", encoding="utf-8") as f:
                obj = json.load(f)
            if not isinstance(obj, dict): raise ValueError("格式不正确")
            if QMessageBox.question(self, "确认", "导入将合并备份（同日期以备份为准），继续？",
                                    QMessageBox.Yes | QMessageBox.No) != QMessageBox.Yes:
                return
            # 界面使用树形目录：备份条目必须并入日记树，只写旧版扁平字典会被
            # _sync_entries_from_tree 覆盖、界面上看不到导入内容。
            if TREE_AVAILABLE and self.diary_tree:
                for k, v in obj.items():
                    if not isinstance(k, str) or not k.strip() or not isinstance(v, dict):
                        continue
                    data = dict(v)
                    data.setdefault("date", k)
                    node = self.diary_tree.find_by_name(k, "diary")
                    if node:
                        self.diary_tree.set_data(node.id, data)
                    else:
                        self.diary_tree.add(k, "diary", self.diary_tree.root, data)
                self.diary_tree.mark_dirty()
            else:
                self.entries.update(obj)
            self.save_data(full=True)
            self.render_list(); self.render_calendar()
            self.open_date(self.current)
            QMessageBox.information(self, "完成", "导入完成，共 %d 篇。" % len(obj))
        except Exception as e:
            QMessageBox.warning(self, "错误", "导入失败：%s" % e)

    # ---------- 加密导出 / 导入（直接复制 .data 加密仓库） ----------
    @staticmethod
    def _read_json(path):
        try:
            if os.path.exists(path):
                with open(path, "r", encoding="utf-8") as f:
                    return json.load(f) or {}
        except Exception:
            pass
        return {}

    @staticmethod
    def _tree_stat(tree):
        """统计 (日记数, 文档数, 目录数)"""
        nodes = (tree or {}).get("nodes") or {}
        return (sum(1 for n in nodes.values() if n.get("kind") == "diary"),
                sum(1 for n in nodes.values() if n.get("kind") == "doc"),
                sum(1 for n in nodes.values() if n.get("kind") == "folder"))

    @staticmethod
    def _vault_to_backup_payload(payload):
        """把 .data 仓库 payload 转成导入流程可复用的备份结构。"""
        files = payload.get("files") or {}
        files = files if isinstance(files, dict) else {}

        def jload(name):
            text = files.get(name)
            if not text:
                return {}
            try:
                obj = json.loads(text) if isinstance(text, str) else text
                return obj if isinstance(obj, dict) else {}
            except Exception:
                return {}

        acc = jload("account.json")
        safe_acc = {k: acc[k] for k in ("username", "question", "createdAt") if k in acc}
        dirs = payload.get("dirs") or {}
        dirs = dirs if isinstance(dirs, dict) else {}
        images = dirs.get("图片") or {}
        orig = dirs.get("原文件") or {}
        return {
            "app": APP_NAME,
            "version": 4,
            "exportedAt": payload.get("updatedAt"),
            "entries": jload("日记数据.json"),
            "docs": jload("文档数据.json"),
            "diary_tree": jload("日记目录.json"),
            "doc_tree": jload("文档目录.json"),
            "images": images if isinstance(images, dict) else {},
            "orig_files": orig if isinstance(orig, dict) else {},
            "account": safe_acc,
        }

    def _busy(self, text):
        """显示“处理中”遮罩，避免大文件加解密时窗口假死被当成闪退。"""
        dlg = QDialog(self)
        dlg.setWindowTitle("请稍候")
        dlg.setWindowFlags(dlg.windowFlags() & ~Qt.WindowContextHelpButtonHint)
        dlg.setModal(True)
        dlg.setFixedWidth(380)
        v = QVBoxLayout(dlg)
        v.setContentsMargins(24, 20, 24, 18); v.setSpacing(12)
        lab = QLabel(text); lab.setObjectName("dlgTitle"); lab.setWordWrap(True)
        v.addWidget(lab)
        bar = QProgressBar(); bar.setRange(0, 0); bar.setTextVisible(False)
        bar.setFixedHeight(10)
        v.addWidget(bar)
        dlg.show()
        QApplication.processEvents()
        return dlg

    def _backup_summary(self, payload):
        d1, _c1, f1 = self._tree_stat(payload.get("diary_tree"))
        _d2, c2, f2 = self._tree_stat(payload.get("doc_tree"))
        name = (payload.get("account") or {}).get("username") or "本机账号"
        n_diary = max(d1, len(payload.get("entries") or {}))
        n_doc = max(c2, len(payload.get("docs") or {}))
        n_img = len(payload.get("images") or {})
        extra = ("　图片：%d 张" % n_img) if n_img else ""
        return ("账号：%s\n日记：%d 篇　文档：%d 个　目录：%d 个%s" %
                (name, n_diary, n_doc, f1 + f2, extra))

    def export_encrypted(self):
        """导出当前 .data 加密仓库副本：不再另设密码，仓库本身已用登录密码加密。"""
        try:
            self.flush_save(repaint=False)
            if not (VAULT_AVAILABLE and VAULT_PATH and os.path.isfile(VAULT_PATH)):
                QMessageBox.warning(self, "导出失败", "当前没有已解锁的加密仓库，请先登录并创建仓库。")
                return
            ok, msg = commit_vault(password=VAULT_PWD, show_busy=True)
            if not ok:
                QMessageBox.warning(self, "导出失败", "保存当前数据失败：%s" % msg)
                return
            default = os.path.join(ROOT_PAPERS, "%s_%s.data" % (APP_NAME, date.today()))
            path, _ = QFileDialog.getSaveFileName(
                self, "导出加密仓库（.data）", default, "加密数据文件 (*.data)")
            if not path:
                return
            if not str(path).lower().endswith(".data"):
                path += ".data"
            if (os.path.normcase(os.path.abspath(path))
                    == os.path.normcase(os.path.abspath(VAULT_PATH))):
                QMessageBox.warning(self, "导出失败", "不能导出到当前仓库原路径，请选择其它位置。")
                return
            import stream_support as SS
            SS.stream_copy(VAULT_PATH, path, label="导出加密仓库")
            QMessageBox.information(
                self, "导出完成",
                "已导出加密仓库：\n%s\n\n文件大小：%s\n\n"
                "该文件已用你的登录密码加密，导出无需再输入密码。"
                "导入时必须验证该文件原用户的登录密码，请妥善保管。" %
                (path, vault.info(path)["size_text"]))
        except Exception as e:
            QMessageBox.warning(self, "导出失败", "加密导出未完成：%s" % e)

    def _ask_import_mode(self, summary):
        box = QMessageBox(self)
        box.setWindowTitle("加密导入（全部数据）")
        box.setIcon(QMessageBox.Question)
        box.setText("备份已解密：\n\n%s\n\n请选择导入方式：" % summary)
        merge = box.addButton("合并导入", QMessageBox.AcceptRole)
        over = box.addButton("覆盖恢复（自动备份当前数据）", QMessageBox.DestructiveRole)
        box.addButton("取消", QMessageBox.RejectRole)
        box.setDefaultButton(merge)
        box.exec_()
        if box.clickedButton() is merge:
            return "merge"
        if box.clickedButton() is over:
            return "overwrite"
        return None

    def _backup_current_files(self):
        """覆盖恢复前，自动把当前数据文件另存一份。"""
        try:
            folder = os.path.join(
                WORK_DIR, "导入前备份_%s" % datetime.now().strftime("%Y%m%d_%H%M%S"))
            os.makedirs(folder, exist_ok=True)
            for p in (DATA_FILE, DIARY_TREE_FILE, DOC_FILE, DOC_TREE_FILE):
                if os.path.exists(p):
                    shutil.copy2(p, os.path.join(folder, os.path.basename(p)))
            return folder
        except Exception:
            return None

    def _replace_tree(self, store, saved):
        """用备份中的树整体替换当前树（覆盖恢复）。"""
        if not store or not saved:
            return False
        from tree_model import TreeNode
        nodes = saved.get("nodes") or {}
        if not nodes:
            return False
        store.nodes = {k: TreeNode.from_dict(v) for k, v in nodes.items()
                       if isinstance(v, dict) and v.get("id")}
        root = saved.get("root")
        if root not in store.nodes:
            root = next((k for k, v in store.nodes.items() if not v.parent),
                        next(iter(store.nodes), None))
        if root is None:
            return False
        store.root = root
        store.mark_dirty()          # 整体替换了 nodes，必须强制落盘
        store.save(force=True)
        return True

    def _merge_tree(self, store, saved):
        """把备份中的节点并入当前树（合并导入），保留现有节点。"""
        if not store or not saved:
            return
        from tree_model import TreeNode
        nodes = saved.get("nodes") or {}
        saved_root = saved.get("root")
        for k, v in nodes.items():
            if not isinstance(v, dict) or k == saved_root or k in store.nodes:
                continue      # 跳过源根节点与已存在节点
            vv = dict(v)
            # 源根的直接子节点挂到当前根下
            if vv.get("parent") in (saved_root, None):
                vv["parent"] = store.root
            store.nodes[k] = TreeNode.from_dict(vv)
            store.mark_dirty()
        store.save(force=True)

    def _apply_backup(self, payload, overwrite=False):
        """把解密后的数据写入本机，刷新界面。返回 (日记数, 文档数, 备份目录)。"""
        entries = payload.get("entries") or {}
        docs = payload.get("docs") or {}
        if not isinstance(entries, dict):
            entries = {}
        if not isinstance(docs, dict):
            docs = {}
        backup_dir = self._backup_current_files() if overwrite else None

        # 1) 目录树
        if overwrite:
            self._replace_tree(self.diary_tree, payload.get("diary_tree"))
            self._replace_tree(self.doc_tree, payload.get("doc_tree"))
        else:
            self._merge_tree(self.diary_tree, payload.get("diary_tree"))
            self._merge_tree(self.doc_tree, payload.get("doc_tree"))

        # 1.5) 正文图片：只补不覆盖，避免把本机新图冲掉
        restored_img = 0
        imgs = payload.get("images") or {}
        if isinstance(imgs, dict) and IMG_AVAILABLE:
            d = image_support.image_dir()
            for fname, b64 in imgs.items():
                if not fname or os.path.basename(fname) != fname:
                    continue
                dst = os.path.join(d, fname)
                if os.path.exists(dst):
                    continue
                try:
                    _write_b64_file(dst, b64)
                    restored_img += 1
                except Exception:
                    continue

        # 1.6) 上传的原文件附件：只补不覆盖，避免覆盖本机同名新文件
        origs = payload.get("orig_files") or {}
        if isinstance(origs, dict):
            try:
                os.makedirs(ATTACH_DIR, exist_ok=True)
                for fname, b64 in origs.items():
                    if not fname or os.path.basename(fname) != fname:
                        continue
                    dst = os.path.join(ATTACH_DIR, fname)
                    if os.path.exists(dst) and not overwrite:
                        continue
                    try:
                        _write_b64_file(dst, b64)
                    except Exception:
                        continue
            except OSError:
                pass

        # 2) 扁平数据（兼容旧备份）
        if overwrite:
            self.entries = dict(entries)
        else:
            self.entries.update(entries)
        self.save_data(full=True)

        # 旧版扁平文件只在确实有旧备份内容时写入，避免无谓维护几十 MB 的遗留文件
        if docs:
            merged = {} if overwrite else self._read_json(DOC_FILE)
            merged.update(docs)
            try:
                tmp = DOC_FILE + ".tmp"
                with open(tmp, "w", encoding="utf-8") as f:
                    json.dump(merged, f, ensure_ascii=False, separators=(",", ":"))
                    f.flush(); os.fsync(f.fileno())
                os.replace(tmp, DOC_FILE)
            except Exception as e:
                QMessageBox.warning(self, "提示", "文档数据写入失败：%s" % e)

        # 3) 账号信息：本机没有账号时才恢复，绝不覆盖已有账号
        acc = payload.get("account") or {}
        if acc and not load_account():
            try:
                save_account({"username": acc.get("username") or "我",
                              "question": acc.get("question") or "",
                              "createdAt": acc.get("createdAt") or int(time.time() * 1000)})
            except Exception:
                pass

        # 4) 刷新界面
        if overwrite:
            self.current_node = None
        if TREE_AVAILABLE:
            try:
                self.diary_browser.refresh()
                self.doc_browser.refresh()
                self.diary_browser.expandAll()
                self.doc_browser.expandAll()
            except Exception:
                pass
        self._ensure_today_node()
        self.open_date(self.current)
        self._update_entry_count()
        n_diary = len(self.entries)
        if TREE_AVAILABLE and self.diary_tree:
            n_diary = max(n_diary, sum(
                1 for n in self.diary_tree.nodes.values() if n.kind == "diary"))
        return (n_diary, len(docs), backup_dir, restored_img)

    def import_encrypted(self):
        """导入 .data 加密仓库：必须先验证原用户密码，错误密码一律拒绝导入。"""
        try:
            path, _ = QFileDialog.getOpenFileName(
                self, "导入加密仓库（.data）", ROOT_PAPERS,
                "加密数据文件 (*.data);;所有文件 (*)")
            if not path:
                return
            if (not str(path).lower().endswith(".data")
                    or not VAULT_AVAILABLE or not vault.is_vault(path)):
                QMessageBox.warning(self, "导入失败",
                                    "只能导入本程序保存的 .data 加密仓库文件。")
                return
            pwd, ok = PasswordDialog.ask(
                self, "验证原用户密码",
                "文件：%s\n\n该加密文件受原用户的登录密码保护。\n"
                "请输入原用户的登录密码；验证通过后才允许导入（防止加密文件被盗取后直接导入）。" %
                os.path.basename(path),
                confirm=False, min_len=0, ok_text="验证并导入")
            if not ok:
                return
            busy = self._busy("正在验证原用户密码并读取加密仓库…")
            try:
                payload = vault.verify_password(path, pwd)
            finally:
                busy.close()
            if payload is None:
                QMessageBox.warning(
                    self, "导入被拒绝",
                    "密码错误或文件已损坏，未导入任何数据。\n\n"
                    "没有原用户的登录密码无法读取加密文件，请向文件所有者获取密码。")
                return
            backup = self._vault_to_backup_payload(payload)
            if not (backup["diary_tree"] or backup["doc_tree"]
                    or backup["entries"] or backup["docs"]):
                QMessageBox.warning(self, "导入失败", "该仓库中没有可识别的日记/文档数据。")
                return
            mode = self._ask_import_mode(self._backup_summary(backup))
            if not mode:
                return
            n1, n2, backup_dir, n_img = self._apply_backup(
                backup, overwrite=(mode == "overwrite"))
            # 导入的数据用当前账号密码重新加密进本仓库，保证本机仍可正常解锁
            re_ok, re_msg = (True, "")
            if VAULT_AVAILABLE and VAULT_PATH:
                re_ok, re_msg = commit_vault(password=VAULT_PWD)
            msg = "导入完成。\n\n日记：%d 篇\n文档：%d 个" % (n1, n2)
            if n_img:
                msg += "\n图片：恢复 %d 张" % n_img
            if backup_dir:
                msg += "\n\n导入前的数据已自动备份到：\n%s" % backup_dir
            if re_ok:
                msg += "\n\n已用当前账号密码重新加密保存。"
            else:
                msg += ("\n\n警告：写入加密仓库失败（%s）。\n"
                        "数据当前只保存在运行目录，请勿直接退出，可稍后重试保存。" % re_msg)
            QMessageBox.information(self, "完成", msg)
        except Exception as e:
            QMessageBox.warning(self, "导入失败", "加密导入未完成：%s" % e)
    def _print_document(self):
        """按「当前界面显示的这一篇」生成可打印的 QTextDocument（含标题与元信息）。"""
        node = None
        store = self.diary_tree if self.current_module == "diary" else self.doc_tree
        if TREE_AVAILABLE and store and self.current_node:
            node = store.get(self.current_node)
        if node is not None:
            name = node.name
        else:
            name = self.current or ""
        title = self.title_edit.text().strip() or name or "无标题"
        # Markdown / 代码：打印渲染后的排版，而不是源码；纯文本只取一次
        plain, is_code = None, False
        if MD_AVAILABLE:
            if self.md_mode:
                if self.md_source is None:
                    plain = self.content.toPlainText()
            else:
                plain = self.content.toPlainText()
                is_code = looks_like_code(plain)
        if MD_AVAILABLE and self.md_mode:
            raw = self.md_source if self.md_source is not None else plain
            body = md_render_markdown(raw, self._md_palette())
        elif is_code:
            body = md_render_code(plain, self._md_palette())
        else:
            body = self.content.toHtml() or ""

        # 高分辨率打印下 Qt 会把 CSS 的 px 当成设备像素，正文会缩成约 0.7pt，
        # 必须先换算成 pt，否则打印出来的 PDF 会出现「标题巨大、正文极小」。
        body = html_for_print(body)

        meta = []
        if self.md_mode:
            meta.append("Markdown")
        if self.current_module == "diary":
            week = ""
            try:
                week = WEEKDAYS[datetime.strptime(name, TIME_FMT).weekday()]
            except Exception:
                week = ""
            if name:
                meta.append(("%s %s" % (name, week)).strip())
            tags = self.tags_edit.text().strip()
            if tags:
                meta.append("标签：%s" % tags)
        else:
            meta.append("文档")

        doc = DiaryDocument(None, WORK_DIR) if IMG_AVAILABLE else QTextDocument()
        doc.setDocumentMargin(36)
        # 打印模板统一用 pt（不用 px），并显式给定默认字体，避免不同
        # 打印机 DPI 下标题/元信息与正文字号体系错开。
        doc.setDefaultFont(QFont("Microsoft YaHei", UI_FONT_PT))
        doc.setHtml(
            "<h2 style='margin:0 0 8pt 0;font-size:18pt;font-weight:600;'>%s</h2>"
            "<p style='color:#6b6b6b;margin:0 0 10pt 0;font-size:10pt;'>%s</p>"
            "<hr>%s" % (html.escape(title), html.escape("　".join(meta)), body))
        if IMG_AVAILABLE:
            # 打印版面宽度有限（A4 约 620px），超宽图片等比缩小，避免被裁掉
            try:
                image_support.cap_document_images(doc, 620)
            except Exception:
                pass
        doc.setMetaInformation(QTextDocument.DocumentTitle, title)
        return doc

    def print_diary(self):
        """打印「当前界面正在显示的这一篇」——日记或文档，取编辑器里的实时内容。

        旧实现从 self.entries（旧版扁平字典）按 self.current 取数据，
        树形目录里的日记/文档根本不在那个字典里，于是永远打印出一个空白的默认页。
        """
        self.flush_save(repaint=False)
        doc = self._print_document()
        printer = QPrinter(QPrinter.HighResolution)
        printer.setDocName(doc.metaInformation(QTextDocument.DocumentTitle) or APP_NAME)
        dialog = QPrintDialog(printer, self)
        if dialog.exec_() == QPrintDialog.Accepted:
            doc.print_(printer)

    def toggle_fullscreen(self):
        """F11：进入 / 退出「专注全屏」——隐藏标题栏、菜单栏与左侧栏，正文铺满整屏"""
        if self.is_fullscreen:
            self._exit_fullscreen()
        else:
            self._enter_fullscreen()

    def _enter_fullscreen(self):
        self.normal_geometry = self.geometry()
        self._fs_prev_state = self.windowState()
        # 记录并隐藏所有非正文区域，让正文真正铺满整屏
        self._fs_hidden = []
        for w in (getattr(self, "titlebar", None), getattr(self, "menubar", None),
                  getattr(self, "iconbar", None), getattr(self, "sidebar", None)):
            if w is not None and w.isVisible():
                self._fs_hidden.append(w)
                w.hide()
        self.setWindowState(Qt.WindowNoState)
        self.showFullScreen()
        self.is_fullscreen = True
        self._sync_fullscreen_buttons()

    def _exit_fullscreen(self):
        self.is_fullscreen = False
        prev = getattr(self, "_fs_prev_state", Qt.WindowNoState)
        self.setWindowState(Qt.WindowNoState)
        self.showNormal()
        for w in getattr(self, "_fs_hidden", []):
            w.show()
        self._fs_hidden = []
        if prev & Qt.WindowMaximized:
            self.showMaximized()
        elif not self.normal_geometry.isNull():
            self.setGeometry(self.normal_geometry)
        self._sync_fullscreen_buttons()

    def _sync_fullscreen_buttons(self):
        """同步窗口按钮与大标题栏提示文本"""
        if hasattr(self, "max_btn"):
            self.max_btn.setText("❐" if self.isMaximized() else "□")
            self.max_btn.setToolTip("最大化 / 还原")
        if hasattr(self, "fs_btn"):
            self.fs_btn.setText("⤡ 退出" if self.is_fullscreen else "⛶ 全屏")
            self.fs_btn.setToolTip("退出专注全屏 (F11 / Esc)" if self.is_fullscreen
                                   else "专注全屏：只留正文铺满整屏 (F11)")
        if hasattr(self, "title_text"):
            self.title_text.setToolTip("专注全屏中 · 按 F11 或 Esc 还原" if self.is_fullscreen else "")

    def show_tech_support(self):
        """点击顶部「技术支持」：弹窗显示联系 QQ"""
        QMessageBox.information(self, "技术支持", TECH_QQ, QMessageBox.Ok)

    # ---------- 加密仓库管理 ----------
    def show_vault_info(self):
        """仓库信息：只对外体现体积与最后修改时间，不泄露任何条目内容。"""
        if not (VAULT_AVAILABLE and VAULT_PATH and os.path.isfile(VAULT_PATH)):
            QMessageBox.information(self, "加密仓库", "当前未启用加密仓库。")
            return
        # 只读取仓库文件信息：不再为了显示体积/时间触发整库 collect + 全量重加密
        # （大仓库下会卡住数秒，还会无谓轮换掉一份真实自动备份）。
        try:
            inf = vault.info(VAULT_PATH)
            text = ("加密文件：%s\n"
                    "文件体积：%s\n"
                    "最后修改时间：%s\n\n"
                    "全部日记、文档、图片与上传文件都加密保存在这一个文件中；\n"
                    "文件本身只体现体积与修改时间，内容对外不可见。\n"
                    "换设备时用账号密码加载此文件即可还原全部数据。"
                    % (os.path.basename(inf["path"]), inf["size_text"], inf["mtime_text"]))
            try:
                bks = vault.list_backups(VAULT_PATH)
                if bks:
                    text += ("\n\n自动备份（%d 份，位于 Backup 文件夹）：\n" % len(bks))
                    for b in bks[:8]:
                        text += "  %s  %s\n" % (b["mtime_text"], b["size_text"])
            except Exception:
                pass
            QMessageBox.information(self, "加密仓库信息", text)
        except Exception as e:
            QMessageBox.warning(self, "提示", "读取仓库信息失败：%s" % e)

    def load_other_vault(self):
        """跨设备加载：选择仓库文件 + 输入账号密码，解锁后替换当前仓库。"""
        global VAULT_PATH, VAULT_PWD
        if not VAULT_AVAILABLE:
            QMessageBox.warning(self, "提示", "加密组件不可用。")
            return
        path, _ = QFileDialog.getOpenFileName(
            self, "选择加密仓库文件", app_dir(), "加密仓库 (*.data);;所有文件 (*)")
        if not path:
            return
        payload = None
        pwd = None
        cancelled = False
        for _ in range(3):
            p, ok = PasswordDialog.ask(
                self, "加载加密仓库",
                "仓库：%s\n请输入该仓库的解锁密码（即账号登录密码）。" % os.path.basename(path),
                confirm=False, min_len=0, ok_text="解锁")
            if not ok:
                cancelled = True       # 取消即退出，不再连续弹 3 次密码框
                break
            payload = vault.verify_password(path, p)
            if payload is not None:
                pwd = p
                break
        if payload is None:
            if cancelled:
                QMessageBox.information(self, "已取消", "已取消加载仓库。")
            else:
                QMessageBox.warning(self, "加载失败", "密码错误或文件不是有效的加密仓库。")
            return
        old_path, old_pwd = VAULT_PATH, VAULT_PWD
        try:
            # 先解锁并还原新仓库数据，成功后再切换会话与配置
            merge_legacy_data(payload, pwd, path)
            vault.purge_plaintext(WORK_DIR)
            vault.restore(payload, WORK_DIR)
            VAULT_PATH, VAULT_PWD = path, pwd
            save_vault_config(path)
        except Exception as e:
            # 还原失败：保持原仓库会话与配置，避免误指向未加载成功的仓库
            VAULT_PATH, VAULT_PWD = old_path, old_pwd
            try:
                if old_path:
                    save_vault_config(old_path)
            except Exception:
                pass
            QMessageBox.warning(self, "加载失败", "加载仓库失败：%s" % e)
            return
        try:
            self._reload_after_vault_switch()
        except Exception:
            pass
        QMessageBox.information(self, "完成", "已加载加密仓库：\n%s" % path)

    def copy_vault(self):
        """另存仓库副本：把当前加密文件原样复制一份，便于备份/迁移。"""
        if not (VAULT_AVAILABLE and VAULT_PATH and os.path.isfile(VAULT_PATH)):
            QMessageBox.information(self, "提示", "当前未启用加密仓库。")
            return
        commit_vault()
        default = os.path.join(app_dir(), "Data", "%s数据_副本.data" % APP_NAME)
        path, _ = QFileDialog.getSaveFileName(
            self, "另存加密仓库副本", default, "加密仓库 (*.data)")
        if not path:
            return
        if not path.lower().endswith(".data"):
            path += ".data"
        try:
            shutil.copy2(VAULT_PATH, path)
            QMessageBox.information(self, "完成", "仓库副本已保存到：\n%s" % path)
        except Exception as e:
            QMessageBox.warning(self, "失败", "复制失败：%s" % e)

    def toggle_maximize(self):
        """标题栏 □：最大化 / 还原（保留任务栏）"""
        if self.isMaximized():
            self.showNormal()
        else:
            self.showMaximized()
        self._sync_fullscreen_buttons()

    # ---------- 系统托盘 / 单实例 ----------
    def init_tray(self):
        """初始化右下角系统托盘图标"""
        icon = make_icon()
        self.tray = QSystemTrayIcon(icon, self)
        self.tray.setToolTip(APP_NAME + "（双击打开）")

        menu = QMenu()
        act_open = QAction("打开记事本", self)
        act_open.triggered.connect(self.restore_from_tray)
        act_hide = QAction("隐藏到托盘", self)
        act_hide.triggered.connect(self.hide_to_tray)
        act_quit = QAction("退出程序", self)
        act_quit.triggered.connect(self.quit_app)
        menu.addAction(act_open)
        menu.addAction(act_hide)
        menu.addSeparator()
        menu.addAction(act_quit)
        self.tray.setContextMenu(menu)
        self.tray.activated.connect(self.on_tray_activated)
        if QSystemTrayIcon.isSystemTrayAvailable():
            self.tray.show()

    def on_tray_activated(self, reason):
        """单击/双击托盘图标切换窗口显示"""
        if reason in (QSystemTrayIcon.Trigger, QSystemTrayIcon.DoubleClick):
            if self.isVisible():
                self.hide_to_tray()
            else:
                self.restore_from_tray()

    def hide_to_tray(self):
        """保存并隐藏到托盘（进程继续留在右下角，静默不弹任何提示）"""
        if self.save_timer.isActive():
            self.save_timer.stop()
        self.flush_save()
        self.hide()

    def restore_from_tray(self):
        """从托盘恢复并显示窗口（供托盘菜单/第二个进程调用）"""
        if self.is_fullscreen:
            # 保持铺满工作区（仍留出任务栏）
            scr = QApplication.primaryScreen()
            if scr is not None:
                self.setGeometry(scr.availableGeometry())
        else:
            # 恢复为普通窗口：取消最大化，确保还原后可以自由拖动
            if self.isMaximized():
                self.setWindowState(Qt.WindowNoState)
            if not self.normal_geometry.isNull():
                self.setGeometry(self.normal_geometry)
            self._sync_fullscreen_buttons()
        self.show()
        self.raise_()
        self.activateWindow()

    def quit_app(self):
        """真正退出：强制保存 + 关闭单实例管道 + 结束进程"""
        self._really_quit = True
        if self.save_timer.isActive():
            self.save_timer.stop()
        self.flush_save()
        # 退出前把全部数据加密回写仓库，并清除运行时明文
        try:
            commit_vault(show_busy=True, clear_plaintext=True)
        except Exception:
            pass
        self.tray.hide()
        server = getattr(self, "_server", None)
        if server:
            server.close()
        clear_lock()
        QApplication.instance().quit()

    def closeEvent(self, event):
        """点 ✕ / Alt+F4 只隐藏到托盘；仅托盘菜单'退出程序'才真正退出"""
        if self._really_quit:
            if self.save_timer.isActive():
                self.save_timer.stop()
            self.flush_save()
            event.accept()
        else:
            event.ignore()
            self.hide_to_tray()

    def keyPressEvent(self, event):
        # 注意：不要用 Esc 关闭窗口。中文输入法打字时按 Esc 取消候选词，
        # 事件会穿透到窗口导致误关闭。关闭只通过工具栏的 ✕ 按钮。
        mods = event.modifiers()
        if (mods & Qt.ControlModifier) and (mods & Qt.ShiftModifier):
            if event.key() == Qt.Key_E:
                self.export_encrypted(); return
            if event.key() == Qt.Key_I:
                self.import_encrypted(); return
            if event.key() == Qt.Key_G:
                self.insert_image_dialog(); return
        if (mods & Qt.ControlModifier or mods & Qt.MetaModifier) and event.key() == Qt.Key_P:
            self.print_diary(); return
        if (mods & Qt.ControlModifier or mods & Qt.MetaModifier) and event.key() == Qt.Key_S:
            self.flush_save()
        elif event.key() == Qt.Key_Escape:
            # Esc 仅用于退出全屏，非全屏状态下不关闭窗口
            if self.is_fullscreen:
                self.toggle_fullscreen()
            else:
                super().keyPressEvent(event)
        elif event.key() == Qt.Key_F11:
            self.toggle_fullscreen()
        else:
            super().keyPressEvent(event)

    # 无边框窗口拖动：最大化 / 全屏时锁定在屏幕，普通状态才允许拖动
    def mousePressEvent(self, event):
        if event.button() == Qt.LeftButton:
            if self.isMaximized() or self.isFullScreen():
                self.old_pos = None
            else:
                self.old_pos = event.globalPos()

    def mouseMoveEvent(self, event):
        if self.old_pos and (event.buttons() & Qt.LeftButton):
            if self.isMaximized() or self.isFullScreen():
                self.old_pos = None
                return
            self.move(self.pos() + event.globalPos() - self.old_pos)
            self.old_pos = event.globalPos()

    def mouseReleaseEvent(self, event):
        self.old_pos = None


AUTH_STYLE_RAW = """
QWidget{font-family:'Microsoft YaHei',sans-serif;font-weight:500;color:#274B6D;}
QDialog{background:#dfecfa;font-family:'Microsoft YaHei',sans-serif;}
#brand{font-size:22px;font-weight:700;color:#2d6fa3;}
#sub{font-size:16px;color:#6c86a0;}
QLabel{color:#274B6D;font-size:16px;}
QLineEdit{border:1px solid #b9d2e8;border-radius:8px;padding:8px 12px;
    background:#fff;font-size:16px;min-height:24px;max-height:44px;color:#274B6D;}
QLineEdit:focus{border-color:#4a90d9;}
QComboBox{border:1px solid #b9d2e8;border-radius:8px;padding:7px 10px;
    background:#fff;min-height:24px;max-height:44px;
    font-family:'Microsoft YaHei';font-size:16px;font-weight:500;color:#274B6D;}
/* 下拉弹出层是独立窗口，必须单独指定字体，否则退回系统默认大字体，与主界面不协调 */
QComboBox QAbstractItemView{background:#fff;color:#274B6D;
    border:1px solid #b9d2e8;border-radius:6px;
    font-family:'Microsoft YaHei';font-size:16px;font-weight:500;outline:none;}
QComboBox QAbstractItemView::item{min-height:24px;padding:2px 10px;}
QComboBox QAbstractItemView::item:selected{background:#2d6fa3;color:#fff;}
QPushButton{border:none;background:#2d6fa3;color:#fff;border-radius:8px;
    padding:9px 16px;font-size:16px;font-weight:600;min-height:24px;max-height:44px;}
QPushButton:hover{background:#1e5c8e;}
QPushButton#link{background:transparent;color:#2d6fa3;font-size:16px;font-weight:400;padding:4px;}
QPushButton#link:hover{color:#17456d;text-decoration:underline;}
#err{color:#c0392b;font-size:16px;min-height:16px;}
#hint{color:#6c86a0;font-size:16px;}
"""

# eDiary 风格登录页专属样式（追加在统一缩放之后：13px 用于次要路径文字）
EDIRY_AUTH_STYLE = """
#authSide{background:qlineargradient(x1:0,y1:0,x2:0,y2:1,
    stop:0 #2e77ae,stop:1 #1a5484);}
#authSideTitle{color:#FFFFFF;font-size:22px;font-weight:700;}
#authSideSub{color:#C7DFF3;font-size:13px;}
#authMain{background:qlineargradient(x1:0,y1:0,x2:1,y2:1,
    stop:0 #E9F4FE,stop:1 #CFE3F6);}
#vaultTitle{color:#294E70;font-size:22px;font-weight:700;}
#vaultOpen,#vaultNew{background:#FFFFFF;color:#2D6FA3;border:1px solid #A9C7E4;
    border-radius:8px;font-size:16px;padding:6px 14px;min-height:26px;}
#vaultOpen:hover,#vaultNew:hover{background:#F2F8FF;border-color:#4A90D9;}
QMenu{background:#FFFFFF;color:#274B6D;border:1px solid #BFD6EA;font-size:16px;}
QMenu::item{padding:6px 20px;}
QMenu::item:selected{background:#DDEBFA;color:#1E5C8E;}
#vaultList{background:transparent;border:none;}
#vaultCard{background:#FFFFFF;border:1px solid #C6DCEF;border-radius:10px;}
#vaultCard[selected="true"]{background:#FFFFFF;border:2px solid #4A90D9;}
#vaultName{color:#294E70;font-size:16px;font-weight:700;}
#vaultPath{color:#7A93A9;font-size:13px;}
#vaultEmpty{color:#7A93A9;font-size:16px;qproperty-alignment:AlignHCenter;}
#loginCard{background:#FFFFFF;border:1px solid #BFD6EA;border-radius:12px;}
#newVaultHint{color:#3E6182;font-size:16px;}
#newVaultExample{color:#7A93A9;font-size:13px;}
"""

# 登录窗口与主界面同一套缩放规则，避免两处字号不一致
AUTH_STYLE = scale_fonts(AUTH_STYLE_RAW) + EDIRY_AUTH_STYLE + MSG_BOX_STYLE


class VaultCard(QWidget):
    """eDiary 风格仓库卡片：左侧图标 + 名称 + 路径，选中时蓝色描边。"""

    def __init__(self, path, parent=None):
        super().__init__(parent)
        self.path = path
        self.setObjectName("vaultCard")
        h = QHBoxLayout(self)
        h.setContentsMargins(12, 7, 12, 7)
        h.setSpacing(10)
        icon = QLabel()
        pix = _draw_app_icon(30)
        icon.setPixmap(pix)
        icon.setFixedSize(30, 30)
        h.addWidget(icon)
        col = QVBoxLayout(); col.setSpacing(2)
        name = QLabel(os.path.splitext(os.path.basename(path))[0])
        name.setObjectName("vaultName")
        path_lab = QLabel(os.path.abspath(path))
        path_lab.setObjectName("vaultPath")
        col.addWidget(name); col.addWidget(path_lab)
        h.addLayout(col, 1)
        self._path_label = path_lab
        self.set_selected(False)

    def resizeEvent(self, event):
        """路径过长时按可用宽度做省略号截断，避免撑宽卡片导致右侧按钮被裁。"""
        super().resizeEvent(event)
        lab = getattr(self, "_path_label", None)
        if lab is None:
            return
        full = os.path.abspath(self.path)
        fm = lab.fontMetrics()
        width = max(80, lab.width())
        lab.setText(fm.elidedText(full, Qt.ElideMiddle, width))

    def set_selected(self, on):
        self.setProperty("selected", "true" if on else "false")
        self.style().polish(self)


class NewVaultDialog(QDialog):
    """eDiary 风格「新建日记本」弹窗：左侧要点说明 + 右侧名称与位置。"""

    def __init__(self, parent=None, default_dir=None):
        super().__init__(parent)
        self.setWindowTitle("新建记事本")
        self.setWindowIcon(make_icon())
        self.setModal(True)
        self.setMinimumWidth(600)
        self.setStyleSheet(AUTH_STYLE)
        self.setWindowFlags(self.windowFlags() & ~Qt.WindowContextHelpButtonHint)
        root = QHBoxLayout(self)
        root.setContentsMargins(0, 0, 0, 0); root.setSpacing(0)

        side = QWidget(); side.setObjectName("newVaultSide")
        side.setFixedWidth(196)
        sv = QVBoxLayout(side)
        sv.setContentsMargins(18, 20, 14, 18); sv.setSpacing(10)
        s1 = QLabel("请为你的记事本取一个好听的名称。")
        s1.setObjectName("newVaultHint"); s1.setWordWrap(True)
        s2 = QLabel("• 一个记事本对应一个加密文件\n• 全部日记、图片与附件都在其中\n• 解锁密码就是你的登录密码")
        s2.setObjectName("newVaultHint"); s2.setWordWrap(True)
        sv.addWidget(s1); sv.addSpacing(8); sv.addWidget(s2); sv.addStretch(1)
        side.setStyleSheet("#newVaultSide{background:#D6E8FA;}")
        root.addWidget(side)

        right = QWidget(); rv = QVBoxLayout(right)
        rv.setContentsMargins(24, 20, 24, 18); rv.setSpacing(10)
        rv.addWidget(QLabel("记事本的名称："))
        self.name_edit = QLineEdit("我的记事本")
        self.name_edit.selectAll()
        rv.addWidget(self.name_edit)
        ex = QLabel('（示例："我的记事本"，"工作日志"，"学习笔记" 等）')
        ex.setObjectName("newVaultExample"); rv.addWidget(ex)
        rv.addSpacing(8)
        rv.addWidget(QLabel("存储目录："))
        dr = QHBoxLayout(); dr.setSpacing(6)
        self.dir_edit = QLineEdit(default_dir or app_dir())
        self.dir_edit.setReadOnly(True)
        browse = QPushButton("浏览…"); browse.setObjectName("vaultNew")
        browse.clicked.connect(self._browse)
        dr.addWidget(self.dir_edit, 1); dr.addWidget(browse)
        rv.addLayout(dr)
        self.err = QLabel(""); self.err.setObjectName("err")
        rv.addWidget(self.err)
        row = QHBoxLayout(); row.addStretch(1)
        cancel = QPushButton("取消"); cancel.setObjectName("vaultNew")
        cancel.clicked.connect(self.reject)
        ok = QPushButton("创建"); ok.setDefault(True); ok.clicked.connect(self._on_ok)
        row.addWidget(cancel); row.addWidget(ok)
        rv.addLayout(row)
        root.addWidget(right, 1)
        self.name_edit.setFocus(); self.name_edit.selectAll()

    def _browse(self):
        folder = QFileDialog.getExistingDirectory(
            self, "选择存储目录", self.dir_edit.text() or app_dir(),
            QFileDialog.ShowDirsOnly | QFileDialog.DontResolveSymlinks)
        if folder:
            self.dir_edit.setText(folder)

    def _on_ok(self):
        folder = self.dir_edit.text().strip()
        name = self.name_edit.text().strip()
        if not folder or not os.path.isdir(folder):
            self.err.setText("请选择有效的存储目录"); return
        base = os.path.splitext(name)[0] if name.lower().endswith(".data") else name
        if not base:
            self.err.setText("请输入记事本名称"); return
        if any(ch in base for ch in '\\/:*?"<>|'):
            self.err.setText('名称不能包含 \\ / : * ? " < > |'); return
        # 使用用户实际选择的存储目录（默认 Data 目录），不再忽略所选目录
        self._path = os.path.join(folder, base + ".data")
        self.accept()

    def result_path(self):
        return getattr(self, "_path", "")


class AuthDialog(QDialog):
    """登录 / 创建账号 / 密保找回 三合一对话框"""
    PAGE_LOGIN, PAGE_REGISTER = 0, 1

    def __init__(self, account, parent=None, opened_vault=""):
        super().__init__(parent)
        self.account = account
        self.authed_user = None
        self.authed_password = None      # 登录密码：用作加密仓库的密钥，仅在内存中传递
        self.opened_vault = opened_vault # 双击 .data 打开时带入的仓库路径
        self.setWindowTitle(APP_NAME + " - 开始")
        self.setWindowIcon(make_icon())
        # 紧凑但保证内容完整：右侧标题+按钮、仓库卡片路径、登录表单都不能被裁切
        self.resize(600, 400)
        self.setMinimumSize(580, 360)
        self.setStyleSheet(AUTH_STYLE)
        self.setWindowFlags(self.windowFlags() & ~Qt.WindowContextHelpButtonHint)

        root = QHBoxLayout(self)
        root.setContentsMargins(0, 0, 0, 0); root.setSpacing(0)
        root.addWidget(self._build_side())

        right = QWidget(); right.setObjectName("authMain")
        rv = QVBoxLayout(right)
        rv.setContentsMargins(16, 14, 16, 14); rv.setSpacing(9)
        self.stack = QStackedWidget()
        rv.addWidget(self.stack, 1)
        self.stack.addWidget(self._build_login())
        self.stack.addWidget(self._build_register())
        root.addWidget(right, 1)

        # 无论是否已创建账号，一律先显示登录页（eDiary「开始」页）
        self.stack.setCurrentIndex(self.PAGE_LOGIN)
        self._refresh_vault_list(prefer=self.opened_vault or None)
        if self.opened_vault:
            self._set_tip(
                "已选择加密仓库：%s\n请输入该仓库的账号和密码解锁查看。"
                % os.path.basename(self.opened_vault))
        elif account:
            self.lg_user.setText(account.get("username", ""))
            self.lg_pass.setFocus()
        else:
            # 本机账号已随工作目录清除：默认填上设备上次登录的用户名，
            # 用户输密码即可从选中仓库恢复，不再像首次使用那样引导建号。
            last = load_last_user()
            if last:
                self.lg_user.setText(last)
                self.lg_pass.setFocus()
            else:
                self.lg_user.setFocus()
                self._set_tip("首次使用？请点下方「没有账号？创建账号」")
        self._adapt_height()
        self.stack.currentChanged.connect(self._adapt_height)
        self.center()

    def _build_side(self):
        """左侧深蓝品牌栏：图标 + 应用名 + 版本。"""
        side = QWidget(); side.setObjectName("authSide")
        side.setFixedWidth(140)
        v = QVBoxLayout(side)
        v.setContentsMargins(12, 30, 12, 18); v.setSpacing(7)
        ic = QLabel(); ic.setPixmap(_draw_app_icon(58))
        ic.setAlignment(Qt.AlignCenter)
        title = QLabel("记事本"); title.setObjectName("authSideTitle")
        title.setAlignment(Qt.AlignCenter)
        ver = QLabel(APP_VERSION); ver.setObjectName("authSideSub")
        ver.setAlignment(Qt.AlignCenter)
        upd = QLabel("更新 %s" % APP_UPDATE_DATE); upd.setObjectName("authSideSub")
        upd.setAlignment(Qt.AlignCenter)
        v.addWidget(ic); v.addWidget(title); v.addWidget(ver); v.addWidget(upd); v.addStretch(1)
        foot = QLabel("私密记事\n安全存储"); foot.setObjectName("authSideSub")
        foot.setAlignment(Qt.AlignCenter)
        v.addWidget(foot)
        return side

    def _adapt_height(self):
        """按页面实际内容高度调整，确保仓库列表/表单/链接完整可见。"""
        page = self.stack.currentWidget()
        if not page:
            return
        # 先激活布局，避免隐藏控件残留的旧 geometry 让 sizeHint 失真
        if page.layout():
            page.layout().activate()
        scr = QApplication.primaryScreen()
        screen = scr.availableGeometry() if scr is not None else QRect(0, 0, 1280, 800)
        needed = page.sizeHint().height() + 36
        self.resize(self.width(), min(max(360, needed), screen.height() - 40))

    def center(self):
        scr = QApplication.primaryScreen()
        g = scr.availableGeometry() if scr is not None else QRect(0, 0, 1280, 800)
        self.move((g.width() - self.width()) // 2, (g.height() - self.height()) // 2)

    def _field(self, placeholder, password=False):
        e = QLineEdit()
        e.setPlaceholderText(placeholder)
        e.setFixedHeight(38)
        if password:
            e.setEchoMode(QLineEdit.Password)
        return e

    def _set_tip(self, text):
        """设置登录提示：有文字才显示，避免空标签占用行高。"""
        self.lg_tip.setText(text)
        self.lg_tip.setVisible(bool(text))

    def _set_err(self, text):
        """设置登录错误：有文字才显示，避免空标签占用行高。"""
        self.lg_err.setText(text)
        self.lg_err.setVisible(bool(text))
        if text:
            self.lg_tip.hide()

    # ---- 登录页（eDiary 风格：日记库列表 + 账号登录）----
    def _build_login(self):
        page = QWidget(); v = QVBoxLayout(page)
        v.setContentsMargins(0, 0, 0, 0); v.setSpacing(12)

        header = QHBoxLayout(); header.setSpacing(8)
        title = QLabel("日记库"); title.setObjectName("vaultTitle")
        header.addWidget(title); header.addStretch(1)
        self.open_btn = QToolButton()
        self.open_btn.setObjectName("vaultOpen")
        self.open_btn.setText("打开")
        self.open_btn.setPopupMode(QToolButton.InstantPopup)
        self.open_btn.setMenu(self._build_open_menu())
        header.addWidget(self.open_btn)
        new_btn = QPushButton("＋ 新建记事本"); new_btn.setObjectName("vaultNew")
        new_btn.clicked.connect(self.new_vault)
        header.addWidget(new_btn)
        v.addLayout(header)

        line = QFrame(); line.setFrameShape(QFrame.HLine)
        line.setStyleSheet("color:#B9D2E8;")
        v.addWidget(line)

        self.vault_paths = []
        self.vault_list = QListWidget(); self.vault_list.setObjectName("vaultList")
        self.vault_list.setSelectionMode(QAbstractItemView.SingleSelection)
        self.vault_list.setSpacing(6)
        self.vault_list.setMaximumHeight(156)   # 最多显示 2 项，避免列表撑高窗口
        self.vault_list.itemSelectionChanged.connect(self._on_vault_selected)
        self.vault_list.itemDoubleClicked.connect(lambda: self.do_login())
        v.addWidget(self.vault_list)
        self.vault_empty = QLabel(
            "暂无记事本。点击右上角「＋ 新建记事本」创建，\n"
            "或点「打开」加载已有的 .data 加密仓库。")
        self.vault_empty.setObjectName("vaultEmpty")
        self.vault_empty.setWordWrap(True)
        v.addWidget(self.vault_empty)
        # 不再 addStretch：否则窗口比内容高时，用户名表单被推下去留下大片空白

        card = QFrame(); card.setObjectName("loginCard")
        cv = QVBoxLayout(card)
        cv.setContentsMargins(16, 12, 16, 12); cv.setSpacing(7)
        self.lg_user = self._field("用户名")
        self.lg_pass = self._field("密码", True)
        self.lg_pass.returnPressed.connect(self.do_login)
        self.lg_err = QLabel(""); self.lg_err.setObjectName("err")
        self.lg_err.hide()
        self.lg_tip = QLabel(""); self.lg_tip.setObjectName("hint")
        self.lg_tip.setWordWrap(True)
        self.lg_tip.hide()          # 无提示时不占行高
        btn = QPushButton("登录"); btn.setFixedHeight(36)
        btn.clicked.connect(self.do_login)
        cv.addWidget(self.lg_user); cv.addWidget(self.lg_pass)
        cv.addWidget(self.lg_err); cv.addWidget(self.lg_tip)
        cv.addWidget(btn)

        links = QHBoxLayout(); links.setSpacing(0)
        link = QPushButton("忘记密码？"); link.setObjectName("link")
        link.clicked.connect(self.open_recover_dialog)
        reg_link = QPushButton("创建账号"); reg_link.setObjectName("link")
        reg_link.clicked.connect(lambda: self.stack.setCurrentIndex(self.PAGE_REGISTER))
        vault_link = QPushButton("其它设备"); vault_link.setObjectName("link")
        vault_link.setToolTip("从其它设备加载加密仓库")
        vault_link.clicked.connect(self.login_from_vault)
        links.addWidget(link); links.addStretch(1)
        links.addWidget(reg_link); links.addStretch(1)
        links.addWidget(vault_link)
        cv.addLayout(links)
        v.addWidget(card)
        return page

    def _build_open_menu(self):
        """「打开 ▾」：选本地文件 + 最近使用的仓库快捷项。"""
        menu = QMenu(self)
        menu.addAction("选择本地仓库文件…", self.browse_vault)
        menu.addSeparator()
        for p in discover_vaults():
            name = os.path.splitext(os.path.basename(p))[0]
            menu.addAction(name, lambda path=p: self.select_vault(path))
        return menu

    def _refresh_vault_list(self, prefer=None):
        """刷新日记库列表；优先选中上次使用的仓库（退出后再次登录默认加载）。"""
        paths = discover_vaults()
        if prefer:
            p = os.path.abspath(prefer)
            if p not in paths and os.path.isfile(p):
                paths.insert(0, p)
        self.vault_paths = paths
        self.vault_list.clear()
        if paths:
            self.vault_list.show()
            self.vault_empty.hide()   # 空态文案也隐藏，避免用户名表单上方留白
        else:
            self.vault_list.hide()
            self.vault_list.setFixedHeight(0)   # 隐藏后不留旧 geometry 占位
            self.vault_empty.hide()
        configured = os.path.abspath(load_vault_config() or "")
        target = os.path.abspath(prefer or "")
        # 配置历史指向备份文件时，回退到列表里的第一个正库
        if not target:
            target = configured if any(
                os.path.abspath(x) == configured for x in paths[:8]) else (paths[0] if paths else "")
        target_row = -1
        for i, p in enumerate(paths):
            item = QListWidgetItem()
            item.setSizeHint(QSize(10, 62))
            self.vault_list.addItem(item)
            self.vault_list.setItemWidget(item, VaultCard(p))
            if os.path.abspath(p) == target:
                target_row = i
        if paths:
            self.vault_list.setFixedHeight(min(156, 68 * len(paths) + 8))
            self.vault_list.setCurrentRow(target_row if target_row >= 0 else 0)
        self._update_cards()

    def _update_cards(self):
        cur = self.vault_list.currentRow()
        for i in range(self.vault_list.count()):
            w = self.vault_list.itemWidget(self.vault_list.item(i))
            if w:
                w.set_selected(i == cur)

    def _on_vault_selected(self):
        """仅更新卡片选中态；不占用额外行高显示仓库体积/时间。"""
        self._update_cards()

    def _current_vault_path(self):
        row = self.vault_list.currentRow()
        if 0 <= row < len(self.vault_paths):
            return self.vault_paths[row]
        return ""

    def select_vault(self, path):
        p = os.path.abspath(path)
        for i, v in enumerate(self.vault_paths):
            if os.path.abspath(v) == p:
                self.vault_list.setCurrentRow(i)
                return
        self._refresh_vault_list(prefer=p)

    def browse_vault(self):
        path, _ = QFileDialog.getOpenFileName(
            self, "选择加密仓库文件（.data）", app_dir(),
            "加密仓库 (*.data);;所有文件 (*)")
        if path:
            self.select_vault(path)

    def new_vault(self):
        """eDiary 式新建：输入名称 + 目录，生成 Data\\名称.data 并直接登录。"""
        global PENDING_VAULT_PATH, PENDING_VAULT_PAYLOAD
        if not VAULT_AVAILABLE:
            QMessageBox.warning(self, "提示", "加密组件不可用，无法新建加密仓库。")
            return
        dlg = NewVaultDialog(self, default_dir=DATA_DIR)
        if dlg.exec_() != QDialog.Accepted:
            return
        path = dlg.result_path()
        if os.path.exists(path) and QMessageBox.question(
                self, "覆盖确认", "该位置已存在同名记事本，覆盖会丢失其中数据。继续？",
                QMessageBox.Yes | QMessageBox.No, QMessageBox.No) != QMessageBox.Yes:
            return
        u = self.lg_user.text().strip() or (self.account or {}).get("username", "")
        p = self.lg_pass.text()
        if not self.account:
            self._set_err("请先创建账号，再新建记事本")
            self.stack.setCurrentIndex(self.PAGE_REGISTER)
            return
        if not u or not p:
            self._set_err("请先在下方填写账号和密码，再新建记事本")
            self.lg_user.setFocus(); return
        if u != self.account.get("username") or not verify_password(self.account, p):
            self._set_err("账号或密码错误，无法新建加密仓库")
            return
        try:
            os.makedirs(os.path.dirname(path), exist_ok=True)
            import time as _time
            payload = {"app": APP_NAME, "format": "vault-1",
                       "createdAt": int(_time.time() * 1000),
                       "updatedAt": int(_time.time() * 1000),
                       "files": {}, "dirs": {}, "account_name": u}
            acc_file = ACCOUNT_FILE
            if os.path.isfile(acc_file):
                with open(acc_file, "r", encoding="utf-8") as f:
                    payload["files"]["account.json"] = f.read()
            busy = _busy_global("正在创建加密仓库…")
            try:
                vault.save(payload, p, path)
            finally:
                busy.close()
        except Exception as e:
            self._set_err("创建失败：%s" % e)
            return
        PENDING_VAULT_PATH = path
        PENDING_VAULT_PAYLOAD = payload
        self.authed_user = u
        self.authed_password = p
        self.accept()

    # ---- 创建账号页 ----
    def _build_register(self):
        page = QWidget(); v = QVBoxLayout(page)
        self.rg_user = self._field("设置用户名")
        self.rg_pass = self._field("设置密码（至少 6 位）", True)
        self.rg_pass2 = self._field("再次输入密码", True)
        self.rg_q = QComboBox(); self.rg_q.setFixedHeight(38)
        for q in SECURITY_QUESTIONS:
            self.rg_q.addItem(q)
        self.rg_q_custom = self._field("请输入自定义密保问题")
        self.rg_q_custom.setEnabled(False)
        self.rg_q.currentIndexChanged.connect(
            lambda i: self.rg_q_custom.setEnabled(i == len(SECURITY_QUESTIONS) - 1))
        self.rg_ans = self._field("密保答案（用于找回密码）")
        self.rg_err = QLabel(""); self.rg_err.setObjectName("err")
        hint = QLabel("首次使用，请创建账号并牢记密码与密保答案。")
        hint.setObjectName("hint"); hint.setWordWrap(True)
        btn = QPushButton("创建账号"); btn.setFixedHeight(40); btn.clicked.connect(self.do_register)
        back = QPushButton("已有账号？返回登录"); back.setObjectName("link")
        back.clicked.connect(lambda: self.stack.setCurrentIndex(self.PAGE_LOGIN))
        v.addWidget(self.rg_user); v.addSpacing(6)
        v.addWidget(self.rg_pass); v.addSpacing(6)
        v.addWidget(self.rg_pass2); v.addSpacing(6)
        v.addWidget(self.rg_q); v.addSpacing(6)
        v.addWidget(self.rg_q_custom); v.addSpacing(6)
        v.addWidget(self.rg_ans); v.addSpacing(4)
        v.addWidget(self.rg_err); v.addWidget(hint); v.addSpacing(4)
        v.addWidget(btn); v.addWidget(back)
        return page

    # ---- 找回密码：独立弹窗，先展示密保问题让用户输入答案 ----
    def open_recover_dialog(self):
        """弹窗展示当前账号的密保问题，回答正确后才能设置新密码"""
        if not self.account:
            QMessageBox.warning(self, "提示", "尚未创建账号，无法找回密码")
            return
        dlg = QDialog(self)
        dlg.setWindowTitle("找回密码")
        dlg.setWindowIcon(make_icon())
        dlg.setFixedWidth(430)
        dlg.setStyleSheet(AUTH_STYLE)
        dlg.setWindowFlags(dlg.windowFlags() & ~Qt.WindowContextHelpButtonHint)

        root = QVBoxLayout(dlg)
        root.setContentsMargins(28, 24, 28, 24)
        brand = QLabel("找回密码"); brand.setObjectName("brand")
        brand.setAlignment(Qt.AlignCenter)
        sub = QLabel("回答密保问题以重置密码"); sub.setObjectName("sub")
        sub.setAlignment(Qt.AlignCenter)
        root.addWidget(brand); root.addSpacing(2); root.addWidget(sub)
        root.addSpacing(16)

        # 密保问题（明文展示问题本身，答案仍是哈希存储）
        q_tip = QLabel("您的密保问题："); q_tip.setObjectName("hint")
        q_box = QLabel(self.account.get("question", "（未设置）"))
        q_box.setWordWrap(True)
        q_box.setStyleSheet(
            "color:#5a504a;font-size:16px;font-weight:500;"
            "background:#faf3ec;border:1px solid #e8dccd;border-radius:8px;padding:9px 12px;")
        ans = self._field("请输入密保答案")
        ans.returnPressed.connect(lambda: self._do_recover_verify(dlg, ans, err, new1, new2))
        err = QLabel(""); err.setObjectName("err")

        sep = QFrame(); sep.setFrameShape(QFrame.HLine)
        sep.setStyleSheet("color:#eee5da;")
        set_tip = QLabel("答案验证通过后，设置新密码"); set_tip.setObjectName("hint")
        # 加密仓库密钥由登录密码派生：重设密码需用原密码重新加密仓库（仅启用仓库时校验）
        oldpw = self._field("原密码（已启用加密仓库时必填）", True)
        new1 = self._field("新密码（至少 6 位）", True)
        new2 = self._field("再次输入新密码", True)
        new2.returnPressed.connect(lambda: self._do_recover_submit(dlg, ans, new1, new2, err, oldpw))

        btn = QPushButton("重置密码"); btn.setFixedHeight(42)
        btn.clicked.connect(lambda: self._do_recover_submit(dlg, ans, new1, new2, err, oldpw))
        cancel = QPushButton("返回登录"); cancel.setObjectName("link")
        cancel.clicked.connect(dlg.reject)

        for w in (q_tip, q_box):
            root.addWidget(w)
        root.addSpacing(12)
        root.addWidget(ans); root.addSpacing(4)
        root.addWidget(err); root.addSpacing(4)
        root.addWidget(sep); root.addSpacing(10)
        root.addWidget(set_tip); root.addSpacing(8)
        root.addWidget(oldpw); root.addSpacing(8)
        root.addWidget(new1); root.addSpacing(8)
        root.addWidget(new2); root.addSpacing(8)
        root.addWidget(btn); root.addWidget(cancel)

        dlg.adjustSize()
        scr = QApplication.primaryScreen()
        g = scr.availableGeometry() if scr is not None else QRect(0, 0, 1280, 800)
        dlg.move((g.width() - dlg.width()) // 2, (g.height() - dlg.height()) // 2)
        dlg.exec_()

    def _recover_err(self, err, msg):
        err.setStyleSheet("color:#c0392b;font-size:16px;min-height:16px;")
        err.setText(msg)

    def _do_recover_submit(self, dlg, ans, new1, new2, err, oldpw=None):
        """重置前先校验密保答案与（加密仓库的）原密码，再设置新密码"""
        if not self.account:
            self._recover_err(err, "尚未创建账号"); return
        if not ans.text().strip():
            self._recover_err(err, "请先回答密保问题"); ans.setFocus(); return
        if not verify_answer(self.account, ans.text()):
            self._recover_err(err, "密保答案错误"); ans.clear(); ans.setFocus(); return
        p, p2 = new1.text(), new2.text()
        if len(p) < 6:
            self._recover_err(err, "新密码至少 6 位"); return
        if p != p2:
            self._recover_err(err, "两次密码不一致"); return
        old = oldpw.text() if oldpw is not None else ""
        # 找到本机正在使用的加密仓库（若存在则必须用原密码重新加密，否则下次无法解锁）
        vault_file = ""
        try:
            for cand in (getattr(self, "opened_vault", ""), load_vault_config(),
                         default_vault_path()):
                if (cand and os.path.isfile(cand)
                        and (not VAULT_AVAILABLE or vault.is_vault(cand))):
                    vault_file = cand
                    break
        except Exception:
            vault_file = ""
        if vault_file and VAULT_AVAILABLE:
            if not old:
                self._recover_err(err, "请输入原密码：加密仓库需要用原密码重新加密")
                if oldpw is not None:
                    oldpw.setFocus()
                return
        old_salt, old_hash = self.account.get("pw_salt"), self.account.get("pw_hash")
        self.account["pw_salt"] = _new_salt()
        self.account["pw_hash"] = _hash_secret(p, self.account["pw_salt"])
        try:
            save_account(self.account)
        except Exception as e:
            self._recover_err(err, "保存失败：%s" % e); return
        if vault_file and VAULT_AVAILABLE:
            ok, msg = rekey_vault(old, p, vault_file)
            if not ok:
                self.account["pw_salt"], self.account["pw_hash"] = old_salt, old_hash
                try:
                    save_account(self.account)
                except Exception:
                    pass
                if "无法用旧密码解锁" in (msg or ""):
                    msg = "原密码错误，无法重新加密仓库"
                    if oldpw is not None:
                        oldpw.clear(); oldpw.setFocus()
                self._recover_err(err, msg); return
        dlg.accept()
        QMessageBox.information(self, "成功", "密码已重置，请用新密码登录。")
        self.stack.setCurrentIndex(self.PAGE_LOGIN)
        self.lg_user.setText(self.account.get("username", ""))
        self.lg_pass.clear()

    def _do_recover_verify(self, dlg, ans, err, new1, new2):
        """仅校验密保答案，正确则光标跳到新密码输入框"""
        if not self.account:
            self._recover_err(err, "尚未创建账号"); return
        if not ans.text().strip():
            self._recover_err(err, "请先回答密保问题"); ans.setFocus(); return
        if not verify_answer(self.account, ans.text()):
            self._recover_err(err, "密保答案错误"); ans.clear(); ans.setFocus(); return
        err.setStyleSheet("color:#3d8b5b;font-size:16px;min-height:16px;")
        err.setText("密保答案正确，请设置新密码")
        new1.setFocus()

    # ---- 动作 ----
    def _unlock_vault_login(self, path):
        """用登录框里填的账号密码解锁指定仓库，成功后恢复本机账号并接受登录。

        返回 True 表示已 accept；False 表示失败（错误提示已写入 lg_err）。
        """
        global PENDING_VAULT_PATH, PENDING_VAULT_PAYLOAD
        if not VAULT_AVAILABLE:
            self._set_err("加密组件不可用，无法加载仓库")
            return False
        u = self.lg_user.text().strip()
        p = self.lg_pass.text()
        if not u or not p:
            self._set_err("请先填写账号和密码")
            return False
        if not os.path.isfile(path):
            self._set_err("仓库文件不存在：%s" % path)
            return False
        payload = vault.verify_password(path, p)
        if payload is None:
            self._set_err("密码错误或文件不是有效的加密仓库")
            return False
        # 校验仓库内账号名（若有）与输入一致
        vault_user = payload.get("account_name")
        if vault_user and u != vault_user:
            self._set_err("账号名与仓库不匹配（该仓库属于：%s）" % vault_user)
            return False
        # 把仓库里的账号写回本机，供下次本地登录；其余数据由 setup_vault_session 还原
        acc_text = (payload.get("files") or {}).get("account.json")
        if not acc_text:
            self._set_err("仓库中缺少账号信息，无法在此设备登录")
            return False
        try:
            acc = json.loads(acc_text)
            if acc.get("username") != u or not verify_password(acc, p):
                self._set_err("账号或密码与仓库内记录不符")
                return False
            save_account(acc)
        except Exception as e:
            self._set_err("恢复账号失败：%s" % e)
            return False
        save_vault_config(path, last_user=u)
        self.authed_user = u
        self.authed_password = p
        PENDING_VAULT_PATH = path
        PENDING_VAULT_PAYLOAD = payload   # 已解密，setup_vault_session 直接复用
        self.accept()
        return True

    def login_from_vault(self):
        """其它设备：选择 .data 加密仓库 + 输入账号密码，解锁后恢复本机登录。"""
        path, _ = QFileDialog.getOpenFileName(
            self, "选择加密仓库文件（我的记事本.data）", app_dir(),
            "加密仓库 (*.data);;所有文件 (*)")
        if path:
            self._unlock_vault_login(path)

    def do_login(self):
        """登录：默认解锁日记库中选中的 .data，登录后直接还原并显示内容。"""
        global PENDING_VAULT_PATH, PENDING_VAULT_PAYLOAD
        # 双击 .data 打开：直接用输入账号密码解锁该仓库
        if self.opened_vault:
            self._unlock_vault_login(self.opened_vault)
            return
        selected = self._current_vault_path()
        if not self.account:
            # 本机无账号（退出时已随工作目录清除）：但仓库列表里通常仍有
            # 上次使用的 .data——直接走仓库解锁，账号会从仓库里恢复，
            # 绝不能跳去「创建账号」页让用户误以为数据丢了。
            if selected:
                self._unlock_vault_login(selected)
                return
            self._set_err("尚未创建账号")
            if hasattr(self, "lg_tip"):
                self._set_tip("首次使用，请先在「创建账号」里设置用户名与密码。")
            self.stack.setCurrentIndex(self.PAGE_REGISTER)
            self.rg_user.setFocus()
            return
        u, p = self.lg_user.text().strip(), self.lg_pass.text()
        if u != self.account.get("username") or not verify_password(self.account, p):
            self._set_err("用户名或密码错误")
            self.lg_pass.selectAll(); self.lg_pass.setFocus()
            return
        if selected:
            # 已选仓库：用同一账号密码解锁并加载（上次使用的仓库默认选中）
            if self._unlock_vault_login(selected):
                return
            return
        # 全新安装、无任何仓库：交给 setup_vault_session 引导创建
        save_last_user(u)
        PENDING_VAULT_PATH = None
        PENDING_VAULT_PAYLOAD = None
        self.authed_user = u
        self.authed_password = p
        self.accept()

    def do_register(self):
        global PENDING_VAULT_PATH, PENDING_VAULT_PAYLOAD
        u = self.rg_user.text().strip()
        p, p2 = self.rg_pass.text(), self.rg_pass2.text()
        ans = self.rg_ans.text().strip()
        qidx = self.rg_q.currentIndex()
        question = self.rg_q_custom.text().strip() if qidx == len(SECURITY_QUESTIONS) - 1 \
            else self.rg_q.currentText()
        if not u:
            self.rg_err.setText("请填写用户名"); return
        if len(p) < 6:
            self.rg_err.setText("密码至少 6 位"); return
        if p != p2:
            self.rg_err.setText("两次密码不一致"); return
        if not question:
            self.rg_err.setText("请设置密保问题"); return
        if not ans:
            self.rg_err.setText("请填写密保答案"); return
        acc = make_account(u, p, question, ans)
        try:
            save_account(acc)
        except Exception as e:
            self.rg_err.setText("保存失败：%s" % e); return
        self.account = acc
        save_last_user(u)
        PENDING_VAULT_PATH = None
        PENDING_VAULT_PAYLOAD = None
        self.authed_user = u
        self.authed_password = p
        self.accept()


def _draw_app_icon(size):
    """绘制应用图标：红色圆角底 + 白色「记」（与 app.ico 保持一致）"""
    pix = QPixmap(size, size)
    pix.fill(Qt.transparent)
    p = QPainter(pix)
    p.setRenderHint(QPainter.Antialiasing, True)
    p.setRenderHint(QPainter.TextAntialiasing, True)
    r = QRectF(size * 0.02, size * 0.02, size * 0.96, size * 0.96)
    radius = size * 0.22
    path = QPainterPath()
    path.addRoundedRect(r, radius, radius)
    g = QLinearGradient(0, r.top(), 0, r.bottom())
    g.setColorAt(0.0, QColor("#EC4A4A"))
    g.setColorAt(0.55, QColor("#E03A3A"))
    g.setColorAt(1.0, QColor("#C22B2B"))
    p.fillPath(path, g)
    if size >= 48:  # 小尺寸不画内描边，避免发糊
        p.setPen(QColor(255, 255, 255, 70))
        p.setBrush(Qt.NoBrush)
        inset = size * 0.075
        p.drawRoundedRect(r.adjusted(inset, inset, -inset, -inset),
                          radius * 0.72, radius * 0.72)
    f = QFont("Microsoft YaHei")
    f.setBold(True)
    f.setPixelSize(max(8, int(size * 0.58)))
    p.setFont(f)
    p.setPen(QColor("#FFFFFF"))
    p.drawText(pix.rect(), Qt.AlignCenter, "记")
    p.end()
    return pix


_ICON_CACHE = None


def make_icon():
    """应用图标（多尺寸，任务栏/托盘/窗口共用）。

    图标绘制要用字体渲染，7 个尺寸共约 0.11s；启动过程会调用 3 次以上，
    重复绘制是冷启动的一个明显热点。这里做进程内缓存（图标与数据目录无关，
    纯静态资源），只在第一次真正绘制。
    """
    global _ICON_CACHE
    if _ICON_CACHE is None:
        icon = QIcon()
        for s in (16, 24, 32, 48, 64, 128, 256):
            icon.addPixmap(_draw_app_icon(s))
        _ICON_CACHE = icon
    return _ICON_CACHE


def install_crash_guard():
    """全局异常兜底。

    打包后 console=False，任何未捕获异常都会让 PyQt 直接结束进程（用户看到
    “闪退”）。这里接管 sys.excepthook：写入错误日志并弹窗提示，程序继续运行。
    """
    log_path = os.path.join(WORK_DIR, "错误日志.txt")

    def hook(exc_type, exc, tb):
        text = "".join(traceback.format_exception(exc_type, exc, tb))
        try:
            with open(log_path, "a", encoding="utf-8") as f:
                f.write("[%s]\n%s\n" % (datetime.now().strftime("%Y-%m-%d %H:%M:%S"), text))
        except Exception:
            pass
        try:
            QMessageBox.warning(
                None, "操作未完成",
                "程序遇到一个问题，已阻止崩溃。\n\n%s: %s\n\n详细信息已写入：\n%s" %
                (getattr(exc_type, "__name__", "错误"), exc, log_path))
        except Exception:
            pass

    sys.excepthook = hook

def commit_vault(password=None, show_busy=False, clear_plaintext=False):
    """把工作目录的全部用户数据加密回写仓库。

    返回 (ok, message)。仅当仓库会话启用时才真正执行。
    clear_plaintext=True 仅在真正退出程序时使用：运行期间必须保留明文，
    否则主界面 MainWindow.load_data() 读不到刚还原的日记内容。
    """
    global VAULT_PWD
    if not (VAULT_AVAILABLE and VAULT_PATH):
        return (True, "未启用加密仓库")
    pwd = password or VAULT_PWD
    if not pwd:
        return (False, "缺少仓库解锁密码")
    busy = None
    try:
        if show_busy:
            try:
                busy = _busy_global("正在加密保存数据，请勿关闭程序…")
            except Exception:
                busy = None
        payload = vault.collect(WORK_DIR)
        vault.save(payload, pwd, VAULT_PATH)
        VAULT_PWD = pwd
        if clear_plaintext:
            vault.purge_plaintext(WORK_DIR)
        return (True, vault.info(VAULT_PATH))
    except Exception as e:
        return (False, str(e))
    finally:
        if busy is not None:
            try: busy.close()
            except Exception: pass


def rekey_vault(old_password, new_password, path=None):
    """账号登录密码变更后，用新密码重新加密加密仓库。

    仓库密钥由登录密码派生：只改 account.json 而不重写仓库会导致下次登录
    无法解锁。返回 (ok, message)；未启用加密仓库时直接视为成功。
    """
    global VAULT_PWD
    target = path or VAULT_PATH
    if not (VAULT_AVAILABLE and target and os.path.isfile(target)):
        return (True, "未启用加密仓库")
    payload = vault.verify_password(target, old_password)
    if payload is None:
        return (False, "当前加密仓库无法用旧密码解锁，密码未修改")
    # 把刚写入的新账号数据同步进仓库内嵌的 account.json，保证换设备也读到新哈希
    try:
        with open(ACCOUNT_FILE, "r", encoding="utf-8") as f:
            acc_text = f.read()
        files = payload.get("files")
        if not isinstance(files, dict):
            files = {}
            payload["files"] = files
        files["account.json"] = acc_text
    except Exception:
        pass
    try:
        vault.save(payload, new_password, target)
    except Exception as e:
        return (False, "加密仓库重新加密失败：%s" % e)
    try:
        if (VAULT_PATH and os.path.normcase(os.path.abspath(target))
                == os.path.normcase(os.path.abspath(VAULT_PATH))):
            VAULT_PWD = new_password
    except Exception:
        pass
    return (True, "")


def _busy_global(text):
    """全局版忙碌遮罩（供 main 阶段、MainWindow 之外使用）。"""
    dlg = QDialog(None)
    dlg.setWindowTitle("请稍候")
    dlg.setModal(True)
    dlg.setFixedWidth(380)
    v = QVBoxLayout(dlg)
    v.setContentsMargins(24, 20, 24, 18); v.setSpacing(12)
    lab = QLabel(text); lab.setWordWrap(True)
    v.addWidget(lab)
    bar = QProgressBar(); bar.setRange(0, 0); bar.setTextVisible(False)
    bar.setFixedHeight(10)
    v.addWidget(bar)
    dlg.show()
    QApplication.processEvents()
    return dlg


def setup_vault_session(password, account_username):
    """登录后：直接加载登录页已解锁/已选定的仓库，或引导创建/选择仓库。

    返回 True 表示仓库会话就绪；False 表示用户取消或失败（上层应退出）。
    """
    global VAULT_PATH, VAULT_PWD, PENDING_VAULT_PATH, PENDING_VAULT_PAYLOAD
    if not VAULT_AVAILABLE:
        QMessageBox.warning(None, "提示", "加密组件不可用，无法启用加密仓库。")
        return False

    # 登录页已完成解锁：默认加载该 .data（上次使用的仓库），还原后直接显示内容。
    pending = PENDING_VAULT_PATH
    if pending and os.path.isfile(pending) and vault.is_vault(pending):
        # 登录页解锁时已解密过则直接复用，避免重复 PBKDF2 + 整库解密
        payload = PENDING_VAULT_PAYLOAD
        PENDING_VAULT_PAYLOAD = None
        if payload is None:
            payload = vault.verify_password(pending, password)
        if payload is None:
            QMessageBox.warning(None, "解锁失败", "登录密码与所选仓库不匹配。")
            return False
        try:
            # 先清掉上次工作目录遗留的明文，保证显示的正是本仓库内容
            # （merge_legacy_data 若有合并会用当前密码写回仓库，无需再重复 commit）
            merge_legacy_data(payload, password, pending)
            vault.purge_plaintext(WORK_DIR)
            vault.restore(payload, WORK_DIR)
            VAULT_PATH, VAULT_PWD = pending, password
            PENDING_VAULT_PATH = None
            save_vault_config(pending)
            return True
        except Exception as e:
            QMessageBox.warning(None, "加载失败", "还原加密仓库失败：%s" % e)
            return False

    configured = load_vault_config()
    # 已有仓库：直接凭登录密码解锁（跨设备时由「加载其它仓库」入口改路径）
    if configured and vault.is_vault(configured):
        payload = vault.verify_password(configured, password)
        if payload is None:
            for _ in range(3):
                pwd, ok = PasswordDialog.ask(
                    None, "解锁加密仓库",
                    "仓库：%s\n请输入解锁密码（即登录密码）。" % os.path.basename(configured),
                    confirm=False, min_len=0, ok_text="解锁")
                if not ok:
                    break          # 取消直接结束，不再强制连弹 3 次
                payload = vault.verify_password(configured, pwd)
                if payload is not None:
                    password = pwd
                    break
            if payload is None:
                QMessageBox.warning(None, "解锁失败", "密码错误或仓库文件已损坏。")
                return False
        # 清空旧明文后还原，再从仓库内容重建运行时数据（主界面据此显示）
        # 仓库内容本身就来自 payload，无需再整库重加密+生成一份自动备份
        merge_legacy_data(payload, password, configured)
        vault.purge_plaintext(WORK_DIR)
        vault.restore(payload, WORK_DIR)
        VAULT_PATH, VAULT_PWD = configured, password
        save_vault_config(configured)
        return True

    # 首次使用 / 无可用仓库：引导选择存储位置并创建仓库
    box = QMessageBox(None)
    box.setWindowTitle("创建加密仓库")
    box.setText(
        "为保护隐私，本工具会把全部日记、文档、图片与上传文件\n"
        "加密保存在一个仓库文件中，解锁密码就是你的登录密码。\n\n"
        "首次使用需要选择仓库的存放位置（默认在当前程序目录）。")
    box.addButton("选择位置并创建", QMessageBox.AcceptRole)
    box.addButton("加载已有仓库…", QMessageBox.ActionRole)
    box.addButton("取消", QMessageBox.RejectRole)
    box.exec_()
    role = box.buttonRole(box.clickedButton())

    if role == QMessageBox.RejectRole:
        return False

    if role == QMessageBox.ActionRole:
        path, _ = QFileDialog.getOpenFileName(
            None, "选择加密仓库文件", app_dir(), "加密仓库 (*.data);;所有文件 (*)")
        if not path:
            return False
        payload = None
        for _ in range(3):
            pwd, ok = PasswordDialog.ask(
                None, "解锁加密仓库",
                "仓库：%s\n请输入账号密码解锁。" % os.path.basename(path),
                confirm=False, min_len=0, ok_text="解锁并加载")
            if not ok:
                break          # 取消直接退出，不再强制连弹 3 次
            payload = vault.verify_password(path, pwd)
            if payload is not None:
                password = pwd
                break
        if payload is None:
            QMessageBox.warning(None, "加载失败", "密码错误或文件不是有效的加密仓库。")
            return False
        merge_legacy_data(payload, password, path)
        vault.purge_plaintext(WORK_DIR)
        vault.restore(payload, WORK_DIR)
        VAULT_PATH, VAULT_PWD = path, password
        save_vault_config(path)
        QMessageBox.information(None, "完成", "已从加密仓库加载全部数据。")
        return True

    # 新建仓库：自定义对话框，同时选目录 + 设置文件名（默认目录一定存在，
    # Data 子目录由程序自动创建，不再让用户面对「路径不存在」报错）
    path, ok = VaultLocationDialog.ask(
        None, default_dir=app_dir(),
        default_name=vault.VAULT_BASENAME if VAULT_AVAILABLE else "%s.data" % APP_NAME,
        suffix=".data")
    if not ok or not path:
        return False
    if os.path.exists(path) and not QMessageBox.question(
            None, "覆盖确认", "该位置已存在仓库文件，覆盖会丢失其中数据。继续？",
            QMessageBox.Yes | QMessageBox.No, QMessageBox.No) == QMessageBox.Yes:
        return False
    os.makedirs(os.path.dirname(path), exist_ok=True)   # 程序自动创建 Data 目录
    busy = _busy_global("正在创建加密仓库…")
    try:
        # 收集现有明文数据（首次可能有旧数据），一并加密进仓库
        extra = {"account_name": account_username}
        payload = _merge_legacy_payload(vault.collect(WORK_DIR, extra=extra))
        vault.save(payload, password, path)
        VAULT_PATH, VAULT_PWD = path, password
        save_vault_config(path)
        vault.purge_plaintext(WORK_DIR)
        purge_legacy_plaintext()
    except Exception as e:
        busy.close()
        QMessageBox.warning(None, "创建失败", "加密仓库创建失败：%s" % e)
        return False
    busy.close()
    QMessageBox.information(
        None, "完成",
        "加密仓库已创建：\n%s\n\n以后所有数据都会加密保存在这一个文件里，\n"
        "解锁密码为你的登录密码。可把此文件复制到其它设备继续使用。" % path)
    return True


def main():
    # 旧版数据迁移 + eDiary 风格目录补齐（Data/Papers/Skins/Config.ini/Readme.txt）
    try:
        migrate_legacy_layout()
        ensure_install_layout()
    except Exception:
        pass
    # 安装器调用：只刷新桌面/开始菜单快捷方式后立即退出。
    # （安装包侧不直接用 NSIS CreateShortCut，本机环境下它写中文路径会乱码）
    if "--fix-shortcuts" in sys.argv:
        try:
            import shortcuts
            exe = sys.executable if getattr(sys, "frozen", False) else os.path.abspath(__file__)
            icon = os.path.join(os.path.dirname(exe), "app.ico")
            if not os.path.exists(icon):
                icon = exe
            shortcuts.ensure_shortcuts(APP_NAME, exe, icon)
        except Exception:
            pass
        return

    # 安装/卸载时注册或移除 .data 文件关联（图标 + 双击打开），立即返回
    if "--register-assoc" in sys.argv:
        if file_assoc:
            ok, err = file_assoc.register()
            sys.stdout.write("ASSOC_OK=%s %s\n" % (ok, err))
        return
    if "--unregister-assoc" in sys.argv:
        if file_assoc:
            file_assoc.unregister()
        return

    install_crash_guard()
    app = QApplication(sys.argv)
    # 双击 .data 打开时 Windows 把路径作为参数传入：识别它用于解锁登录
    opened_vault = file_assoc.vault_arg(sys.argv) if file_assoc else ""
    # 全界面统一：微软雅黑 12 号、中等字重（QSS 未覆盖的原生对话框也生效）
    apply_ui_font(app)
    # 全局样式表：让登录/解锁阶段的无父窗口弹窗也用统一小字号（提醒弹窗不再偏大）
    app.setStyleSheet(STYLE)
    # 关闭窗口不自动退出程序（由托盘控制真正退出）
    app.setQuitOnLastWindowClosed(False)

    # ---- 单实例检测 ----
    # 用锁文件记录活跃实例的 pid 与其专属动态管道名。
    # 动态管道名可彻底避开"进程被强杀后残留的幽灵管道"问题：
    # 旧管道名字与当前实例不同，不会误连；pid 检测能识别陈旧锁。
    old_pid, old_pipe = read_lock()
    if old_pid and old_pipe and pid_alive(old_pid) and int(old_pid) != os.getpid():
        # 存在活跃实例：连接它的管道，请它激活窗口，然后本进程退出
        sock = QLocalSocket()
        sock.connectToServer(old_pipe)
        if sock.waitForConnected(500):
            sock.write(b"SHOW")
            sock.flush()
            sock.waitForBytesWritten(300)
            sock.disconnectFromServer()
        sys.exit(0)

    # 无活跃实例（锁不存在 / 进程已死）——清理旧锁与旧管道，启动新实例
    if old_pipe:
        QLocalServer.removeServer(old_pipe)
    clear_lock()

    my_pid = os.getpid()
    my_pipe = "%s_%d" % (SERVER_NAME, my_pid)
    QLocalServer.removeServer(my_pipe)  # 清掉同名残留（极罕见）
    server = QLocalServer()
    if not server.listen(my_pipe):
        QLocalServer.removeServer(my_pipe)
        server.listen(my_pipe)
    write_lock(my_pid, my_pipe)  # 发布本实例为当前活跃实例

    # 只在确认本进程是唯一主实例后才清理上次遗留明文投影：若放在单实例检测
    # 之前，用户重复启动/双击 .lnk 时第二个进程会在退出前把主实例正在使用的
    # 工作目录（图片、日记明文）删掉，已粘贴的图片立刻变成“缺失图片”占位图。
    try:
        purge_plaintext_if_vault()
    except Exception:
        pass

    # ---- 登录门禁：登录成功才进入主界面 ----
    global PENDING_VAULT_PATH, PENDING_VAULT_PAYLOAD
    PENDING_VAULT_PATH = None
    PENDING_VAULT_PAYLOAD = None
    dlg = AuthDialog(load_account(), opened_vault=opened_vault)
    # 双击 .data 打开时确保文件关联已注册（红色图标 + 双击打开），静默失败不影响启动
    if file_assoc and opened_vault:
        file_assoc.register()
    if dlg.exec_() != QDialog.Accepted:
        # 用户取消/关闭登录框：清理单例状态后退出
        server.close()
        clear_lock()
        sys.exit(0)

    # ---- 加密仓库会话：选择/创建/解锁唯一数据文件，并还原到工作目录 ----
    if not setup_vault_session(dlg.authed_password or "", dlg.authed_user or ""):
        server.close()
        clear_lock()
        sys.exit(0)

    # 本次登录时间/设备名写入账号文件（随仓库持久保存，「我的信息」展示）
    record_login()

    w = MainWindow()
    w._server = server

    def on_new_connection():
        while server.hasPendingConnections():
            conn = server.nextPendingConnection()
            conn.waitForReadyRead(300)
            data = bytes(conn.readAll())
            conn.disconnectFromServer()
            if b"SHOW" in data:
                w.restore_from_tray()

    server.newConnection.connect(on_new_connection)
    w.show()
    sys.exit(app.exec_())


if __name__ == "__main__":
    main()
