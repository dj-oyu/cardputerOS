"""Run with python tests/host/test_czterm_server.py. No device or network."""
import contextlib
import io
import json
import os
from pathlib import Path
import sys
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
import czterm


class Device:
    def __init__(self):
        self.files = {"/sd/zclaw/agent.mjs": b""}

    def run(self, command, timeout):
        if command.startswith("mkdir -p "):
            return 0, ""
        root = command.removeprefix("ls -l ") + "/"
        return 0, "\n".join("- 99 date " + path[len(root):] for path in self.files
                           if path.startswith(root) and "/" not in path[len(root):])

    def put_bytes(self, data, path, timeout):
        self.files[path] = data


class Server(unittest.TestCase):
    def setUp(self):
        self.port = Device()
        self.pointer = "/sd/zclaw/inference.json"
        self.secret = "dummy-private-value"

    def invoke(self, *args, key=None, answers=(), expected=0):
        log = io.StringIO()
        with patch.object(czterm, "connect", return_value=self.port), \
                patch("builtins.input", side_effect=answers), \
                patch("getpass.getpass", return_value=self.secret if key is None else key), \
                contextlib.redirect_stdout(log), contextlib.redirect_stderr(log):
            self.assertEqual(czterm.main(["zclaw-server", *args]), expected)
        self.assertNotIn(self.secret, log.getvalue())

    def test_interactive(self):
        self.invoke(answers=["1", "test-model"])
        self.assertEqual(json.loads(self.port.files[self.pointer]), {"server": "openai"})
        cfg = json.loads(self.port.files["/sd/zclaw/servers/openai.json"])
        self.assertEqual(cfg["url"], "https://api.openai.com/v1/responses")
        self.assertEqual(cfg["key"], self.secret)
        self.assertTrue(cfg["stateless"])
        self.assertTrue(cfg["images"])

    def test_no_images(self):
        self.invoke("anthropic", "--model", "test", "--no-images")
        cfg = json.loads(self.port.files["/sd/zclaw/servers/anthropic.json"])
        self.assertFalse(cfg["images"])

    def test_existing(self):
        self.port.files[self.pointer] = b'{"server":"old"}'
        self.port.files["/sd/zclaw/servers/OpenRouter.json"] = b"original"
        old = self.port.files.copy()
        with patch.dict(os.environ, {"FAKE_KEY": self.secret}):
            self.invoke("openrouter", "--model", "test", "--key-env", "FAKE_KEY", key="")
        for path, data in old.items():
            self.assertEqual(self.port.files[path], data)
        self.assertEqual(json.loads(self.port.files["/sd/zclaw/servers/openrouter-2.json"])["key"], self.secret)

    def test_local(self):
        self.port.files["/sd/zclaw/config.json"] = b"webhook"
        self.invoke("--url", "http://192.168.1.20:8080", "--model", "local", key="")
        self.assertNotIn(self.pointer, self.port.files)
        cfg = json.loads(self.port.files["/sd/zclaw/servers/custom.json"])
        self.assertEqual(cfg["url"], "http://192.168.1.20:8080/v1/chat/completions")

    def test_reject(self):
        for url in ["http://example.org", "https://user@example.org", "https://example.org/?key=x"]:
            self.invoke("--url", url, "--model", "test", expected=1)
        self.invoke("gemini", "--model", "test", key="x"*200, expected=1)
        self.invoke("anthropic", "--model", "あ"*32, expected=1)
        self.assertEqual(len(self.port.files), 1)

    def test_timeout(self):
        with patch.object(self.port, "put_bytes", side_effect=czterm.CzError(self.secret)):
            self.invoke("openai", "--model", "test", expected=1)
        self.assertNotIn(self.pointer, self.port.files)


if __name__ == "__main__":
    unittest.main()
