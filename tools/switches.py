#!/usr/bin/env python3
"""The switch registry (runtime/switches.json; ROADMAP section 5, DEVLOG "Switch registry").

Every SUIKODEN_* switch the runtime reads is declared once in runtime/switches.json with its
tier. The player tier carries what PC Settings, settings.ini and RecompLauncher show. This script
writes the files derived from it:

  runtime/suikoden5_switches.inc   the PC Settings model (included by runtime/suikoden5_menu.cpp)
  runtime/suikoden5_switch_list.inc  one constant per switch for the reader (runtime/suikoden5_switch.h)
  recomplauncher.json              its "settings" list (the rest of the manifest is kept)
  docs/SWITCHES.md                 every switch by tier, for developers

  tools/switches.py            regenerate (and rewrite switches.json in its canonical layout)
  tools/switches.py --check    exit 1 when a generated file differs (tests/test_switches.py)
"""
from __future__ import annotations

import json
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
REGISTRY = ROOT / "runtime" / "switches.json"
INC = ROOT / "runtime" / "suikoden5_switches.inc"
NAMES = ROOT / "runtime" / "suikoden5_switch_list.inc"
MANIFEST = ROOT / "recomplauncher.json"
DOC = ROOT / "docs" / "SWITCHES.md"

TIERS = {
    "player": "PC Settings, settings.ini and RecompLauncher",
    "experimental": "settings.ini only; not shown in any menu",
    "system": "set by the setup, the launcher, play.ps1 or tests",
    "debug": "developer diagnostics and workarounds",
}
LIVE = {"Restart", "ScreenShading", "WindowMode", "WindowSize", "Upscale", "ShowFps", "Interpolation",
        "BattleSpeed", "Prompts", "Colours", "ColourBlind", "AutoSave", "Speech", "SpeechRate", "GameVolume", "Preset",
        "PauseBackground", "AutoAdvance"}
# A "Preset" setting (Graphics preset) writes other player settings instead of its own line: "presets"
# maps each choice value to {switch: value}; the one choice without an entry is "Custom", shown when
# the members match no preset (runtime/suikoden5_menu.cpp).


def load() -> dict:
    return json.loads(REGISTRY.read_text(encoding="utf-8"))


def validate(reg: dict) -> list[str]:
    errors, seen = [], set()
    for e in reg["switches"]:
        name = e.get("name", "")
        if not name.startswith("SUIKODEN_") or name in seen:
            errors.append(f"bad or repeated name {name!r}")
        seen.add(name)
        if e.get("tier") not in TIERS:
            errors.append(f"{name}: unknown tier {e.get('tier')!r}")
        for old in e.get("aliases", []):
            if not old.startswith("SUIKODEN_") or old in seen:
                errors.append(f"{name}: bad or repeated alias {old!r}")
            seen.add(old)
        s = e.get("setting")
        if (e.get("tier") == "player") != (s is not None):
            errors.append(f"{name}: a 'setting' block goes with the player tier, and only there")
        if s:
            for key in ("group", "label", "choices", "live"):
                if key not in s:
                    errors.append(f"{name}: setting without {key}")
            if s.get("live") not in LIVE:
                errors.append(f"{name}: live must be one of {sorted(LIVE)}")
            values = [c[1] for c in s.get("choices", [])]
            if values.count("") != 1 or len(set(values)) != len(values):
                errors.append(f"{name}: choices need distinct values and exactly one default (\"\")")
            if s.get("requires") and s["requires"] not in seen | {x["name"] for x in reg["switches"]}:
                errors.append(f"{name}: requires an undeclared switch")
            if s.get("page", True) is not True and s.get("page") is not False:
                errors.append(f"{name}: page is true or false")
            if "launcher" in s and s.get("requires"):
                errors.append(f"{name}: a switch that needs another one is not offered in the launcher")
            if (s.get("live") == "Preset") != ("presets" in s):
                errors.append(f"{name}: a Preset setting has presets, and only it")
    choices = {e["name"]: {c[1] for c in e["setting"]["choices"]} for e in reg["switches"] if e.get("setting")}
    for e in reg["switches"]:
        presets = e.get("setting", {}).get("presets")
        if not presets:
            continue
        values = [c[1] for c in e["setting"]["choices"]]
        if len([v for v in values if v not in presets]) != 1 or any(v not in values for v in presets):
            errors.append(f"{e['name']}: every choice but one (Custom) needs a preset")
        members = {tuple(sorted(m)) for m in presets.values()}
        if len(members) != 1:
            errors.append(f"{e['name']}: every preset sets the same switches")
        for preset in presets.values():
            for member, value in preset.items():
                if member not in choices or value not in choices[member]:
                    errors.append(f"{e['name']}: {member}={value!r} is not a player setting's choice")
    return errors


