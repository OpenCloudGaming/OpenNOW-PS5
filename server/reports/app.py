# SPDX-License-Identifier: GPL-3.0-or-later
"""OpenNOW PS5 problem reports.

Two listeners, standard library only:
  public  (REPORTS_PUBLIC_PORT, default 8710): POST /v1/reports, GET /v1/reports/<code>
  admin   (REPORTS_ADMIN_PORT,  default 8711): the list, one report, status changes

The public side is reached through nginx (TLS, rate limits, body size). The admin side is only
proxied on a tailnet-only host behind SSO; it is never routed from the public host.

No account, no IP address, no cookie: a report is a code (OPN-XXXXXX) and the SHA-256 of a
random secret the console keeps, so only that console can read the report's status back.
Reports are deleted after REPORTS_RETENTION_DAYS (default 30).
"""
from __future__ import annotations

import hashlib
import hmac
import html
import ipaddress
import json
import os
import re
import secrets
import sqlite3
import threading
import time
from http import HTTPStatus
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, urlencode, urlsplit

DB_PATH = os.environ.get("REPORTS_DB", "/data/reports.sqlite3")
PUBLIC_PORT = int(os.environ.get("REPORTS_PUBLIC_PORT", "8710"))
ADMIN_PORT = int(os.environ.get("REPORTS_ADMIN_PORT", "8711"))
BIND = os.environ.get("REPORTS_BIND", "127.0.0.1")
RETENTION_DAYS = int(os.environ.get("REPORTS_RETENTION_DAYS", "30"))
# Reports kept at most (oldest go first): bounds the disk a flood could fill.
MAX_REPORTS = int(os.environ.get("REPORTS_MAX", "20000"))

MAX_BODY = 600 * 1024
MAX_LOG = 256 * 1024
LOG_NAMES = ("media", "classic", "network")
KINDS = ("launch_failed", "stream_ended", "cleanup_failed", "other")
STATUSES = ("open", "needinfo", "fixed", "wontfix")
CODE_ALPHABET = "23456789ABCDEFGHJKMNPQRSTUVWXYZ"  # no 0/O, 1/I/L
CODE_RE = re.compile(r"^OPN-[%s]{6}$" % CODE_ALPHABET)
SECRET_RE = re.compile(r"^[0-9a-f]{64}$")
SHORT_FIELDS = {"app": 32, "firmware": 32, "loader": 48, "kind": 32, "engine": 16, "message": 600,
                "note": 600, "plan": 32, "provider": 64}
# NVIDIA's entitlement refusal (CloudMatch requestStatus 18): the account does not own that store
# version. Not an OpenNOW bug; 0.4.9+ no longer offers a report for it, older consoles still send one.
NOT_A_BUG_RE = re.compile(r"ENTITLEMENT_FAILURE|\bcode 18\b|refused this store version", re.IGNORECASE)
SETTING_FIELDS = {"width": int, "height": int, "fps": int, "bitrate_kbps": int, "codec": str,
                  "hdr": bool, "audio": str, "mode": str}

# Anything that looks like a credential is cut before it is stored, whatever the client did:
# credential headers (quoted keys too), bearer and token values, query strings, JWTs, UUIDs,
# long hex or base64url runs. Every pattern here runs in linear time on hostile input: the
# token shapes are judged per run of [A-Za-z0-9_.-] in Python, not by backtracking regexes.
HEADER = re.compile(r"(?i)\b(authorization|set-cookie|cookie)([\"']?)[ \t]*[:=][^\n]*")
VALUE = re.compile(r"(?i)\b(bearer|gfnjwt|token|secret|password|session[_-]?id)([\"'=: ]{1,8})[^\s\"',;]+")
QUERY = re.compile(r"\?[A-Za-z0-9_.\-]+=[^\s\"']*")
TOKEN = re.compile(r"[A-Za-z0-9_.\-]+")
UUID = re.compile(r"[0-9a-fA-F]{8}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{12}")
BASE64URL = re.compile(r"[A-Za-z0-9_\-]+")
HEX = re.compile(r"[0-9a-fA-F]+")
# IP addresses are cut too, public or private: IPv6 (bracketed or not), dotted IPv4, and IPv4 written
# with hyphens in a host name. src/report.cpp applies the same rules on the console.
# No IPv6 address starts with a dot or holds two in a row: "peer...2001:db8::1".
IPV6_RUN = re.compile(r"(\[?)(?!\.)((?:[0-9A-Fa-f:]|\.(?!\.))+)(\]?)")
LABEL_END = re.compile(r"(?<!\\)[A-Za-z0-9_\-]\.?\Z")
DOTTED_RUN = re.compile(r"[A-Za-z0-9.]+")
HYPHENATED_RUN = re.compile(r"[A-Za-z0-9\-]+")
# 0 to 255, plain or padded to three digits ("009").
OCTET = re.compile(r"[0-9]|[1-9][0-9]|[01][0-9][0-9]|2[0-4][0-9]|25[0-5]")


