# -*- coding: utf-8 -*-
"""升级场景端到端测试（Python 侧）：
  make   <dir> <password>  : 构造 Python 版风格的 DEDV1 仓库（多分段 + z1 压缩正文 + 图片 + 原文件 + 账号 + 界面配置）
  verify <dir> <password>  : C++ 版退出保存后，用 Python 侧格式/账号算法回读校验
"""
import base64, hashlib, hmac, json, os, re, secrets, struct, subprocess, sys, time, zlib

BASE = os.path.abspath(sys.argv[2]) if len(sys.argv) > 2 else "."
PW = sys.argv[3] if len(sys.argv) > 3 else "UpgradeTest#2026"
MAGIC = b"DEDV1\x00"
SEG = 1024 * 1024

# ---------------------------------------------------------------- Fernet (openssl CLI)
def derive_key(password, salt):
    return hashlib.pbkdf2_hmac("sha256", password.encode("utf-8"), salt, 200000, 32)

def aes_cbc_enc(plain, iv, enc_key):
    p = subprocess.run(["openssl", "enc", "-aes-128-cbc", "-K", enc_key.hex(), "-iv", iv.hex(), "-nosalt"],
                       input=plain, capture_output=True, check=True)
    return p.stdout

def aes_cbc_dec(ct, iv, enc_key):
    p = subprocess.run(["openssl", "enc", "-d", "-aes-128-cbc", "-K", enc_key.hex(), "-iv", iv.hex(), "-nosalt"],
                       input=ct, capture_output=True, check=True)
    return p.stdout

def make_token(plain, sign_key, enc_key):
    iv = os.urandom(16)
    body = b"\x80" + struct.pack(">Q", int(time.time())) + iv + aes_cbc_enc(plain, iv, enc_key)
    mac = hmac.new(sign_key, body, hashlib.sha256).digest()
    return base64.urlsafe_b64encode(body + mac)

def parse_token(tok, sign_key, enc_key):
    raw = base64.urlsafe_b64decode(tok)
    assert raw[0] == 0x80, "bad token version"
    body, mac = raw[:-32], raw[-32:]
    assert hmac.compare_digest(hmac.new(sign_key, body, hashlib.sha256).digest(), mac), "HMAC mismatch"
    iv, ct = body[9:25], body[25:]
    return aes_cbc_dec(ct, iv, enc_key)

def vault_write(payload, password, path):
    salt = secrets.token_bytes(16)
    key = derive_key(password, salt)
    sign_key, enc_key = key[:16], key[16:]
    raw = json.dumps(payload, ensure_ascii=False, separators=(",", ":")).encode("utf-8")
    os.makedirs(os.path.dirname(path), exist_ok=True)
    segs = 0
    with open(path, "wb") as f:
        f.write(MAGIC + salt)
        for i in range(0, len(raw), SEG):
            tok = make_token(raw[i:i + SEG], sign_key, enc_key)
            f.write(struct.pack(">I", len(tok)))
            f.write(tok)
            segs += 1
    return len(raw), segs

def vault_read(path, password):
    with open(path, "rb") as f:
        head = f.read(22)
        assert head[:6] == MAGIC, "bad magic"
        salt = head[6:]
        key = derive_key(password, salt)
        sign_key, enc_key = key[:16], key[16:]
        parts = []
        while True:
            lb = f.read(4)
            if not lb:
                break
            assert len(lb) == 4, "truncated seg len"
            n = struct.unpack(">I", lb)[0]
            tok = f.read(n)
            assert len(tok) == n, "truncated seg"
            parts.append(parse_token(tok, sign_key, enc_key))
        return json.loads(b"".join(parts).decode("utf-8")), len(parts)

# ---------------------------------------------------------------- helpers
def norm(s):
    return " ".join((s or "").strip().lower().split())

def mk_account(user, pw, question, answer):
    ps, qs = secrets.token_hex(16), secrets.token_hex(16)
    return {"username": user.strip(), "pw_salt": ps,
            "pw_hash": hashlib.pbkdf2_hmac("sha256", pw.encode("utf-8"), bytes.fromhex(ps), 120000).hex(),
            "question": question.strip(), "qa_salt": qs,
            "qa_hash": hashlib.pbkdf2_hmac("sha256", norm(answer).encode("utf-8"), bytes.fromhex(qs), 120000).hex(),
            "createdAt": 1766000000000}