def c_string(text: str) -> str:
    return json.dumps(text, ensure_ascii=False)


def render_inc(reg: dict) -> str:
    lines = [
        "// Generated by tools/switches.py from runtime/switches.json: do not edit.",
        "// The PC Settings model, in page order (runtime/suikoden5_menu.cpp builds g_items from it).",
    ]
    for e in reg["switches"]:
        s = e.get("setting")
        if not s:
            continue
        presets = s.get("presets", {})

        def sets(value):
            if not presets:
                return ""
            if value not in presets:
                return ", nullptr"
            return ", " + c_string(";".join(f"{k}={v}" for k, v in presets[value].items()))
        choices = ", ".join(f"{{{c_string(label)}, {c_string(value)}{sets(value)}}}" for label, value in s["choices"])
        requires = c_string(s["requires"]) if s.get("requires") else "nullptr"
        page = "true" if s.get("page", True) else "false"
        lines.append(f"{{{c_string(s['group'])}, {c_string(s['label'])}, {c_string(e['name'])}, {{{choices}}}, "
                     f"Live::{s['live']}, {requires}, {page}}},")
    return "\n".join(lines) + "\n"


def render_names(reg: dict) -> str:
    lines = [
        "// Generated by tools/switches.py from runtime/switches.json: do not edit.",
        "// One constant per switch, read with suikodenSwitch(suikoden_switch::NAME) (runtime/suikoden5_switch.h).",
    ]
    for e in sorted(reg["switches"], key=lambda x: x["name"]):
        short = e["name"][len("SUIKODEN_"):]
        lines.append(f'inline constexpr Switch {short}{{"{e["name"]}", Tier::{e["tier"].capitalize()}}};')
    # Old names of renamed switches ("aliases" in the registry): settings.ini lines and variables
    # under an old name still count (runtime/suikoden5_settings.cpp).
    pairs = [(old, e["name"]) for e in reg["switches"] for old in e.get("aliases", [])]
    lines.append("inline constexpr Alias kAliases[] = {" + "".join(f'{{"{o}", "{n}"}}, ' for o, n in pairs)
                 + '{nullptr, nullptr}};')
    return "\n".join(lines) + "\n"


def launcher_settings(reg: dict) -> list[dict]:
    out = []
    for e in reg["switches"]:
        s = e.get("setting")
        if not s or "launcher" not in s:
            continue
        lau = s["launcher"]
        item = {"id": lau["id"], "label": s["label"], "group": s["group"]}
        if lau.get("help"):
            item["help"] = lau["help"]
        if lau.get("advanced"):
            item["advanced"] = True
        if "presets" in s:  # the launcher sets the members; "Custom" is no choice there
            item["choices"] = [{"label": label, "set": dict(s["presets"][value])}
                               for label, value in s["choices"] if value in s["presets"]]
            item["defaults"] = {k: "" for k in s["presets"][""]}
        else:
            item["choices"] = [{"label": label, "set": {e["name"]: value}} for label, value in s["choices"]]
            item["defaults"] = {e["name"]: ""}
        out.append(item)
    return out