def _jwt(parts: list[str]) -> list[str]:
    """Replaces every JWT (eyJ header, then two dot-separated segments of 8+) inside a run's
    dot-separated parts, wherever it starts. One find per part: linear in the run."""
    out, i = [], 0
    while i < len(parts):
        start = parts[i].find("eyJ")
        if (start >= 0 and i + 2 < len(parts) and len(parts[i]) - start >= 11 and len(parts[i + 1]) >= 8
                and len(parts[i + 2]) >= 8 and BASE64URL.fullmatch(parts[i + 1]) and BASE64URL.fullmatch(parts[i + 2])):
            out.append(parts[i][:start] + "[jwt]")
            i += 3
            continue
        out.append(parts[i])
        i += 1
    return out


def _token(match: re.Match) -> str:
    run = match.group(0)
    parts = []
    for part in _jwt(run.split(".")):
        if "[jwt]" in part:
            parts.append(part)
            continue
        if len(part) >= 40 and BASE64URL.fullmatch(part):
            parts.append("[blob]")
            continue
        part = UUID.sub("[uuid]", part)
        parts.append("-".join("[hex]" if len(piece) >= 32 and HEX.fullmatch(piece) else piece for piece in part.split("-")))
    return ".".join(parts)


def _is_ipv6(text: str) -> bool:
    if len(text) > 45 or not text.strip(":"):  # a bare "::" names nobody
        return False
    try:
        ipaddress.IPv6Address(text)
    except ValueError:
        return False
    return True


def _ipv6(match: re.Match) -> str:
    """Cuts the IPv6 address in a run of hex digits, colons and dots; a time, a MAC or a fingerprint
    is not one. The run can also hold the end of a label ("addr:2001:...") and a port after the address."""
    opening, run, closing = match.groups()
    address = run.rstrip(".")
    if address.endswith(":") and not address.endswith("::"):  # punctuation: "2001:db8::1:49005: refused"
        address = address[:-1]
    first, last = address.find(":"), address.rfind(":")
    after = "" if closing else match.string[match.end():match.end() + 1]
    if first == last or (after.isascii() and after.isalnum()):
        return match.group(0)
    # With nine groups either end could go: the first when it ends a label (the run starts inside a word, but
    # not after an escaped "\\n"), else the last (a port). After "-", "_" or "." only a short group ends a
    # label: "peer_2:", but not "ip-2001:".
    before = match.string[max(0, match.start(2) - 2):match.start(2)]
    unlabelled, portless = (first + 1, len(address)), (0, last)
    label = LABEL_END.search(before) and (first < 4 or before[-1] not in "-_.")
    ends = (unlabelled, portless) if label else (portless, unlabelled)
    for start, end in ((0, len(address)), *ends, (first + 1, last)):
        if _is_ipv6(address[start:end]):
            if opening and closing and end - start == len(run):
                return "[ip]"
            return f"{opening}{run[:start]}[ip]{run[end:]}{closing}"
    return match.group(0)


def _ipv4(run: str, separator: str) -> str:
    """Cuts four numbers in a row (never three or five: versions, dates and timestamps stay). The first
    one may end a word: "a1-2-3-4.host", or an escaped "\\\\n1.2.3.4"."""
    parts = run.split(separator)

    def numbers(k: int) -> int:
        first = k
        while k < len(parts) and parts[k].isdigit():
            k += 1
        return k - first

    out, k = [], 0
    while k < len(parts):
        count = numbers(k)
        word = parts[k].rstrip("0123456789")
        if ((count or 1 + numbers(k + 1)) == 4 and OCTET.fullmatch(parts[k][len(word):])
                and all(OCTET.fullmatch(part) for part in parts[k + 1:k + 4])):
            out.append(word + "[ip]")
            k += 4
            continue
        out.extend(parts[k:k + max(count, 1)])
        k += max(count, 1)
    return separator.join(out)


