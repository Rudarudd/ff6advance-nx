"""Tests use fake bytes and disposable source trees. No game data is required."""
import hashlib
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

import build as driver


class TestWindowsBuild(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory(prefix="portable host ")
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.rom = self.root / "sample test.smc"
        self.data = bytes(range(256))*16
        self.info = {"rom_size": str(len(self.data)), "expected_crc32": "unused",
                     "expected_sha256": hashlib.sha256(self.data).hexdigest()}

    def test_actual_identity(self):
        info = driver.identity(driver.ROOT / "rom_identity.txt")
        self.assertEqual(info["expected_crc32"], "5f2a451d")
        self.assertEqual(int(info["rom_size"]), 4194304)
        self.assertEqual(len(info["expected_sha256"]), 64)

    def test_normal_and_copier_header(self):
        for prefix in [b"", b"X"*512]:
            self.rom.write_bytes(prefix + self.data)
            self.assertEqual(driver.read_rom(self.rom, self.info), self.data)
            self.assertEqual(self.rom.read_bytes(), prefix + self.data)

    def test_invalid_images(self):
        for image in (bytes(len(self.data)), self.data[:-1], self.data+b"X"*513):
            self.rom.write_bytes(image)
            with self.assertRaises(ValueError):
                driver.read_rom(self.rom, self.info)

    def test_existing_settings_and_saves(self):
        driver.defaults(self.root)
        config = self.root / "config.ini"
        self.assertIn("Renderer = opengl", config.read_text())
        save = self.root / "saves" / "save.srm"
        config.write_text("custom")
        save.write_bytes(self.data)
        driver.defaults(self.root)
        self.assertEqual(config.read_text(), "custom")
        self.assertEqual(save.read_bytes(), self.data)

    def test_download_rejects_corruption(self):
        self.rom.write_bytes(self.data)
        copy = self.root / "copy"
        with self.assertRaises(ValueError):
            driver.download(self.rom.as_uri(), copy, "0"*64)
        self.assertFalse(copy.exists())
        self.assertFalse(copy.with_suffix(".partial").exists())
        driver.download(self.rom.as_uri(), copy, self.info["expected_sha256"])
        self.assertEqual(copy.read_bytes(), self.data)

    def test_local_generation_contract(self):
        (self.root/"src").mkdir()
        (self.root/"recomp").mkdir()
        original = self.root/"recomp/disassembly-layout.json"
        original.write_text("original")
        def simulate(*args, cwd):
            self.assertEqual(cwd, self.root)
            if str(args[1]).endswith("loader.py"):
                self.assertEqual(args[2].read_bytes(), self.data)
                self.assertNotEqual(args[5], original)
                args[3].write_bytes(b"temporary")
                args[5].write_text("scratch")
            else:
                def option(key): return args[args.index(key)+1]
                self.assertEqual(option("--rom").read_bytes(), b"temporary")
                self.assertEqual((option("--cfg-dir")/"disassembly-layout.json").read_text(), "scratch")
                self.assertEqual(option("--source-root"), self.root/"src")
                dest = option("--out-dir")
                dest.mkdir()
                (dest/"dispatch_v2.c").write_text("")
        with patch.object(driver, "run", side_effect=simulate):
            driver.generate(self.root, self.data)
        self.assertFalse(list(self.root.glob("build-private-*")))
        self.assertEqual(original.read_text(), "original")
        with patch.object(driver, "run", side_effect=RuntimeError()):
            with self.assertRaises(RuntimeError):
                driver.generate(self.root, self.data)
        self.assertFalse(list(self.root.glob("build-private-*")))
        self.assertEqual(original.read_text(), "original")

    def test_two_distinct_build_modes(self):
        for host in (False, True):
            out = self.root / ("build-windows-host" if host else "build-windows")
            out.mkdir()
            with patch.object(driver, "run") as cmd:
                with self.assertRaises(RuntimeError):
                    driver.build(self.root, host)
                (out/(driver.TARGET+".exe")).touch()
                self.assertEqual(driver.build(self.root, host).parent, out)
                self.assertIn("-DSNESRECOMP_SETUP_HOST="+("ON" if host else "OFF"),
                              cmd.call_args_list[-2].args)
                self.assertIn("-DSNESRECOMP_SDL_BACKEND=SDL3", cmd.call_args_list[-2].args)

    def test_safe_patch_retry(self):
        for name in ["snesrecomp", "recomp-ui"]:
            sub = self.root/name
            sub.mkdir()
            driver.git(sub, "init", "-q")
            (sub/"test").write_text("before\n", newline="\n")
            folder = self.root/"switch/patches"
            folder.mkdir(exist_ok=True, parents=True)
            (folder/(name+"-switch.patch")).write_text(
                "--- a/test\n+++ b/test\n@@ -1 +1 @@\n-before\n+after\n", newline="\n")
        driver.git(self.root, "init", "-q")
        driver.dependencies(self.root)
        driver.dependencies(self.root)
        for name in ["snesrecomp", "recomp-ui"]:
            self.assertEqual((self.root/name/"test").read_text(), "after\n")


if __name__ == "__main__":
    unittest.main(verbosity=2)
