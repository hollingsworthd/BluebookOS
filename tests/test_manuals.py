"""Offline checks for the Debian manual importer. No packages or network required."""

import gzip
import io
from pathlib import Path
import runpy
import sqlite3
import sys
import tempfile
import unittest
from unittest.mock import patch


ROOT = Path(__file__).resolve().parents[1]
importer = runpy.run_path(str(ROOT / "deploy/import-manuals"))


class ManualsTest(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.db = sqlite3.connect(":memory:")
        self.addCleanup(self.db.close)
        self.db.executescript(importer["SCHEMA"])

    def test_debian_index(self):
        paths = [
            b"usr/share/man/man1/example.1.gz   utils/example\n",
            b"usr/share/man/man3/Over::Load.3pm.gz perl/one,perl/two\n",
            b"usr/share/man/man7/manual.7  doc/manpages\n",
            b"usr/share/man/fr/man1/example.1.gz utils/example\n",
            b"usr/share/doc/man8/skip.8.gz doc/unrelated\n",
        ]
        rows = list(importer["catalog_rows"](paths))
        self.assertEqual([r[:3] for r in rows], [("example", "1", "example"),
                         ("Over::Load", "3pm", "one"), ("Over::Load", "3pm", "two"),
                         ("manual", "7", "manpages")])
        self.assertEqual(rows[0][3], "https://manpages.debian.org/trixie/example/example.1.en.html")

    def test_render_and_lookup(self):
        # 'cat' acts as a fixture renderer accepting the same stdin as mandoc.
        renderer = self.root / "renderer"
        renderer.write_text("#!/bin/sh\nexec /bin/cat\n")
        renderer.chmod(0o700)
        docs = [(("program", "1"), gzip.compress(b"N\bNAME\n.so /not/an/input\nEXAMPLES\x1b")),
                (("program", "5"), b"configuration"),
                (("alias", "1"), b".so man1/program.1"),
                (("alias2", "1"), b".so alias.1.gz"),
                (("a", "3"), b".so b.3"), (("b", "3"), b".so a.3")]
        importer["store"](self.db, docs, "example", renderer, self.root)
        importer["resolve_aliases"](self.db)
        rows = self.db.execute("SELECT name,section,text FROM manuals ORDER BY name,section").fetchall()
        self.assertEqual(rows, [("alias", "1", "NAME\n\nEXAMPLES"), ("alias2", "1", "NAME\n\nEXAMPLES"),
                                ("program", "1", "NAME\n\nEXAMPLES"), ("program", "5", "configuration")])

    def test_only_read_local_man_pages(self):
        manual = self.root / "man"
        (manual / "man1").mkdir(parents=True)
        (manual / "man1/real.1").write_bytes(b"test")
        (manual / "man1/alias.1").symlink_to("real.1")
        private = self.root / "outside"
        private.write_bytes(b"outside")
        (manual / "man1/escape.1").symlink_to(private)
        rows = list(importer["local_pages"](manual, self.db))
        self.assertEqual(rows, [(("alias", "1"), b"test"), (("real", "1"), b"test")])

    def test_checksum(self):
        fetch = importer["fetch"]
        with patch.dict(fetch.__globals__, urlopen=lambda *a, **kw: io.BytesIO(b"wrong")):
            with self.assertRaisesRegex(ValueError, "checksum"):
                fetch("pool/docs.deb", self.root / "pkg", 5, "a" * 64)

    def test_interrupted_build_resumes_before_publication(self):
        destination = self.root / "manuals.sqlite"
        self.db.execute("INSERT INTO imported VALUES ('base', 'a')")
        self.db.commit()
        old = sqlite3.connect(destination)
        self.db.backup(old)
        old.close()
        main = importer["main"]

        def interrupted(db, tmp, args):
            with db:
                db.execute("INSERT INTO imported VALUES ('extra', 'b')")
            raise OSError("interrupted")

        def rows(db):
            return db.execute("SELECT package FROM imported ORDER BY package").fetchall()

        def complete(db, tmp, args):
            self.assertEqual(rows(db), [("base",), ("extra",)])

        with patch.object(sys, "argv", ["import-manuals", "--output", str(destination)]), \
                patch("os.umask"):
            with patch.dict(main.__globals__, build=interrupted), self.assertRaises(OSError):
                main()
            before = sqlite3.connect(destination)
            self.assertEqual(rows(before), [("base",)])
            before.close()
            with patch.dict(main.__globals__, build=complete):
                main()
            after = sqlite3.connect(destination)
            self.assertEqual(rows(after), [("base",), ("extra",)])
            after.close()


if __name__ == "__main__":
    unittest.main()