def scrub(text: str) -> str:
    text = HEADER.sub(lambda m: f"{m.group(1)}{m.group(2)}: [redacted]", text)
    text = VALUE.sub(lambda m: f"{m.group(1)}{m.group(2)}[redacted]", text)
    text = QUERY.sub("?[query]", text)
    text = TOKEN.sub(_token, text)
    text = IPV6_RUN.sub(_ipv6, text)
    text = DOTTED_RUN.sub(lambda m: _ipv4(m.group(0), "."), text)
    return HYPHENATED_RUN.sub(lambda m: _ipv4(m.group(0), "-"), text)


def clean(text: str, limit: int) -> str:
    text = "".join(ch for ch in text if ch in "\n\t" or (ord(ch) >= 32 and ord(ch) != 127))
    text = scrub(text)  # before the cut, which could leave part of a value no pattern knows
    return text[-limit:] if limit >= MAX_LOG else text[:limit]


_db_lock = threading.Lock()
_db: sqlite3.Connection | None = None


def db() -> sqlite3.Connection:
    global _db
    if _db is None:
        _db = sqlite3.connect(DB_PATH, check_same_thread=False, isolation_level=None)
        _db.execute("PRAGMA journal_mode=WAL")
        _db.execute("""CREATE TABLE IF NOT EXISTS reports (
            code TEXT PRIMARY KEY, secret_hash TEXT NOT NULL, created INTEGER NOT NULL,
            updated INTEGER NOT NULL, status TEXT NOT NULL DEFAULT 'open', fixed_in TEXT NOT NULL DEFAULT '',
            reply TEXT NOT NULL DEFAULT '', app TEXT, firmware TEXT, loader TEXT, kind TEXT, engine TEXT,
            plan TEXT, message TEXT, note TEXT, settings TEXT, logs TEXT)""")
        _db.execute("CREATE INDEX IF NOT EXISTS reports_created ON reports(created)")
        # revision: +1 on every admin save, so two saves in the same second still differ.
        columns = {row[1] for row in _db.execute("PRAGMA table_info(reports)")}
        if "revision" not in columns:
            _db.execute("ALTER TABLE reports ADD COLUMN revision INTEGER NOT NULL DEFAULT 1")
        if "provider" not in columns:
            _db.execute("ALTER TABLE reports ADD COLUMN provider TEXT NOT NULL DEFAULT ''")
    return _db


def purge(now: int | None = None) -> int:
    now = int(now if now is not None else time.time())
    with _db_lock:
        c = db()
        removed = c.execute("DELETE FROM reports WHERE created < ?", (now - RETENTION_DAYS * 86400,)).rowcount
        over = c.execute("SELECT COUNT(*) FROM reports").fetchone()[0] - MAX_REPORTS
        if over > 0:
            removed += c.execute("DELETE FROM reports WHERE code IN (SELECT code FROM reports ORDER BY created LIMIT ?)",
                                 (over,)).rowcount
    return removed


def new_code() -> str:
    return "OPN-" + "".join(secrets.choice(CODE_ALPHABET) for _ in range(6))


def parse_report(payload: object) -> dict:
    """Validates a POST body; raises ValueError with a short reason."""
    if not isinstance(payload, dict):
        raise ValueError("body must be an object")
    secret = payload.get("secret")
    if not isinstance(secret, str) or not SECRET_RE.match(secret):
        raise ValueError("secret must be 64 lowercase hex characters")
    out: dict = {"secret_hash": hashlib.sha256(secret.encode()).hexdigest()}
    for name, limit in SHORT_FIELDS.items():
        value = payload.get(name, "")
        if not isinstance(value, str):
            raise ValueError(f"{name} must be a string")
        out[name] = clean(value, limit)
    if not out["app"]:
        raise ValueError("app is required")
    if out["kind"] not in KINDS:
        out["kind"] = "other"
    settings = payload.get("settings", {})
    if not isinstance(settings, dict):
        raise ValueError("settings must be an object")
    kept = {}
    for name, kind in SETTING_FIELDS.items():
        value = settings.get(name)
        if isinstance(value, kind) and not (kind is int and isinstance(value, bool)):
            kept[name] = clean(value, 32) if kind is str else value
    out["settings"] = json.dumps(kept, sort_keys=True)
    logs = payload.get("logs", {})
    if not isinstance(logs, dict):
        raise ValueError("logs must be an object")
    kept_logs = {}
    for name in LOG_NAMES:
        value = logs.get(name)
        if isinstance(value, str) and value:
            kept_logs[name] = clean(value, MAX_LOG)
    out["logs"] = json.dumps(kept_logs)
    return out


