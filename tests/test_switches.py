"""The switch registry stays the one truth (runtime/switches.json; DEVLOG "Switch registry").

Fails when a generated file is stale, when code reads a SUIKODEN_* switch the registry does not
declare (or the registry keeps one nobody reads), when the README misses a player setting, or when
the setup window's presets use a value the setting does not have.
"""
import json
import re
import shutil
import subprocess
import sys
import tempfile
import textwrap
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
QUOTED = re.compile(r'\\?"(SUIKODEN_[A-Z0-9_]+)\\?"')
TOKEN = re.compile(r"suikoden_switch::([A-Z0-9_]+)\b")
GENERATED = {"suikoden5_switches.inc", "suikoden5_switch_list.inc", "suikoden5_switch.h"}


def registry():
    return json.loads((ROOT / "runtime" / "switches.json").read_text(encoding="utf-8"))["switches"]


def code_files():
    files = [p for p in (ROOT / "runtime").rglob("*") if p.suffix in {".cpp", ".h"} and p.name not in GENERATED]
    return files + sorted((ROOT / "tools" / "cmake").glob("*.cmake")) + sorted((ROOT / "tools" / "cmake").glob("*.h"))


def quoted_in_code():
    """Switch names written as string literals (raw getenv and the like) in runtime code and patches."""
    found = {}
    for path in code_files():
        for name in QUOTED.findall(path.read_text(encoding="utf-8", errors="replace")):
            found.setdefault(name, str(path.relative_to(ROOT)))
    return found