def verify_account(acc, pw):
    return hashlib.pbkdf2_hmac("sha256", pw.encode("utf-8"), bytes.fromhex(acc["pw_salt"]), 120000).hex() == acc["pw_hash"]

def make_png(w, h, rgb=(49, 106, 197)):
    def chunk(tag, data):
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data) & 0xffffffff)
    raw = b"".join(b"\x00" + bytes(rgb) * w for _ in range(h))
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress(raw, 6)) + chunk(b"IEND", b""))

def pack_html(html):
    if len(html) < 64 * 1024:
        return html
    return "z1:" + base64.b64encode(zlib.compress(html.encode("utf-8"), 6)).decode("ascii")

def unpack_html(v):
    if isinstance(v, str) and v.startswith("z1:"):
        return zlib.decompress(base64.b64decode(v[3:])).decode("utf-8")
    return v or ""

def node(nid, name, kind, parent, data, ts=1766000000000):
    return {"id": nid, "name": name, "kind": kind, "parent": parent, "data": data,
            "createdAt": ts, "updatedAt": ts}

def tree(root_id, nodes):
    return json.dumps({"root": root_id, "nodes": {n["id"]: n for n in nodes}}, ensure_ascii=False, indent=1)

# ---------------------------------------------------------------- make
def do_make():
    app_dir = BASE
    data_dir = os.path.join(app_dir, "Data")
    work_dir = os.path.join(app_dir, "Work")
    os.makedirs(data_dir, exist_ok=True)
    os.makedirs(work_dir, exist_ok=True)
    for fn in os.listdir(work_dir):
        p = os.path.join(work_dir, fn)
        if os.path.isfile(p):
            os.remove(p)

    account = mk_account("lanzj", PW, "我的小学", "光明小学")
    account_text = json.dumps(account, ensure_ascii=False, indent=2)

    # z1 压缩的富文本（模拟从 Word 导入的超长 HTML，带 Qt 冗余样式）
    paras = []
    for i in range(1800):
        paras.append(
            '<p style="margin-top:12px;margin-bottom:12px;margin-left:6px;-qt-block-indent:2;">'
            '<span style="font-family:\'Microsoft YaHei\';font-size:15px;color:#1b3a52;">'
            '升级验证长文第 %04d 段：这是一段从旧版记事本加密仓库中还原的富文本内容，包含中文标点、English words 与数字 %d。'
            '</span></p>' % (i, i * 7))
    long_html = ('<!DOCTYPE HTML PUBLIC "-//W3C//DTD HTML 4.0//EN" "http://www.w3.org/TR/REC-html40/strict.dtd">'
                 '<html><head><meta name="qrichtext" content="1" /></head>'
                 '<body style="font-family:\'Microsoft YaHei\'; font-size:15px; font-weight:500;">'
                 + "".join(paras) + '</body></html>')
    packed_long = pack_html(long_html)
    assert packed_long.startswith("z1:")

    diary_nodes = [
        node("r_diary", "根目录", "folder", None, {}),
        node("f_2025", "2025年", "folder", "r_diary", {}),
        node("d_20251219", "2025-12-19", "diary", "f_2025", {
            "title": "旧版最后一天", "mood": "平静", "tags": "迁移,验证",
            "content": "旧版最后一天\n这是 Python 版写入仓库的内容。",
            "content_html": "<h2>旧版最后一天</h2><p>这是 <b>Python 版</b> 写入仓库的内容。</p>",
            "updatedAt": 1766120000000}),
        node("d_20251220", "2025-12-20", "diary", "f_2025", {
            "title": "升级验证日记", "mood": "开心", "tags": "升级,C++",
            "content": "升级验证正文：C++ 版应能直接读取旧仓库。\n第二行内容。",
            "content_html": "<h2>升级验证日记</h2><p>升级验证正文：<b>C++ 版</b>应能直接读取旧仓库。</p>"
                            "<p>第二行内容。</p><p><img src=\"图片/upg_pic.png\" width=\"120\" height=\"80\" /></p>",
            "updatedAt": 1766150000000}),
        node("d_20251221", "2025-12-21", "diary", "f_2025", {
            "title": "长文日记", "mood": "专注", "tags": "长文",
            "content": "长文日记正文",
            "content_html": packed_long,
            "updatedAt": 1766170000000}),
    ]
    diary_tree = tree("r_diary", diary_nodes)

    # 超大附件说明文档（明文 ~2.2MB UTF-8），让整库 JSON 超过 3 个 1MB 分段，与真实 5MB 仓库同量级
    big_parts = []
    bytes_acc = 0
    i = 0
    while bytes_acc < 3_050_000:
        line = "附件说明第%06d条：旧版仓库里保存的资料条目，用于验证多段加密与大数据量还原不丢内容。\n" % i
        big_parts.append(line)
        bytes_acc += len(line.encode("utf-8"))
        i += 1
    big_plain = "".join(big_parts)
    big_html = "<h1>超大附件说明</h1><p>共 %d 条</p><pre>%s</pre>" % (i, big_plain[:200000])

    doc_nodes = [
        node("r_doc", "根目录", "folder", None, {}),
        node("f_work", "工作资料", "folder", "r_doc", {}),
        node("doc_md", "迁移清单", "doc", "f_work", {
            "title": "迁移清单", "md": True, "ext": ".md",
            "content": "# 迁移清单\n\n- [x] 仓库可解密\n- [x] 日记可显示\n- [ ] 编辑后回写\n"}),
        node("doc_rich", "会议纪要", "doc", "f_work", {
            "title": "会议纪要",
            "content": "会议纪要正文",
            "content_html": "<h1>会议纪要</h1><p>讨论了 <b>仓库兼容</b> 与导出格式。</p>"
                            "<table border=\"1\" cellspacing=\"0\" cellpadding=\"4\"><tr><th>事项</th><th>负责人</th></tr>"
                            "<tr><td>加密仓库</td><td>我</td></tr></table>"
                            "<p><img src=\"图片/upg_pic.png\" width=\"120\" height=\"80\" /></p>"}),
        node("doc_big", "超大附件说明", "doc", "f_work", {
            "title": "超大附件说明", "content": big_plain, "content_html": big_html}),
    ]
    doc_tree = tree("r_doc", doc_nodes)

    ui_cfg = json.dumps({"theme": "bamboo", "font_family": "等线", "font_size": 17}, ensure_ascii=False, indent=2)
    image_bytes = make_png(120, 80)
    orig_bytes = "旧版原文件：升级后应保留在仓库的 原文件 目录中。\n".encode("utf-8")

    payload = {
        "app": "记事本", "format": "vault-1",
        "createdAt": 1766000000000, "updatedAt": 1766180000000,
        "account_name": "lanzj",
        "files": {
            "日记目录.json": diary_tree,
            "文档目录.json": doc_tree,
            "界面配置.json": ui_cfg,
            "account.json": account_text,
        },
        "dirs": {
            "图片": {"upg_pic.png": base64.b64encode(image_bytes).decode("ascii")},
            "原文件": {"升级说明.txt": base64.b64encode(orig_bytes).decode("ascii")},
        },
    }
    vault_path = os.path.join(data_dir, "我的记事本.data")
    raw_len, segs = vault_write(payload, PW, vault_path)

    # eDiary 风格 Config.ini（CRLF，与真实文件一致）
    ini = "[Vault]\r\npath = %s\r\nlast_user = lanzj\r\n\r\n" % vault_path
    with open(os.path.join(app_dir, "Config.ini"), "wb") as f:
        f.write(ini.encode("utf-8"))

    # 额外信息供测试读取
    meta = {"raw_len": raw_len, "segments": segs, "vault_size": os.path.getsize(vault_path),
            "image_size": len(image_bytes), "orig_size": len(orig_bytes), "big_count": i,
            "vault_path": vault_path}
    with open(os.path.join(app_dir, "expected.json"), "w", encoding="utf-8") as f:
        json.dump(meta, f, ensure_ascii=False, indent=2)
    print("UPGRADE MAKE OK raw=%d segments=%d vault=%d bytes image=%d orig=%d big=%d" %
          (raw_len, segs, meta["vault_size"], len(image_bytes), len(orig_bytes), i))
    return 0

