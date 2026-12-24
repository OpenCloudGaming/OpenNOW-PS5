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

    def test_scrub_is_linear(self):
        # Shapes that made backtracking patterns quadratic: a JWT prefix repeated with no dot,
        # a long hex or base64 run glued to a word character, many query marks.
        for text in ("eyJ" * 200000, "a" * 600000 + "G", "?" + "a" * 600000, "-" * 300000 + "a" * 300000,
                     ("token=" * 100000)):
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
