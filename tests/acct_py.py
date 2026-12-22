import json, hashlib, secrets, sys, os
mode = sys.argv[1]
def norm(s):
    return " ".join((s or "").strip().lower().split())
def mk(user, pw, question, answer):
    ps, qs = secrets.token_hex(16), secrets.token_hex(16)
    return {"username": user.strip(), "pw_salt": ps,
            "pw_hash": hashlib.pbkdf2_hmac("sha256", pw.encode("utf-8"), bytes.fromhex(ps), 120000).hex(),
            "question": question.strip(), "qa_salt": qs,
            "qa_hash": hashlib.pbkdf2_hmac("sha256", norm(answer).encode("utf-8"), bytes.fromhex(qs), 120000).hex(),
            "createdAt": 1766000000000}
if mode == "make":
    acc = mk("老用户", "我的密码 Pass!2026", "我的小学", "  光明   小学 ")
    json.dump(acc, open("py_account.json", "w", encoding="utf-8"), ensure_ascii=False, indent=1)
    print("py account written")
elif mode == "verify":
    acc = json.load(open("cpp_account.json", encoding="utf-8"))
    okpw = hashlib.pbkdf2_hmac("sha256", "CppPass@456".encode(), bytes.fromhex(acc["pw_salt"]), 120000).hex() == acc["pw_hash"]
    okqa = hashlib.pbkdf2_hmac("sha256", norm("  测试  答案 ").encode(), bytes.fromhex(acc["qa_salt"]), 120000).hex() == acc["qa_hash"]
    print("python verify cpp account: pw=%s qa=%s" % (okpw, okqa))
    sys.exit(0 if (okpw and okqa) else 1)
