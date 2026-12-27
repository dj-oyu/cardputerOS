"""Exercise the SKK packer without requiring network access."""
from contextlib import redirect_stderr
import io
from pathlib import Path
import runpy
import sys
import tempfile
import unittest
from unittest.mock import patch

PACK = Path(__file__).resolve().parents[2] / "apps/zcode/skk_pack.py"


class Pack(unittest.TestCase):
    def invoke(self, *args):
        with patch.object(sys, "argv", [str(PACK), *map(str, args)]):
            runpy.run_path(str(PACK))

    def test_local_and_cache(self):
        with tempfile.TemporaryDirectory() as temp, patch("urllib.request.urlopen") as get:
            root = Path(temp)
            source = root / "SKK-JISYO.L"
            source.write_text(";; okuri-ari entries.\nねむi /眠;note/[い/眠/]/\n"
                              ";; okuri-nasi entries.\nねむ /眠/\n", encoding="euc_jp")
            self.invoke(root / "zcode.skk")
            self.invoke(source, root / "other.skk")
            get.assert_not_called()
            self.assertEqual((root / "zcode.skk").read_bytes(),
                             "ねむ\t眠\nねむi\t眠\n".encode().ljust(4096, b"\0"))
            self.assertEqual((root / "other.skk").read_bytes(), (root / "zcode.skk").read_bytes())

    def test_bad_download(self):
        with tempfile.TemporaryDirectory() as temp, patch("urllib.request.urlopen", return_value=io.BytesIO(b"bad")):
            target = Path(temp) / "zcode.skk"
            target.write_bytes(b"old")
            with self.assertRaises(SystemExit), redirect_stderr(io.StringIO()):
                self.invoke(target)
            self.assertFalse((target.parent / "SKK-JISYO.L").exists())
            self.assertEqual(target.read_bytes(), b"old")


if __name__ == "__main__":
    unittest.main()