# ---------------------------------------------------------------- verify
def do_verify():
    app_dir = BASE
    vault_path = os.path.join(app_dir, "Data", "我的记事本.data")
    expected = json.load(open(os.path.join(app_dir, "expected.json"), encoding="utf-8"))
    work_dir = os.path.join(app_dir, "Work")

    def check(cond, msg):
        if not cond:
            raise SystemExit("VERIFY FAIL: " + msg)
        print("ok:", msg)

    payload, segs = vault_read(vault_path, PW)
    check(payload.get("format") == "vault-1", "C++ 写出的仓库仍是 vault-1")
    files = payload.get("files") or {}
    for name in ("日记目录.json", "文档目录.json", "界面配置.json", "account.json"):
        check(isinstance(files.get(name), str) and len(files[name]) > 0, "仓库包含 " + name)

    acc = json.loads(files["account.json"])
    check(acc.get("username") == "lanzj", "仓库内账号仍为 lanzj")
    check(verify_account(acc, PW), "Python 算法可验证 C++ 保留的账号密码哈希")
    check(acc.get("question") == "我的小学", "密保问题保留")

    cfg = json.loads(files["界面配置.json"])
    check(cfg.get("theme") == "bamboo", "主题 bamboo 保持不变")
    check(cfg.get("font_family") == "等线", "未知字段 font_family 合并写入时保留")
    check(cfg.get("font_size") == 14, "旧 font_size 17 迁移为 14")

    dtree = json.loads(files["日记目录.json"])
    nodes = dtree.get("nodes") or {}
    d = nodes.get("d_20251220")
    check(d is not None, "日记节点 d_20251220 仍存在")
    html = unpack_html(d["data"].get("content_html", ""))
    check("升级验证正文" in html, "日记富文本保留原内容")
    check("【C++升级后新增】" in html, "C++ 编辑追加内容已写入 content_html")
    check("【C++升级后新增】" in (d["data"].get("content") or ""), "C++ 编辑追加内容已写入纯文本 content")

    dlong = nodes.get("d_20251221")
    check(dlong is not None and len(unpack_html(dlong["data"].get("content_html", ""))) > 100000,
          "超长压缩日记正文可解压且完整")
    check(unpack_html(dlong["data"].get("content_html", "")).count("升级验证长文第") == 1800,
          "超长日记 1800 段全部保留")

    dtoc = json.loads(files["文档目录.json"])
    check("doc_big" in (dtoc.get("nodes") or {}), "超大附件文档保留")
    check(len(nodes) == 5, "日记树节点数量未丢失（5）")

    dirs = payload.get("dirs") or {}
    img64 = (dirs.get("图片") or {}).get("upg_pic.png")
    check(img64 and len(base64.b64decode(img64)) == expected["image_size"], "图片 upg_pic.png 字节完整")
    orig64 = (dirs.get("原文件") or {}).get("升级说明.txt")
    check(orig64 and len(base64.b64decode(orig64)) == expected["orig_size"], "原文件 升级说明.txt 字节完整")

    # 工作目录退出后应已清理明文（账号除外）
    check(os.path.isfile(os.path.join(work_dir, "account.json")), "退出后 account.json 保留")
    for name in ("日记目录.json", "文档目录.json", "界面配置.json", "日记数据.json", "文档数据.json"):
        check(not os.path.exists(os.path.join(work_dir, name)), "退出后明文已清理：" + name)
    imgs = os.path.join(work_dir, "图片")
    check((not os.path.isdir(imgs)) or not os.listdir(imgs), "退出后 图片 目录明文已清理")

    print("=== UPGRADE PY VERIFY PASSED === segments=%d vault=%d" % (segs, os.path.getsize(vault_path)))
    return 0

if __name__ == "__main__":
    mode = sys.argv[1]
    if mode == "make":
        sys.exit(do_make())
    if mode == "verify":
        sys.exit(do_verify())
    raise SystemExit("usage: upgrade_py.py make|verify <dir> [password]")
