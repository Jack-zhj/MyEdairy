# -*- coding: utf-8 -*-
"""记事本 - 单文件加密仓库（Vault）

设计目标：
  * 用户全部数据（日记、文档、目录树、正文图片、上传原文件、账号、界面配置）
    只保存在**一个加密文件**里；文件名之外的信息（内容、条目名）对外不可见。
  * 加密密钥由用户设置的登录密码派生（PBKDF2-HMAC-SHA256，200000 次）。
  * 换设备时，把这一个文件拷过去，用「账号 + 密码」即可解锁还原全部数据。
  * 对外只体现「修改时间」和「体积」，不暴露内部条目。

文件格式（DEDV1）：
  MAGIC(6) = b"DEDV1\\0" + 盐(16) + 密文字段
  内容 = JSON(payload) 经 Fernet(AES128-CBC+HMAC) 加密，
  支持流式分段（与 diary_app 的 DED2 同源算法）。

模块无 Qt 依赖，便于独立测试与在冻结环境中使用。
"""
import os, json, time, struct, base64, secrets

try:
    from cryptography.fernet import Fernet
    from cryptography.hazmat.primitives import hashes
    from cryptography.hazmat.primitives.kdf.pbkdf2 import PBKDF2HMAC
    CRYPTO_OK = True
except Exception:
    CRYPTO_OK = False

MAGIC = b"DEDV1\0"
ITERATIONS = 200000
SEG = 1024 * 1024                  # 每段明文 1MB，控制内存峰值
# 借鉴 eDiary 的成熟目录结构：Data\我的记事本.data + Data\Backup\
VAULT_SUFFIX = ".data"             # 单一加密文件扩展名
VAULT_BASENAME = "我的记事本.data"
DATA_SUBDIR = "Data"
BACKUP_SUBDIR = "Backup"
BACKUP_KEEP = 8                    # 自动备份保留最近 8 份


def backup_dir(path):
    """仓库同级 Backup 目录路径。"""
    return os.path.join(os.path.dirname(os.path.abspath(path)), BACKUP_SUBDIR)


def list_backups(path):
    """列出自动备份（只体现时间与体积，不解密内容），按时间倒序。"""
    bd = backup_dir(path)
    result = []
    if not os.path.isdir(bd):
        return result
    for fn in sorted(os.listdir(bd), reverse=True):
        fp = os.path.join(bd, fn)
        if os.path.isfile(fp) and fn.lower().endswith(VAULT_SUFFIX):
            it = info(fp)
            it["name"] = fn
            result.append(it)
    return result


def _auto_backup(path):
    """覆盖前把旧仓库留一份到 Backup\，保留最近 BACKUP_KEEP 份。"""
    try:
        if not os.path.isfile(path):
            return
        bd = backup_dir(path)
        os.makedirs(bd, exist_ok=True)
        stamp = time.strftime("%Y%m%d_%H%M%S")
        stem = os.path.splitext(os.path.basename(path))[0]
        dst = os.path.join(bd, "%s_%s%s" % (stem, stamp, VAULT_SUFFIX))
        i = 1
        while os.path.exists(dst):
            dst = os.path.join(bd, "%s_%s_%d%s" % (stem, stamp, i, VAULT_SUFFIX))
            i += 1
        tmp = dst + ".tmp"
        with open(path, "rb") as src, open(tmp, "wb") as out:
            for chunk in iter(lambda: src.read(1 << 20), b""):
                out.write(chunk)
            out.flush(); os.fsync(out.fileno())
        os.replace(tmp, dst)
        backups = sorted(
            (os.path.join(bd, f) for f in os.listdir(bd)
             if f.lower().endswith(VAULT_SUFFIX)),
            key=lambda p: os.path.getmtime(p), reverse=True)
        for old in backups[BACKUP_KEEP:]:
            try: os.remove(old)
            except OSError: pass
    except Exception:
        pass                       # 备份失败不影响主仓库写入


