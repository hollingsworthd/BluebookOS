"""Run locally for address selection, or set BLUEBOOKOS_LAN_TEST_HOST for live checks."""

import http.client
import json
import os
from pathlib import Path
import runpy
import ssl
import unittest

ROOT = Path(__file__).resolve().parents[1]
lan_config = runpy.run_path(str(ROOT / "deploy/bluebookos-lan.py"))["lan_config"]


class NetworkTest(unittest.TestCase):
    settings = "book.local 192.168.8.0/24 fd00:1::/64"
    links = [{"addr_info": [{"local": "192.168.8.17"}, {"local": "127.0.0.1"},
                            {"local": "192.168.1.17"}, {"local": "2001:db8::1"}, {}]},
             {"addr_info": [{"local": "fd00:1::7", "temporary": True},
                            {"local": "fd00:1::8", "tentative": True}]}]

    def test_listeners_and_client_acl(self):
        host, rules = lan_config(self.settings, self.links)
        self.assertEqual(host, "book.local")
        self.assertEqual([line.strip() for line in rules.splitlines()], [
            "listen 192.168.8.17:9601 ssl;", "listen [fd00:1::7]:9601 ssl;",
            "allow 192.168.8.0/24;", "allow fd00:1::/64;",
        ])

    def test_refuse_unsafe_settings(self):
        for settings in ("book.local", "book.local ::/0", "book.local 0.0.0.0/0",
                         "book.local 127.0.0.0/8", "bad;.local 192.168.8.0/24",
                         self.settings + " 2001:db8::/32"):
            with self.subTest(settings=settings), self.assertRaises(ValueError):
                lan_config(settings, self.links)
        with self.assertRaises(RuntimeError):
            lan_config(self.settings, [])


HOST = os.getenv("BLUEBOOKOS_LAN_TEST_HOST")


@unittest.skipUnless(HOST, "set BLUEBOOKOS_LAN_TEST_HOST for live HTTPS tests")
class LanTest(unittest.TestCase):
    origin = f"https://{HOST}:9601"

    def request(self, path, status, headers=None, body=None, tls=True):
        if tls:
            context = ssl.create_default_context(cafile=os.getenv("BLUEBOOKOS_LAN_TEST_CA"))
            conn = http.client.HTTPSConnection(HOST, 9601, timeout=10, context=context)
        else:
            conn = http.client.HTTPConnection(HOST, 9601, timeout=10)
        try:
            conn.request("GET" if body is None else "POST", path, body, headers or {})
            response = conn.getresponse()
            self.assertEqual(response.status, status, path)
            self.assertNotIn("Access-Control-Allow-Origin", response.headers)
            if status == 308:
                self.assertEqual(response.headers["Location"], self.origin + path)
            return response.read()
        finally:
            conn.close()

    def test_shell(self):
        self.request("/", 308, tls=False)
        self.assertIn(b"<title>BluebookOS</title>", self.request("/", 200))
        self.assertIn(b"new Terminal(", self.request("/terminal.js", 200))
        self.assertTrue(self.request("/vendor/xterm.js", 200))
        self.assertTrue(self.request("/assets/Wallpaper1.png", 200).startswith(b"\x89PNG"))
        self.assertTrue(json.loads(self.request("/health", 200))["ok"])
        self.assertIn("files", json.loads(self.request("/api/state", 200)))
        headers = {"Origin": self.origin, "Content-Type": "application/json"}
        # Empty input exercises the browser POST without changing the session.
        reply = self.request("/api/input", 200, headers, b'{"text":""}')
        self.assertEqual(json.loads(reply)["output"], [])

    def test_boundaries(self):
        self.request("/v1/models", 404)
        self.request("/assets/bluebookos.uni", 404)
        self.request("/health", 421, {"Host": "other.local:9601"})
        self.request("/api/state", 403, {"Origin": "https://other.local"})
        self.request("/api/pty", 403, {}, b"{}")
        self.request("/api/pty", 403, {"Origin": self.origin, "Content-Type": "application/json"},
                     b'{"type":"visitors"}')
        self.request("/api/input", 403, {}, b"{}")
        self.request("/api/input", 403, {"Origin": "https://other.local"}, b"{}")
        self.request("/api/input", 415, {"Origin": self.origin}, b"{}")


if __name__ == "__main__":
    unittest.main()