def not_a_bug(report: dict) -> bool:
    """A launch failure the player fixes on their side (refused with 422, never stored)."""
    return report["kind"] == "launch_failed" and bool(NOT_A_BUG_RE.search(report["message"]))


def store(report: dict, now: int | None = None) -> str:
    now = int(now if now is not None else time.time())
    with _db_lock:
        c = db()
        for _ in range(8):
            code = new_code()
            try:
                c.execute("""INSERT INTO reports (code, secret_hash, created, updated, app, firmware, loader, kind,
                    engine, plan, provider, message, note, settings, logs) VALUES (?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)""",
                          (code, report["secret_hash"], now, now, report["app"], report["firmware"], report["loader"],
                           report["kind"], report["engine"], report["plan"], report["provider"], report["message"],
                           report["note"], report["settings"], report["logs"]))
                return code
            except sqlite3.IntegrityError:
                continue
    raise RuntimeError("no free report code")


def status_for(code: str, secret: str) -> dict | None:
    if not CODE_RE.match(code) or not SECRET_RE.match(secret):
        return None
    with _db_lock:
        row = db().execute("SELECT secret_hash, status, fixed_in, reply, updated, revision FROM reports WHERE code=?",
                           (code,)).fetchone()
    if not row or not hmac.compare_digest(row[0], hashlib.sha256(secret.encode()).hexdigest()):
        return None
    return {"code": code, "status": row[1], "fixed_in": row[2], "reply": row[3], "updated": row[4], "revision": row[5]}


class Handler(BaseHTTPRequestHandler):
    server_version = "opennow-reports"
    sys_version = ""
    protocol_version = "HTTP/1.1"

    def log_message(self, *_args) -> None:  # no IPs, no paths in the logs
        pass

    def send(self, status: int, body: bytes, content_type: str = "application/json") -> None:
        self.send_response(status)
        self.send_header("Content-Type", content_type)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.send_header("X-Content-Type-Options", "nosniff")
        if content_type.startswith("text/html"):
            self.send_header("Content-Security-Policy", "default-src 'none'; style-src 'unsafe-inline'; form-action 'self'")
            self.send_header("X-Frame-Options", "DENY")
        self.end_headers()
        if self.command != "HEAD":
            self.wfile.write(body)

    def send_json(self, status: int, value: dict) -> None:
        self.send(status, json.dumps(value).encode())

    def read_body(self) -> bytes | None:
        try:
            length = int(self.headers.get("Content-Length", ""))
        except ValueError:
            self.send_json(HTTPStatus.LENGTH_REQUIRED, {"error": "length required"})
            return None
        if length < 0 or length > MAX_BODY:
            self.close_connection = True
            self.send_json(HTTPStatus.REQUEST_ENTITY_TOO_LARGE, {"error": "report too large"})
            return None
        return self.rfile.read(length)


class PublicHandler(Handler):
    def do_POST(self) -> None:
        if urlsplit(self.path).path != "/v1/reports":
            return self.send_json(HTTPStatus.NOT_FOUND, {"error": "not found"})
        body = self.read_body()
        if body is None:
            return
        try:
            report = parse_report(json.loads(body))
        except (ValueError, UnicodeDecodeError) as error:
            return self.send_json(HTTPStatus.BAD_REQUEST, {"error": str(error)[:120]})
        if not_a_bug(report):
            return self.send_json(HTTPStatus.UNPROCESSABLE_ENTITY,
                                  {"error": "not a bug: NVIDIA says this account does not own that store version"})
        self.send_json(HTTPStatus.CREATED, {"code": store(report)})

    def do_GET(self) -> None:
        path = urlsplit(self.path).path
        if path == "/v1/health":
            return self.send_json(HTTPStatus.OK, {"ok": True})
        match = re.fullmatch(r"/v1/reports/(OPN-[A-Z0-9]{6})", path)
        auth = self.headers.get("Authorization", "")
        if not match or not auth.startswith("Bearer "):
            return self.send_json(HTTPStatus.NOT_FOUND, {"error": "not found"})
        result = status_for(match.group(1), auth[7:].strip())
        if result is None:
            return self.send_json(HTTPStatus.NOT_FOUND, {"error": "not found"})
        self.send_json(HTTPStatus.OK, result)