# ---------------------------------------------------------------- 加密原语
def _derive_key(password, salt):
    kdf = PBKDF2HMAC(algorithm=hashes.SHA256(), length=32,
                    salt=salt, iterations=ITERATIONS)
    return base64.urlsafe_b64encode(kdf.derive((password or "").encode("utf-8")))


def is_vault(path):
    """快速判断是否为加密仓库文件（只读头部，不解密）。"""
    try:
        with open(path, "rb") as f:
            return f.read(len(MAGIC)) == MAGIC
    except OSError:
        return False


def info(path):
    """对外只体现修改时间与体积，不读取任何明文内容。"""
    st = os.stat(path)
    return {
        "path": os.path.abspath(path),
        "size": st.st_size,
        "size_text": _human(st.st_size),
        "mtime": st.st_mtime,
        "mtime_text": time.strftime("%Y-%m-%d %H:%M:%S", time.localtime(st.st_mtime)),
    }


def _human(n):
    for unit in ("B", "KB", "MB", "GB"):
        if n < 1024 or unit == "GB":
            return "%.0f %s" % (n, unit) if unit == "B" else "%.1f %s" % (n, unit)
        n /= 1024.0


# ---------------------------------------------------------------- 读 / 写
def save(payload, password, path, progress=None):
    """原子写入加密仓库。返回 (size, segments)。密码错误不会被校验（解密时才校验）。"""
    if not CRYPTO_OK:
        raise RuntimeError("加密组件不可用")
    salt = secrets.token_bytes(16)
    fer = Fernet(_derive_key(password, salt))
    raw = json.dumps(payload, ensure_ascii=False, separators=(",", ":")).encode("utf-8")
    os.makedirs(os.path.dirname(os.path.abspath(path)), exist_ok=True)
    _auto_backup(path)             # 覆盖前先留旧版本（eDiary 式 Backup）
    tmp = path + ".tmp"
    segs = 0
    try:
        with open(tmp, "wb") as f:
            f.write(MAGIC); f.write(salt)
            for i in range(0, len(raw), SEG):
                tok = fer.encrypt(raw[i:i + SEG])
                f.write(struct.pack(">I", len(tok)))
                f.write(tok)
                segs += 1
                if progress:
                    progress(min(1.0, min(i + SEG, len(raw)) / max(1, len(raw))))
            f.flush(); os.fsync(f.fileno())
        os.replace(tmp, path)
    except Exception:
        if os.path.exists(tmp):
            try: os.remove(tmp)
            except OSError: pass
        raise
    return os.path.getsize(path), segs


def load(path, password, progress=None):
    """解密仓库。密码错误/文件损坏时抛 ValueError（上层转成友好提示）。"""
    if not CRYPTO_OK:
        raise RuntimeError("加密组件不可用")
    with open(path, "rb") as f:
        head = f.read(len(MAGIC) + 16)
        if len(head) < len(MAGIC) + 16 or head[:len(MAGIC)] != MAGIC:
            raise ValueError("不是有效的记事本加密仓库文件")
        fer = Fernet(_derive_key(password, head[len(MAGIC):]))
        parts = []
        total = 0
        while True:
            lb = f.read(4)
            if not lb:
                break
            if len(lb) < 4:
                raise ValueError("仓库文件已损坏（分段长度不完整）")
            n = struct.unpack(">I", lb)[0]
            if n <= 0 or n > 64 * 1024 * 1024:
                raise ValueError("仓库文件已损坏（分段长度异常）")
            tok = f.read(n)
            if len(tok) != n:
                raise ValueError("仓库文件已损坏（分段数据不完整）")
            parts.append(fer.decrypt(tok))      # 密码错误在此抛 InvalidToken
            total += len(parts[-1])
            if progress:
                progress(min(1.0, f.tell() / max(1, os.path.getsize(path))))
    try:
        return json.loads(b"".join(parts).decode("utf-8"))
    except Exception as e:
        raise ValueError("仓库内容解析失败") from e


