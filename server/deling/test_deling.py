"""Tests for deling.py's files and pictures. Run in the container, where
Pillow is:

    docker exec -w /app multidisplay-deling python -m unittest -v test_deling
"""

import io
import json
import os
import tempfile
import unittest

from PIL import Image

import deling


class Files(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.path = os.path.join(self.dir.name, "skjermer.json")

    def tearDown(self):
        self.dir.cleanup()

    def test_missing_is_empty(self):
        self.assertEqual(deling.load(self.path), {})

    def test_saved_and_the_one_before(self):
        deling.save(self.path, {"a": 1})
        self.assertFalse(os.path.exists(self.path + ".bak"))
        deling.save(self.path, {"a": 2})
        deling.save(self.path, {"a": 3})
        self.assertEqual(deling.load(self.path), {"a": 3})
        self.assertEqual(deling.load(self.path + ".bak"), {"a": 2})
        self.assertEqual(sorted(os.listdir(self.dir.name)), ["skjermer.json", "skjermer.json.bak"])

    def test_unreadable_is_not_empty(self):
        for bad in (b"", b'{"a": ', b"[1]", b"\xff\xfe"):
            with open(self.path, "wb") as f:
                f.write(bad)
            with self.assertRaises(deling.Unreadable):
                deling.load(self.path)
        os.remove(self.path)
        os.mkdir(self.path)  # there, but can't be read
        with self.assertRaises(deling.Unreadable):
            deling.load(self.path)

    def test_a_request_leaves_an_unreadable_file_alone(self):
        with open(self.path, "w", encoding="utf-8") as f:
            f.write('{"half": ')
        old = deling.KEYS_FILE, deling.LOCK_FILE
        deling.KEYS_FILE, deling.LOCK_FILE = self.path, os.path.join(self.dir.name, ".laas")
        try:
            with self.assertRaises(deling.Unreadable):
                deling.me("0123456789abcdef", "", {"navn": ["ny"]})
        finally:
            deling.KEYS_FILE, deling.LOCK_FILE = old
        with open(self.path, encoding="utf-8") as f:
            self.assertEqual(f.read(), '{"half": ')

    def test_backup_after_a_save_cut_short(self):
        deling.save(self.path, {"n": 1})
        os.link(self.path, self.path + ".bak.tmp")
        deling.save(self.path, {"n": 2})
        deling.save(self.path, {"n": 3})
        with open(self.path + ".bak", encoding="utf-8") as f:
            self.assertEqual(f.read(), '{\n "n": 2\n}')
        self.assertFalse(os.path.exists(self.path + ".bak.tmp"))

    def test_admin_file_is_private(self):
        p = os.path.join(self.dir.name, "admin.json")
        deling.save(p, {"bruker": "x"})
        deling.save(p, {"bruker": "y"})
        for name in (p, p + ".bak"):
            self.assertEqual(os.stat(name).st_mode & 0o777, 0o600)


class Pictures(unittest.TestCase):
    def jpeg(self, w, h, **kw):
        out = io.BytesIO()
        Image.new("RGB", (w, h), (200, 30, 30)).save(out, "JPEG", **kw)
        return out.getvalue()

    def size(self, data):
        with Image.open(io.BytesIO(data)) as im:
            return im.size

    def test_sizes(self):
        self.assertEqual(self.size(deling.picture(self.jpeg(4000, 3000))), (640, 480))
        self.assertEqual(self.size(deling.picture(self.jpeg(300, 200))), (300, 200))
        # Turned upright by its Exif.
        exif = Image.Exif()
        exif[0x0112] = 6
        self.assertEqual(self.size(deling.picture(self.jpeg(4000, 2000, exif=exif))), (240, 480))

    def test_refused(self):
        self.assertIsNone(deling.picture(b"nothing"))
        self.assertIsNone(deling.picture(self.jpeg(8000, 6000)))


if __name__ == "__main__":
    unittest.main()