def names_in_code():
    """Switch names the code reads: string literals and the reader's suikoden_switch:: constants."""
    found = quoted_in_code()
    for path in code_files():
        for short in TOKEN.findall(path.read_text(encoding="utf-8", errors="replace")):
            found.setdefault("SUIKODEN_" + short, str(path.relative_to(ROOT)))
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

    def test_non_debug_switches_use_the_reader(self):
        # Player, experimental and system switches are read with suikodenSwitch(suikoden_switch::NAME)
        # (runtime/suikoden5_switch.h), never as a string: a typo then fails to compile.
        tiers = {e["name"]: e["tier"] for e in registry()}
        raw = {n: where for n, where in quoted_in_code().items() if tiers.get(n, "debug") != "debug"}
        self.assertEqual(raw, {}, "read these through runtime/suikoden5_switch.h")

    def test_switch_values_are_not_tested_for_null(self):
        # suikodenSwitch() returns "" when a switch is unset, never null (unlike std::getenv): a
        # pointer test is always true. The quit dialog answered "keep playing" by itself after
        # 1.5 s that way (DEVLOG "Text-to-speech", the quit dialog). Test v[0] or use
        # suikodenSwitchSet/Is/Int.
        call = r"suikodenSwitch\(suikoden_switch::\w+\)"
        patterns = [
            re.compile(r"if \(const char \*\w+ = " + call + r"\)"),   # if (const char *v = ...)
            re.compile(call + r"\s*(&&|\|\||\?)"),                     # suikodenSwitch(X) && ...
        ]
        # if (const char *v = ...; v) or ...; v && <something that never reads v>)
        declared = re.compile(r"if \(const char \*(\w+) = " + call + r";\s*\1\s*(\)|&&(.*))")
        found = []
        for path in code_files():
            for n, line in enumerate(path.read_text(encoding="utf-8", errors="replace").splitlines(), 1):
                d = declared.search(line)
                if d and d.group(3) is not None and re.search(r"\b" + d.group(1) + r"\b", d.group(3)):
                    d = None
                if d or any(p.search(line) for p in patterns):
                    found.append(f"{path.relative_to(ROOT)}:{n}: {line.strip()}")
        self.assertEqual(found, [], "a switch value is never null: test its first character")

    def test_player_docs_name_only_player_facing_switches(self):
        tiers = {e["name"]: e["tier"] for e in registry()}
        docs = [ROOT / "README.md"] + sorted((ROOT / "docs" / "release-notes").glob("*.md"))
        wrong = {(d.name, n) for d in docs for n in re.findall(r"SUIKODEN_[A-Z0-9_]+", d.read_text(encoding="utf-8"))
                 if tiers.get(n) not in {"player", "experimental"}}
        self.assertEqual(wrong, set(), "player documents mention debug, system or unknown switches")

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

    def test_graphics_preset_matches_the_setup_window(self):
        # PC Settings > Graphics preset and the setup window's presets must write the same values.
        preset = next(e for e in registry() if e["name"] == "SUIKODEN_GRAPHICS_PRESET")["setting"]["presets"]
        source = (ROOT / "launcher" / "FalenaSetup" / "SettingsIni.cs").read_text(encoding="utf-8")
        blocks = dict(re.findall(r'(Preset\.\w+|_) => new Dictionary<string, string>\s*\{(.*?)\}', source, re.S))
        setup = {key: dict(re.findall(r'\["(SUIKODEN_[A-Z0-9_]+)"\]\s*=\s*"([^"]*)"', blocks[block]))
                 for key, block in (("original", "Preset.Original"), ("smooth", "Preset.Smooth"), ("", "_"))}
        self.assertEqual(preset, setup)

    def test_setup_and_play_scripts_use_no_debug_switch(self):
        # Player builds read debug switches as unset (FALENA_DEV), so nothing players run may rely on one.
        tiers = {e["name"]: e["tier"] for e in registry()}
        files = list((ROOT / "launcher" / "FalenaSetup").glob("*.cs")) + [ROOT / "tools" / "play.ps1", ROOT / "setup.ps1",
                                                                         ROOT / "recomplauncher.json"]
        debug = {(p.name, n) for p in files for n in re.findall(r"SUIKODEN_[A-Z0-9_]+", p.read_text(encoding="utf-8"))
                 if tiers.get(n) == "debug"}
        self.assertEqual(debug, set())

    @unittest.skipUnless(shutil.which("g++"), "needs g++")
    def test_player_builds_ignore_debug_switches(self):
        # The reader returns "" for a debug switch unless FALENA_DEV is defined (tools/build-windows.ps1 -Dev).
        program = textwrap.dedent("""
            #include "suikoden5_switch.h"
            #include <cstdio>
            #include <cstdlib>
            int main() {
                setenv("SUIKODEN_FPS_DETAIL", "0", 1);  // debug
                setenv("SUIKODEN_FPS60", "1", 1);       // player
                std::printf("%s|%s\\n", suikodenSwitch(suikoden_switch::FPS_DETAIL), suikodenSwitch(suikoden_switch::FPS60));
            }
        """)
        with tempfile.TemporaryDirectory() as tmp:
            source = Path(tmp) / "reader.cpp"
            source.write_text(program)
            outputs = {}
            for label, flags in (("player", []), ("dev", ["-DFALENA_DEV=1"])):
                exe = Path(tmp) / label
                subprocess.run(["g++", "-std=c++17", *flags, "-I", str(ROOT / "runtime"), str(source), "-o", str(exe)],
                               check=True, capture_output=True)
                outputs[label] = subprocess.run([str(exe)], capture_output=True, text=True, check=True).stdout.strip()
        self.assertEqual(outputs, {"player": "|1", "dev": "0|1"})

    def test_setup_and_play_scripts_use_declared_switches(self):
        declared = {e["name"] for e in registry()}
        files = list((ROOT / "launcher" / "FalenaSetup").glob("*.cs")) + [ROOT / "tools" / "play.ps1"]
        unknown = set()
        for path in files:
            unknown |= set(re.findall(r"SUIKODEN_[A-Z0-9_]+", path.read_text(encoding="utf-8"))) - declared
        self.assertEqual(unknown, set())


if __name__ == "__main__":
    unittest.main()
