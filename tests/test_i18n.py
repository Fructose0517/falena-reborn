"""runtime/i18n.tsv and its generated table (tools/i18n.py; DEVLOG "Our text in five languages")."""
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import i18n  # noqa: E402


class I18nTest(unittest.TestCase):
    def test_table_is_valid_and_current(self):
        rows = i18n.read_rows()  # Latin-1, placeholders, limits
        self.assertEqual(i18n.INC.read_text(encoding="utf-8"), i18n.render(rows),
                         "runtime/suikoden5_i18n.inc is stale: run tools/i18n.py")

    def test_every_shown_string_has_a_row(self):
        have = {english for english, _, _ in i18n.read_rows()}
        missing = sorted(s for s in i18n.wanted_strings() if s not in have)
        self.assertEqual(missing, [], "add rows to runtime/i18n.tsv")

    def test_checks_catch_mistakes(self):
        cases = {
            "Speed x%d\t10\tVitesse x%s\ta\tb\tc": "placeholders",
            "Back\t5\tRetour arriere\ta\tb\tc": "limit",
            "Back\t\tRœtour\ta\tb\tc": "Latin-1",
            "Back\t\tRetour\ta": "translations",
        }
        for line, what in cases.items():
            with self.subTest(what), tempfile.TemporaryDirectory() as tmp:
                path = Path(tmp) / "i18n.tsv"
                path.write_text(line + "\n", encoding="utf-8")
                with self.assertRaises(SystemExit):
                    i18n.read_rows(path)

    def test_c_strings_are_latin1_octal(self):
        self.assertEqual(i18n.c_string("Zurück?"), '"Zur\\374ck\\077"')


if __name__ == "__main__":
    unittest.main()
