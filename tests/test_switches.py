"""The switch registry stays the one truth (runtime/switches.json; DEVLOG "Switch registry").

Fails when a generated file is stale, when code reads a SUIKODEN_* switch the registry does not
declare (or the registry keeps one nobody reads), when the README misses a player setting, or when
the setup window's presets use a value the setting does not have.
"""
import json
import re
import subprocess
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
QUOTED = re.compile(r'\\?"(SUIKODEN_[A-Z0-9_]+)\\?"')


def registry():
    return json.loads((ROOT / "runtime" / "switches.json").read_text(encoding="utf-8"))["switches"]


def names_in_code():
    """Switch names quoted in runtime code and in the C++ the build patches insert."""
    found = {}
    files = [p for p in (ROOT / "runtime").rglob("*") if p.suffix in {".cpp", ".h"}]
    files += sorted((ROOT / "tools" / "cmake").glob("*.cmake")) + sorted((ROOT / "tools" / "cmake").glob("*.h"))
    for path in files:
        for name in QUOTED.findall(path.read_text(encoding="utf-8", errors="replace")):
            found.setdefault(name, str(path.relative_to(ROOT)))
    return found


class SwitchRegistryTest(unittest.TestCase):
    def test_generated_files_are_current(self):
        result = subprocess.run([sys.executable, str(ROOT / "tools" / "switches.py"), "--check"],
                                capture_output=True, text=True)
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_every_switch_read_is_declared(self):
        declared = {e["name"] for e in registry()}
        missing = {n: where for n, where in names_in_code().items() if n not in declared}
        self.assertEqual(missing, {}, "declare these in runtime/switches.json, then run tools/switches.py")

    def test_every_declared_switch_is_read(self):
        used = names_in_code()
        stale = [e["name"] for e in registry() if e["tier"] != "player" and e["name"] not in used]
        self.assertEqual(stale, [], "no code reads these any more: remove them from runtime/switches.json")

    def test_readme_names_every_player_setting(self):
        readme = (ROOT / "README.md").read_text(encoding="utf-8").lower()
        missing = [e["name"] for e in registry()
                   if e["tier"] == "player" and e["setting"].get("readme") and e["setting"]["readme"].lower() not in readme]
        self.assertEqual(missing, [], "README.md's Settings paragraph does not mention these")

    def test_every_shown_player_setting_has_a_readme_phrase(self):
        # Settings hidden behind another switch (Auto-save) are exempt.
        undocumented = [e["name"] for e in registry()
                        if e["tier"] == "player" and not e["setting"].get("requires") and not e["setting"].get("readme")]
        self.assertEqual(undocumented, [])

    def test_setup_presets_use_known_values(self):
        values = {e["name"]: {c[1] for c in e["setting"]["choices"]} for e in registry() if e["tier"] == "player"}
        source = (ROOT / "launcher" / "FalenaSetup" / "SettingsIni.cs").read_text(encoding="utf-8")
        pairs = re.findall(r'\["(SUIKODEN_[A-Z0-9_]+)"\]\s*=\s*"([^"]*)"', source)
        self.assertTrue(pairs)
        bad = [(n, v) for n, v in pairs if n not in values or v not in values[n]]
        self.assertEqual(bad, [], "setup presets must use player settings and their choice values")

    def test_setup_and_play_scripts_use_declared_switches(self):
        declared = {e["name"] for e in registry()}
        files = list((ROOT / "launcher" / "FalenaSetup").glob("*.cs")) + [ROOT / "tools" / "play.ps1"]
        unknown = set()
        for path in files:
            unknown |= set(re.findall(r"SUIKODEN_[A-Z0-9_]+", path.read_text(encoding="utf-8"))) - declared
        self.assertEqual(unknown, set())


if __name__ == "__main__":
    unittest.main()