def verify_password(path, password):
    """用账号密码试解锁，成功返回 payload，失败返回 None（不抛异常）。"""
    try:
        return load(path, password)
    except Exception:
        return None


# ---------------------------------------------------------------- payload 结构
DATA_FILES = ("日记数据.json", "日记目录.json", "文档数据.json", "文档目录.json",
              "account.json", "界面配置.json")
DATA_DIRS = ("原文件", "图片")


def collect(workdir, extra=None):
    """把工作目录里的全部用户数据聚合成 payload（二进制用 base64 内嵌）。"""
    payload = {
        "app": "记事本",
        "format": "vault-1",
        "createdAt": int(time.time() * 1000),
        "updatedAt": int(time.time() * 1000),
        "files": {},
        "dirs": {},
    }
    for name in DATA_FILES:
        p = os.path.join(workdir, name)
        if os.path.isfile(p):
            try:
                with open(p, "r", encoding="utf-8") as f:
                    payload["files"][name] = f.read()
            except (OSError, UnicodeDecodeError):
                pass
    for d in DATA_DIRS:
        dp = os.path.join(workdir, d)
        entry = {}
        if os.path.isdir(dp):
            for fn in sorted(os.listdir(dp)):
                fp = os.path.join(dp, fn)
                if os.path.isfile(fp):
                    try:
                        with open(fp, "rb") as f:
                            entry[fn] = base64.b64encode(f.read()).decode("ascii")
                    except OSError:
                        pass
        payload["dirs"][d] = entry
    if extra:
        payload.update(extra)
    return payload


def restore(payload, workdir):
    """把 payload 还原到工作目录，供现有编辑/预览逻辑使用。返回还原文件数。"""
    os.makedirs(workdir, exist_ok=True)
    n = 0
    files = payload.get("files") or {}
    if isinstance(files, dict):
        for name, text in files.items():
            if os.path.basename(name) != name:
                continue
            try:
                tmp = os.path.join(workdir, name + ".tmp")
                with open(tmp, "w", encoding="utf-8") as f:
                    f.write(text if isinstance(text, str) else json.dumps(text, ensure_ascii=False))
                    f.flush(); os.fsync(f.fileno())
                os.replace(tmp, os.path.join(workdir, name))
                n += 1
            except OSError:
                pass
    dirs = payload.get("dirs") or {}
    if isinstance(dirs, dict):
        for d, entry in dirs.items():
            if d not in DATA_DIRS or not isinstance(entry, dict):
                continue
            dp = os.path.join(workdir, d)
            os.makedirs(dp, exist_ok=True)
            for fn, b64 in entry.items():
                if os.path.basename(fn) != fn:
                    continue
                try:
                    with open(os.path.join(dp, fn), "wb") as f:
                        f.write(base64.b64decode(b64))
                    n += 1
                except Exception:
                    pass
    return n


# 账号凭据单独列出：只含加盐哈希、不含明文密码或隐私内容，
# 必须常驻明文供下次登录门禁读取（登录在前，解锁仓库在后）。
CRED_FILES = ("account.json",)


def purge_plaintext(workdir):
    """解锁使用期间会短暂落地明文供现有代码读写；退出时清除，只留加密仓库。

    账号凭据 account.json 例外：它只存哈希，是登录门禁的前提，保留在原地。
    """
    removed = 0
    for name in DATA_FILES:
        if name in CRED_FILES:
            continue
        p = os.path.join(workdir, name)
        if os.path.isfile(p):
            try:
                os.remove(p); removed += 1
            except OSError:
                pass
    for d in DATA_DIRS:
        dp = os.path.join(workdir, d)
        if os.path.isdir(dp):
            for fn in os.listdir(dp):
                try:
                    os.remove(os.path.join(dp, fn)); removed += 1
                except OSError:
                    pass
    return removed
