#!/usr/bin/env python3
# Inside the container: a pretend mail server, a pretend syslog, and a printer for what they were given.
#   post.py serve DIR    port 2525 without and 2526 with a login (user / pass word); each mail becomes a file
#   post.py show FILE... mails without what differs from run to run
import base64, email, email.policy, os, re, socket, sys, threading
def smtp(port, login, d):
    s = socket.create_server(("127.0.0.1", port))
    while True:
        c, _ = s.accept(); f = c.makefile("rwb"); who = "-"; env = []
        def say(t): f.write(t.encode() + b"\r\n"); f.flush()
        say("220 test"); 
        for l in f:
            l = l.decode().strip(); u = l.upper()
            if u.startswith("EHLO"): say("250-test\r\n250-AUTH PLAIN LOGIN\r\n250 8BITMIME" if login else "250-test\r\n250 8BITMIME")
            elif u.startswith("AUTH PLAIN"):
                t = l.split()[2] if len(l.split()) > 2 else (say("334 "), f.readline().decode().strip())[1]
                who = base64.b64decode(t).decode().split("\0", 1)[1]; say("235 ok" if who == "user\0pa\"s\\s" else "535 no")
            elif u.startswith("DATA"):
                say("354 go"); b = b""
                while (x := f.readline()) != b".\r\n": b += x[1:] if x.startswith(b".") else x
                n = len(os.listdir(d)); open(f"{d}/{n:02}", "wb").write(b); open(f"{d}/{n:02}.env", "w").write("\n".join(env + ["login " + who.replace("\0", " ")]) + "\n"); say("250 ok")
            elif u == "QUIT": say("221 bye"); break
            else: env += [re.sub(r"\s*(SIZE|BODY)=\S+", "", l).lower()] if u.startswith(("MAIL", "RCPT")) else []; say("250 ok")
        c.close()
def log(d):
    s = socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM); s.bind("/dev/log"); os.chmod("/dev/log", 0o666)
    while True:
        t = s.recv(65536).decode(); open(d + ".syslog", "a").write(re.sub(r"[A-Z][a-z]{2} [ \d]\d [\d:]{8} ", "", t).rstrip("\0\n") + "\n")
if sys.argv[1] == "serve":
    d = sys.argv[2]; os.makedirs(d, exist_ok=True)
    for a in [(smtp, 2525, False, d), (smtp, 2526, True, d), (log, d)]: threading.Thread(target=a[0], args=a[1:]).start()
else:
    def clean(t): return re.sub(r"process \d+", "process N", re.sub(r"\d{8}-\d{6} \w+|\d{4}-\d\d-\d\d [\d:]{8} \w+", "TIME", t))
    for n in sys.argv[2:]:
        m = email.message_from_bytes(open(n, "rb").read().split(b"\n", 1)[1] if open(n, "rb").read(5) == b"From " else open(n, "rb").read(), policy=email.policy.default)
        print("---", *(f"{k}: {m[k]}" for k in ("To", "From", "Subject")), "dated" if m["Date"] and m["Date"].datetime else "undated", sep="\n")
        for p in m.walk():
            if not p.is_multipart(): print("[part]", p.get_content_type()); print(clean(p.get_content()).replace("\r\n", "\n").rstrip("\n"))