def compact_json(value, indent: int = 0, width: int = 100) -> str:
    """JSON with short objects and lists kept on one line (as recomplauncher.json is written by hand)."""
    flat = json.dumps(value, ensure_ascii=False, separators=(", ", ": "))
    if not isinstance(value, (dict, list)) or len(flat) + indent <= width:
        return flat
    pad, inner = " " * indent, " " * (indent + 2)
    if isinstance(value, dict):
        items = [f"{inner}{json.dumps(k, ensure_ascii=False)}: {compact_json(v, indent + 2, width)}" for k, v in value.items()]
        return "{\n" + ",\n".join(items) + "\n" + pad + "}"
    items = [inner + compact_json(v, indent + 2, width) for v in value]
    return "[\n" + ",\n".join(items) + "\n" + pad + "]"


def render_manifest(reg: dict) -> str:
    manifest = json.loads(MANIFEST.read_text(encoding="utf-8"))
    manifest["settings"] = launcher_settings(reg)
    return compact_json(manifest) + "\n"


def render_doc(reg: dict) -> str:
    out = ["# Runtime switches", "",
           "Generated by `tools/switches.py` from `runtime/switches.json`: edit the registry, not this file.",
           "Every `SUIKODEN_*` environment variable or settings.ini key the game reads, by tier "
           "(ROADMAP section 5).", ""]
    for tier, meaning in TIERS.items():
        entries = [e for e in reg["switches"] if e["tier"] == tier]
        out += [f"## {tier.capitalize()} ({len(entries)}): {meaning}", ""]
        if tier == "player":
            out += ["| Switch | PC Settings | Values (first = default) | About |", "| --- | --- | --- | --- |"]
            for e in entries:
                s = e["setting"]
                values = ", ".join(f"{label} (`{value or 'unset'}`)" for label, value in s["choices"])
                place = f"{s['group']} > {s['label']}" + (f" (with `{s['requires']}=1`)" if s.get("requires") else "")
                if s.get("page") is False:
                    place += " (launcher and F1 menu; not on the PC Settings page)"
                if s.get("presets"):
                    values = ", ".join(f"{label} ({', '.join(f'`{k}={v}`' for k, v in s['presets'][value].items()) or 'defaults'})"
                                       if value in s["presets"] else f"{label} (none of these)" for label, value in s["choices"])
                out.append(f"| `{e['name']}` | {place} | {values} | {e['about']} |")
        else:
            out += ["| Switch | About |", "| --- | --- |"]
            for e in sorted(entries, key=lambda x: x["name"]):
                out.append(f"| `{e['name']}` | {e['about'] or '(not described yet)'} |")
        out.append("")
    return "\n".join(out)


def render_registry(reg: dict) -> str:
    # One switch per line, a player's setting block spread over a few lines: easy to edit and diff.
    lines = ["{", f' "$comment": {c_string(reg["$comment"])},', ' "switches": [']
    entries = []
    for e in reg["switches"]:
        if "setting" not in e:
            entries.append("  " + json.dumps(e, ensure_ascii=False))
            continue
        head = {k: v for k, v in e.items() if k != "setting"}
        s = e["setting"]
        inner = [f'    "{k}": {json.dumps(v, ensure_ascii=False)}' for k, v in s.items()]
        entries.append("  " + json.dumps(head, ensure_ascii=False)[:-1] + ', "setting": {\n' + ",\n".join(inner) + "\n  }}")
    lines.append(",\n".join(entries))
    lines += [" ]", "}"]
    return "\n".join(lines) + "\n"


def outputs(reg: dict) -> dict[Path, str]:
    return {REGISTRY: render_registry(reg), INC: render_inc(reg), NAMES: render_names(reg), MANIFEST: render_manifest(reg), DOC: render_doc(reg)}


def main(argv: list[str]) -> int:
    reg = load()
    errors = validate(reg)
    if errors:
        print("\n".join(errors), file=sys.stderr)
        return 1
    stale = []
    for path, text in outputs(reg).items():
        current = path.read_text(encoding="utf-8") if path.exists() else None
        if current == text:
            continue
        if "--check" in argv:
            stale.append(str(path.relative_to(ROOT)))
        else:
            path.write_text(text, encoding="utf-8", newline="\n")
            print(f"wrote {path.relative_to(ROOT)}")
    if stale:
        print("out of date (run tools/switches.py): " + ", ".join(stale), file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
