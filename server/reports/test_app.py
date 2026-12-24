# SPDX-License-Identifier: GPL-3.0-or-later
"""Run: python3 -I server/reports/test_app.py"""
import http.client
import json
import os
import sys
import tempfile
import threading
import time
import unittest
from unittest import mock
from http.server import ThreadingHTTPServer

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
os.environ["REPORTS_DB"] = os.path.join(tempfile.mkdtemp(), "reports.sqlite3")
import app  # noqa: E402

SECRET = "ab" * 32


def body(**extra):
    value = {"secret": SECRET, "app": "00.004.006", "firmware": "13.60", "kind": "launch_failed", "engine": "Auto",
             "message": "Classic stream: no picture within 20 s of PLAY",
             "settings": {"width": 3840, "height": 2160, "fps": 60, "hdr": True, "codec": "hevc", "bogus": "x"},
             "logs": {"classic": "CLASSIC-PROBE stream decoder started\n", "other": "dropped"}}
    value.update(extra)
    return value


class Server:
    def __init__(self, handler, default_headers=None):
        self.httpd = ThreadingHTTPServer(("127.0.0.1", 0), handler)
        self.default_headers = default_headers or {}
        threading.Thread(target=self.httpd.serve_forever, daemon=True).start()

    def request(self, method, path, payload=None, headers=None):
        headers = {**self.default_headers, **(headers or {})}
        c = http.client.HTTPConnection("127.0.0.1", self.httpd.server_address[1], timeout=5)
        data = payload if isinstance(payload, (bytes, type(None))) else json.dumps(payload).encode()
        c.request(method, path, data, headers or {})
        r = c.getresponse()
        return r.status, r.read()


class ReportTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.public = Server(app.PublicHandler)
        cls.admin = Server(app.AdminHandler, {"X-TestVPS-SSO-User": "admin"})
        cls.bare_admin = Server(app.AdminHandler)

    def post(self, value):
        return self.public.request("POST", "/v1/reports", value, {"Content-Type": "application/json"})

    def test_submit_and_read_status(self):
        status, raw = self.post(body())
        self.assertEqual(status, 201)
        code = json.loads(raw)["code"]
        self.assertRegex(code, app.CODE_RE)
        status, raw = self.public.request("GET", f"/v1/reports/{code}", headers={"Authorization": "Bearer " + SECRET})
        self.assertEqual(status, 200)
        self.assertEqual(json.loads(raw)["status"], "open")
        # Another secret, or none, learns nothing.
        self.assertEqual(self.public.request("GET", f"/v1/reports/{code}", headers={"Authorization": "Bearer " + "cd" * 32})[0], 404)
        self.assertEqual(self.public.request("GET", f"/v1/reports/{code}")[0], 404)
        row = app.db().execute("SELECT settings, logs, secret_hash FROM reports WHERE code=?", (code,)).fetchone()
        self.assertNotIn("bogus", row[0])
        self.assertEqual(list(json.loads(row[1])), ["classic"])
        self.assertNotEqual(row[2], SECRET)

    def test_provider(self):
        for value, stored in (({"provider": "GFN.AM"}, "GFN.AM"), ({}, "")):
            code = json.loads(self.post(body(**value))[1])["code"]
            self.assertEqual(app.db().execute("SELECT provider FROM reports WHERE code=?", (code,)).fetchone()[0], stored)
            self.assertIn(f"<td>Provider</td><td>{stored}</td>".encode(), self.admin.request("GET", f"/r/{code}")[1])

    def test_rejects_bad_bodies(self):
        self.assertEqual(self.post(body(secret="short"))[0], 400)
        self.assertEqual(self.post(body(app=""))[0], 400)
        self.assertEqual(self.post([1])[0], 400)
        self.assertEqual(self.public.request("POST", "/v1/reports", b"{", {"Content-Type": "application/json"})[0], 400)
        self.assertEqual(self.public.request("POST", "/v1/reports", b"x", {"Content-Length": str(app.MAX_BODY + 1)})[0], 413)

    def test_refuses_entitlement_failures(self):
        before = app.db().execute("SELECT COUNT(*) FROM reports").fetchone()[0]
        for message in ("HTTP 403 code 18 / ENTITLEMENT_FAILURE_STATUS 8A910006 / unified -1970208762 / session 0",
                        "NVIDIA refused this store version (code 18, ENTITLEMENT_FAILURE_STATUS 8A910006)"):
            status, raw = self.post(body(kind="launch_failed", message=message))
            self.assertEqual(status, 422)
            self.assertIn("not a bug", json.loads(raw)["error"])
        self.assertEqual(app.db().execute("SELECT COUNT(*) FROM reports").fetchone()[0], before)
        # Other launch failures, and code 18 inside a longer number, still go through.
        self.assertEqual(self.post(body(kind="launch_failed", message="HTTP 500 code 180"))[0], 201)
        self.assertEqual(self.post(body(kind="stream_ended", message="WebRTC: closed"))[0], 201)

    def test_public_has_no_admin(self):
        self.assertEqual(self.public.request("GET", "/")[0], 404)
        self.assertEqual(self.public.request("POST", "/r/OPN-222222", b"status=fixed")[0], 404)

    def test_scrub(self):
        text = ("Authorization: GFNJWT abc.def\nurl https://x/y?token=1&a=2 why? ok\n"
                "sessionId=8f2c1d3e-1111-2222-3333-444455556666\n" + "a1" * 20 + "\n"
                "jwt eyJhbGciOiJIUzI1NiJ9.eyJzdWIiOiIxMjM0NTYifQ.c2lnbmF0dXJlLXZhbHVl\n")
        text += '{"Authorization":"Basic dXNlcjpwYXNz"} {\'cookie\' = sid=42}\n'
        out = app.scrub(text)
        for leak in ("abc.def", "token=1", "8f2c1d3e", "a1" * 20, "eyJhbGci", "dXNlcjpwYXNz", "sid=42"):
            self.assertNotIn(leak, out)
        self.assertIn("why? ok", out)
        # A JWT inside a longer run (after "prefix." or "x_") is still cut.
        jwt = "eyJhbGciOiJIUzI1NiJ9.eyJzdWIiOiIxMjM0NTYifQ.c2lnbmF0dXJlLXZhbHVl"
        for wrapped in ("prefix." + jwt, "x_" + jwt, "a.b." + jwt + ".tail"):
            self.assertNotIn("eyJhbGci", app.scrub(wrapped), wrapped)
        self.assertEqual(app.scrub("eyJ.short.x"), "eyJ.short.x")
        self.assertIn("CLASSIC-PROBE stream decoder started codec=HEVC 3840x2160@60",
                      app.scrub("CLASSIC-PROBE stream decoder started codec=HEVC 3840x2160@60"))

    def test_scrub_cuts_addresses(self):
        # tests/report_test.cpp checks the same table on the console side.
        for text, expected in (
                # IPv4: the player's network and the servers.
                ("local=192.168.1.20 lan 10.0.0.5, cgnat 100.64.3.2; nat 172.16.0.1.",
                 "local=[ip] lan [ip], cgnat [ip]; nat [ip]."),
                ("server=203.0.113.9:49005 wss://198.51.100.7:443/nvst (255.255.255.255)",
                 "server=[ip]:49005 wss://[ip]:443/nvst ([ip])"),
                ("c=IN IP4 203.0.113.9\\r\\n203.0.113.10", "c=IN IP4 [ip]\\r\\n[ip]"),
                ("1.2.3.4-1.2.3.5 203.000.113.009 1.2.3.4_80 1.2.3.4.nip.io", "[ip]-[ip] [ip] [ip]_80 [ip].nip.io"),
                # IPv6: full, compressed, bracketed, mapped, with a port, a label or a zone.
                ("2001:0db8:85a3:0000:0000:8a2e:0370:7334 2001:DB8::1, fe80::1%en0 ::1", "[ip] [ip], [ip]%en0 [ip]"),
                ("wss://[2001:db8::1]:443/x [::1] [fe80::1%en0]:9", "wss://[ip]:443/x [ip] [[ip]%en0]:9"),
                ("::ffff:192.0.2.1 [::ffff:192.0.2.1]:80 2001:db8::.", "[ip] [ip]:80 [ip]."),
                ("addr:2001:db8::1 ip=2001:db8:1:2:3:4:5:6:49005 host:2001:db8::1: refused",
                 "addr:[ip] ip=[ip]:49005 host:[ip]: refused"),
                ("connect 2001:db8::1:49005: refused [2001:db8::1]:49005: refused",
                 "connect [ip]:49005: refused [ip]:49005: refused"),
                ("2001:db8:1:2:3:4:5:6:443: x addr:fe80::1:49005: 2001:db8:::49005: x",
                 "[ip]:443: x addr:[ip]:49005: [ip]:49005: x"),
                ("candidate:2001:db8:1:2:3:4:5:6 candidate:2001:db8:1:2:3:4:5:6:443: x",
                 "candidate:[ip] candidate:[ip]:443: x"),
                ("addr2:2001:db8:1:2:3:4:5:6 addr2:2001:db8:1:2:3:4:5:6:443: x", "addr2:[ip] addr2:[ip]:443: x"),
                ("fdab:cdef:1:2:3:4:5:6:443 a\\n2001:db8:1:2:3:4:5:6:443", "[ip]:443 a\\n[ip]:443"),
                ("ip-2001:db8:1:2:3:4:5:6:443 ip_2001:db8:1:2:3:4:5:6:443", "ip-[ip]:443 ip_[ip]:443"),
                ("peer_2:2001:db8:1:2:3:4:5:6 a-1:2001:db8:1:2:3:4:5:6", "peer_2:[ip] a-1:[ip]"),
                ("64:ff9b:1:2:3:4:5:6:443 1:2:3:4:5:6:7:8:443 x 12:3456:1:2:3:4:5:6:443",
                 "[ip]:443 [ip]:443 x [ip]:443"),
                ("...2001:db8:1:2:3:4:5:6 .2001:db8::1 ...2001:db8:1:2:3:4:5:6:443",
                 "...[ip] .[ip] ...[ip]:443"),
                ("peer...2001:db8:1:2:3:4:5:6 failed...2001:db8::1... x...64:ff9b:1:2:3:4:5:6:443",
                 "peer...[ip] failed...[ip]... x...[ip]:443"),
                ("...::ffff:192.0.2.1 peer...::ffff:192.0.2.1. ...[::ffff:192.0.2.1]:80",
                 "...[ip] peer...[ip]. ...[ip]:80"),
                ("peer.b:2001:db8:1:2:3:4:5:6 ...12:30:45 1...2",
                 "peer.b:[ip] ...12:30:45 1...2"),
                ("2001:db8::1\u00e9", "[ip]\u00e9"),
                ("route 2001:db8:: via fe80::: ok", "route [ip] via [ip]: ok"),
                # IPv4 written with hyphens in a host name.
                ("1-2-3-4.something 80-84-170-155.cloudmatchbeta.nvidiagrid.net:443",
                 "[ip].something [ip].cloudmatchbeta.nvidiagrid.net:443"),
                ("ip-10-0-12-7.eu-west-1.compute.internal ip-10-0-12-7 IP-1-2-3-4.x",
                 "ip-[ip].eu-west-1.compute.internal ip-[ip] IP-[ip].x"),
                ("ec2-3-4-5-6.compute-1.amazonaws.com a23-45-67-89.deploy.net 203-000-113-009-static.isp.net",
                 "ec2-[ip].compute-1.amazonaws.com a[ip].deploy.net [ip]-static.isp.net"),
                # Cut once: the server filters again what the console sent.
                ("[ip]:443 ip-[ip].x", "[ip]:443 ip-[ip].x")):
            self.assertEqual(app.scrub(text), expected)

    def test_scrub_keeps_what_is_not_an_address(self):
        for text in ("OpenNOW 0.4.8 v0.4.9 app 00.004.006 firmware 13.60 h264 5.1 1.2.3 00.04.09.00",
                     "256.1.1.1 1.2.3.999 1.2.3.4.5 1.3.6.1.4.1 1.2.3. .1.2.3",
                     "2026-12-24 2026-12-24T10:11:12.345Z 2026-12-24-10-30-05.log 10:11:12 23:59:59.999",
                     "mac aa:bb:cc:dd:ee:ff sha-256 AA:BB:CC:DD:EE:FF:00:11:22:33:44:55:66:77:88:99",
                     "std::string a :: b x::y 1:2 3:4:5 a=rtpmap:96 H264/90000 0x80030023",
                     "3840x2160@60 5-1-1 np-ams-01.example eu-west-1 1-2-3 256-1-1-1.x 1-2-3-4-5",
                     "WEBRTC state=closed t=93000ms signalingLost=none lastControl=0x0104 lastRtp=12ms"):
            self.assertEqual(app.scrub(text), text)
        self.assertEqual(app.scrub("id 8f2c1d3e-1111-2222-3333-444455556666"), "id [uuid]")

    def test_stores_no_address(self):
        # An address across the size limit is cut before the text is, so no part of it is left.
        logs = {"classic": "203.0.113.9:49005" + "." * (app.MAX_LOG - 12),
                "network": "ip=192.168.1.20 peer 2001:db8::1 ip-10-0-0-5.x"}
        code = json.loads(self.post(body(message="x" * 590 + " 198.51.100.7", note="from 10.1.2.3",
                                         logs=logs))[1])["code"]
        row = app.db().execute("SELECT app, firmware, message, note, logs FROM reports WHERE code=?", (code,)).fetchone()
        self.assertEqual(row[:2], ("00.004.006", "13.60"))
        for leak in ("192.168", "2001:db8", "10-0-0-5", "113.9", "198.51", "10.1.2.3"):
            self.assertNotIn(leak, " ".join(row))

    def test_scrub_is_linear(self):
        # Shapes that made backtracking patterns quadratic: a JWT prefix repeated with no dot,
        # a long hex or base64 run glued to a word character, many query marks.
        for text in ("eyJ" * 200000, "a" * 600000 + "G", "?" + "a" * 600000, "-" * 300000 + "a" * 300000,
                     ("token=" * 100000), "1." * 300000, "1-" * 300000, "a1-2-3-" * 80000, ":" * 600000, "a:" * 300000,
                     "[" * 600000, "1::2 " * 120000):
            started = time.perf_counter()
            app.scrub(text)
            self.assertLess(time.perf_counter() - started, 2.0, text[:12])

    def test_admin_update_and_console_sees_it(self):
        code = json.loads(self.post(body())[1])["code"]
        status, raw = self.admin.request("GET", f"/r/{code}")
        self.assertEqual(status, 200)
        self.assertIn(b"CLASSIC-PROBE stream decoder", raw)
        # Two saves in the same second (clock frozen): same `updated`, two revisions.
        status_of = lambda: json.loads(self.public.request("GET", f"/v1/reports/{code}", headers={"Authorization": "Bearer " + SECRET})[1])
        with mock.patch.object(app.time, "time", return_value=1797560000.25):
            form = f"csrf={app.CSRF}&status=fixed&fixed_in=0.4.6&reply=Fixed%20in%200.4.6".encode()
            self.assertEqual(self.admin.request("POST", f"/r/{code}", form)[0], 303)
            state = status_of()
            form = f"csrf={app.CSRF}&status=fixed&fixed_in=0.4.6&reply=Also%20in%200.4.7".encode()
            self.assertEqual(self.admin.request("POST", f"/r/{code}", form)[0], 303)
            again = status_of()
        self.assertEqual((state["status"], state["fixed_in"], state["reply"]), ("fixed", "0.4.6", "Fixed in 0.4.6"))
        self.assertEqual(again["reply"], "Also in 0.4.7")
        self.assertEqual(again["updated"], state["updated"])
        self.assertEqual(again["revision"], state["revision"] + 1)
        self.assertEqual(self.admin.request("POST", f"/r/{code}", b"csrf=nope&status=open")[0], 400)
        self.assertEqual(self.admin.request("GET", "/?status=fixed")[0], 200)

    def test_html_is_escaped(self):
        code = json.loads(self.post(body(note="<script>alert(1)</script>"))[1])["code"]
        raw = self.admin.request("GET", f"/r/{code}")[1]
        self.assertNotIn(b"<script>alert", raw)

    def test_admin_needs_sso_header(self):
        self.assertEqual(self.bare_admin.request("GET", "/")[0], 403)
        self.assertEqual(self.bare_admin.request("POST", "/r/OPN-222222", f"csrf={app.CSRF}&status=fixed".encode())[0], 403)

    def test_purge(self):
        code = json.loads(self.post(body())[1])["code"]
        app.purge(now=10**10)
        self.assertIsNone(app.db().execute("SELECT 1 FROM reports WHERE code=?", (code,)).fetchone())


if __name__ == "__main__":
    unittest.main()
