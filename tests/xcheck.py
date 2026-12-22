# -*- coding: utf-8 -*-
# Python 侧手工构造 DEDV1（Fernet = AES-128-CBC + HMAC-SHA256），与 C++ 交叉验证
import base64, hashlib, hmac, json, os, struct, subprocess, sys, tempfile

PW = "交叉验证pw"
SALT = bytes(range(16))
KEY = hashlib.pbkdf2_hmac("sha256", PW.encode("utf-8"), SALT, 200000, 32)
SIGN, ENC = KEY[:16], KEY[16:]

def aes_cbc_enc(plain, iv):
    p = subprocess.run(["openssl","enc","-aes-128-cbc","-K",ENC.hex(),"-iv",iv.hex(),"-nosalt"],
                       input=plain, capture_output=True, check=True)
    return p.stdout

def aes_cbc_dec(ct, iv):
    p = subprocess.run(["openssl","enc","-d","-aes-128-cbc","-K",ENC.hex(),"-iv",iv.hex(),"-nosalt"],
                       input=ct, capture_output=True, check=True)
    return p.stdout

def make_token(plain):
    import time
    iv = os.urandom(16)
    body = b"\x80" + struct.pack(">Q", int(time.time())) + iv + aes_cbc_enc(plain, iv)
    mac = hmac.new(SIGN, body, hashlib.sha256).digest()
    return base64.urlsafe_b64encode(body + mac)

def parse_token(tok):
    raw = base64.urlsafe_b64decode(tok)
    assert raw[0] == 0x80
    body, mac = raw[:-32], raw[-32:]
    assert hmac.compare_digest(hmac.new(SIGN, body, hashlib.sha256).digest(), mac), "HMAC mismatch"
    iv, ct = body[9:25], body[25:]
    return aes_cbc_dec(ct, iv)

out_dir = sys.argv[1]
# 1) Python -> DEDV1 文件（分段）
payload = {"app":"记事本","format":"vault-1",
           "files":{"日记目录.json": json.dumps({"root":"r1","nodes":{"r1":{"id":"r1","name":"根目录","kind":"folder","parent":None,"data":{},"createdAt":1,"updatedAt":1}}}),
                    "账号.json":"中文校验"},
           "text":"A"*700000}
raw = json.dumps(payload, ensure_ascii=False, separators=(",", ":")).encode("utf-8")
with open(os.path.join(out_dir, "from_py.data"), "wb") as f:
    f.write(b"DEDV1\0" + SALT)
    for i in range(0, len(raw), 1024*1024):
        tok = make_token(raw[i:i+1024*1024])
        f.write(struct.pack(">I", len(tok)) + tok)
print("py->dedv1 written", len(raw))

# 2) C++ 写出的 from_cpp.data -> Python 解密
with open(os.path.join(out_dir, "from_cpp.data"), "rb") as f:
    assert f.read(6) == b"DEDV1\0"
    salt = f.read(16)
    KEY = hashlib.pbkdf2_hmac("sha256", PW.encode("utf-8"), salt, 200000, 32)
    SIGN, ENC = KEY[:16], KEY[16:]
    parts = []
    while True:
        lb = f.read(4)
        if not lb: break
        n = struct.unpack(">I", lb)[0]
        parts.append(parse_token(f.read(n)))
obj = json.loads(b"".join(parts).decode("utf-8"))
assert obj["python_check"] == "你好，C++", obj
print("cpp->dedv1 verified OK:", obj["python_check"])