# ---------------------------------------------------------------- admin (tailnet + SSO only)

CSRF = secrets.token_hex(16)
STYLE = """body{font:14px system-ui,sans-serif;margin:24px;background:#111;color:#ddd}a{color:#7cc4ff}
table{border-collapse:collapse;width:100%}td,th{padding:6px 8px;border-bottom:1px solid #333;text-align:left;vertical-align:top}
pre{background:#000;padding:12px;overflow:auto;max-height:70vh;white-space:pre-wrap;word-break:break-all}
.s-open{color:#ffb454}.s-fixed{color:#7fd962}.s-needinfo{color:#7cc4ff}.s-wontfix{color:#888}
form.inline{display:inline}input,select,textarea{background:#222;color:#ddd;border:1px solid #444;padding:4px}
.meta td:first-child{color:#888;width:160px}"""


def page(title: str, body: str) -> bytes:
    return (f"<!doctype html><meta charset=utf-8><title>{html.escape(title)}</title><style>{STYLE}</style>"
            f"<h1><a href='/'>OpenNOW reports</a></h1>{body}").encode()


def esc(value: object) -> str:
    return html.escape("" if value is None else str(value))


class AdminHandler(Handler):
    def authorized(self) -> bool:
        # Defence in depth: nginx sets this from the SSO check on every admin request. Without
        # it (a request that reached the port some other way) nothing is shown.
        if self.headers.get("X-TestVPS-SSO-User", "").strip():
            return True
        self.send(HTTPStatus.FORBIDDEN, page("Forbidden", "<p>Forbidden.</p>"), "text/html; charset=utf-8")
        return False

    def do_GET(self) -> None:
        if not self.authorized():
            return
        url = urlsplit(self.path)
        query = {k: v[0] for k, v in parse_qs(url.query).items()}
        if url.path == "/":
            return self.listing(query)
        match = re.fullmatch(r"/r/(OPN-[A-Z0-9]{6})", url.path)
        if match:
            return self.detail(match.group(1))
        self.send(HTTPStatus.NOT_FOUND, page("Not found", "<p>Not found.</p>"), "text/html; charset=utf-8")

    def listing(self, query: dict) -> None:
        where, args = [], []
        for name in ("status", "kind", "app", "firmware", "engine"):
            if query.get(name):
                where.append(f"{name}=?")
                args.append(query[name])
        sql = "SELECT code, created, status, app, firmware, kind, engine, message, note FROM reports"
        if where:
            sql += " WHERE " + " AND ".join(where)
        sql += " ORDER BY created DESC LIMIT 500"
        with _db_lock:
            rows = db().execute(sql, args).fetchall()
            counts = db().execute("SELECT status, COUNT(*) FROM reports GROUP BY status").fetchall()

        def link(name: str, value: str) -> str:
            return f"<a href='/?{urlencode({**query, name: value})}'>{esc(value)}</a>"

        head = " · ".join(f"<a href='/?status={s}' class='s-{s}'>{s} {n}</a>" for s, n in counts)
        if query:
            head += " · <a href='/'>clear filters</a>"
        lines = "".join(
            f"<tr><td><a href='/r/{esc(r[0])}'>{esc(r[0])}</a></td>"
            f"<td>{time.strftime('%Y-%m-%d %H:%M', time.gmtime(r[1]))}</td>"
            f"<td class='s-{esc(r[2])}'>{link('status', r[2])}</td><td>{link('app', r[3])}</td>"
            f"<td>{link('firmware', r[4])}</td><td>{link('kind', r[5])}</td><td>{link('engine', r[6])}</td>"
            f"<td>{esc(r[7])}{'<br><i>' + esc(r[8]) + '</i>' if r[8] else ''}</td></tr>" for r in rows)
        body = (f"<p>{head}</p><table><tr><th>Code</th><th>UTC</th><th>Status</th><th>App</th><th>Firmware</th>"
                f"<th>Kind</th><th>Engine</th><th>Message</th></tr>{lines}</table>")
        self.send(HTTPStatus.OK, page("OpenNOW reports", body), "text/html; charset=utf-8")

    def detail(self, code: str) -> None:
        with _db_lock:
            row = db().execute("""SELECT code, created, updated, status, fixed_in, reply, app, firmware, loader, kind,
                engine, plan, provider, message, note, settings, logs FROM reports WHERE code=?""", (code,)).fetchone()
        if not row:
            return self.send(HTTPStatus.NOT_FOUND, page("Not found", "<p>Unknown or expired report.</p>"),
                             "text/html; charset=utf-8")
        (code, created, updated, status, fixed_in, reply, app, firmware, loader, kind, engine, plan, provider, message,
         note, settings, logs) = row
        meta = [("Received", time.strftime("%Y-%m-%d %H:%M UTC", time.gmtime(created))), ("App", app),
                ("Firmware", firmware), ("Loader", loader), ("Plan", plan), ("Provider", provider), ("Kind", kind),
                ("Engine", engine), ("Settings", settings), ("Message", message), ("Player note", note)]
        options = "".join(f"<option{' selected' if s == status else ''}>{s}</option>" for s in STATUSES)
        form = (f"<form method=post action='/r/{esc(code)}'><input type=hidden name=csrf value='{CSRF}'>"
                f"<p>Status <select name=status>{options}</select> Fixed in <input name=fixed_in size=10 "
                f"value='{esc(fixed_in)}' placeholder='0.4.6'></p><p>Reply shown on the console (one line, 200 chars)<br>"
                f"<input name=reply size=100 maxlength=200 value='{esc(reply)}'></p><p><button>Save</button></p></form>")
        sections = "".join(f"<h3>{esc(name)}.log</h3><pre>{esc(text)}</pre>" for name, text in json.loads(logs).items())
        table = "".join(f"<tr><td>{esc(k)}</td><td>{esc(v)}</td></tr>" for k, v in meta)
        body = f"<h2>{esc(code)} <span class='s-{esc(status)}'>{esc(status)}</span></h2><table class=meta>{table}</table>{form}{sections}"
        self.send(HTTPStatus.OK, page(code, body), "text/html; charset=utf-8")

    def do_POST(self) -> None:
        if not self.authorized():
            return
        match = re.fullmatch(r"/r/(OPN-[A-Z0-9]{6})", urlsplit(self.path).path)
        body = self.read_body()
        if body is None:
            return
        form = {k: v[0] for k, v in parse_qs(body.decode("utf-8", "replace")).items()}
        if not match or not hmac.compare_digest(form.get("csrf", ""), CSRF) or form.get("status") not in STATUSES:
            return self.send(HTTPStatus.BAD_REQUEST, page("Rejected", "<p>Rejected.</p>"), "text/html; charset=utf-8")
        fixed_in = re.sub(r"[^0-9A-Za-z.\-]", "", form.get("fixed_in", ""))[:16]
        reply = clean(form.get("reply", "").replace("\n", " "), 200)
        with _db_lock:
            db().execute("UPDATE reports SET status=?, fixed_in=?, reply=?, updated=?, revision=revision+1 WHERE code=?",
                         (form["status"], fixed_in, reply, int(time.time()), match.group(1)))
        self.send_response(HTTPStatus.SEE_OTHER)
        self.send_header("Location", f"/r/{match.group(1)}")
        self.send_header("Content-Length", "0")
        self.end_headers()


def serve() -> None:
    db()
    purge()
    servers = [ThreadingHTTPServer((BIND, PUBLIC_PORT), PublicHandler),
               ThreadingHTTPServer((BIND, ADMIN_PORT), AdminHandler)]
    for server in servers:
        server.daemon_threads = True
        threading.Thread(target=server.serve_forever, daemon=True).start()
    while True:
        time.sleep(3600)
        purge()


if __name__ == "__main__":
    serve()
