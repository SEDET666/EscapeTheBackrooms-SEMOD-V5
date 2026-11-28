"""Static checks for the SEMOD Free source tree.

This intentionally does not import the removed Python UI. It is safe to run
on a clean build machine before Rust, MSVC, or WebView2 are installed.
"""

from __future__ import print_function

import json
import re
import sys
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
errors = []


def read(path):
    try:
        with path.open("r", encoding="utf-8") as stream:
            return stream.read()
    except Exception as exc:
        errors.append("{}: {}".format(path.relative_to(ROOT), exc))
        return ""


def load_json(path):
    try:
        return json.loads(read(path))
    except Exception as exc:
        errors.append("{}: invalid JSON: {}".format(path.relative_to(ROOT), exc))
        return {}


manifest_path = ROOT / "ui" / "data" / "native_feature_manifest.json"
manifest = load_json(manifest_path)
features = manifest.get("features", [])
expected_pages = {"players": 81, "maps": 19, "actors": 52, "other": 21, "mod_settings": 14}
actual_pages = {}
for feature in features:
    actual_pages[feature.get("page")] = actual_pages.get(feature.get("page"), 0) + 1
if len(features) != sum(expected_pages.values()) or manifest.get("count") != len(features):
    errors.append("unexpected feature count: {}".format(len(features)))
if actual_pages != expected_pages:
    errors.append("feature page counts must be {}, got {}".format(expected_pages, actual_pages))
commands = [feature.get("command") for feature in features]
if any(not command or not command.startswith("native.feature.") for command in commands):
    errors.append("every manifest command must start with native.feature.")
if len(commands) != len(set(commands)):
    errors.append("duplicate native feature command")

for relative in (
    "ui/data/legacy_widget_layout.json",
    "ui/data/map_order.json",
    "ui/data/native_feature_manifest.json",
    "ui/data/secommand_language.json",
    "ui/data/source_options.json",
    "src-tauri/Cargo.toml",
    "src-tauri/src/lib.rs",
    "src-tauri/src/main.rs",
    "src-tauri/tauri.conf.json",
    "src-tauri/capabilities/default.json",
    "dll/SEMOD4/PipeServer.cpp",
    "dll/SEMOD4/ReleaseVersion.rc",
    "ui/amse-codec.js",
):
    if not (ROOT / relative).is_file():
        errors.append("missing required source file: {}".format(relative))

rust = read(ROOT / "src-tauri" / "src" / "lib.rs")
pipe = read(ROOT / "dll" / "SEMOD4" / "PipeServer.cpp")
release_rc = read(ROOT / "dll" / "SEMOD4" / "ReleaseVersion.rc")
pipe_name = r"\\.\pipe\SEMOD_Free"
build_id = "SEMODFREE-20261127-5.23"
for text, token, label in (
    (rust, pipe_name, "Rust pipe name"),
    (pipe, pipe_name, "DLL pipe name"),
    (rust, build_id, "Rust build id"),
    (release_rc, build_id, "DLL build id"),
):
    if token not in text:
        errors.append("missing {}".format(label))
if "MAX_RESPONSE_FRAME: usize = 64 * 1024 * 1024" not in rust:
    errors.append("Rust response frame limit must preserve the 64 MiB catalog budget")
if "PeekNamedPipe" not in rust or "ReadFile timed out" not in rust:
    errors.append("Rust IPC read timeout guard is missing")
if "native_request" not in rust or "connect_dll" not in rust:
    errors.append("Tauri IPC commands are incomplete")

app_js = read(ROOT / "ui" / "app.js")
for token, label in (
    ("server.search", "server search UI"),
    ("filter_name", "server name filter mapping"),
    ("vehicle.drive.place", "vehicle placement UI"),
    ("music.play_all", "music UI"),
):
    if token not in app_js:
        errors.append("missing {}".format(label))

spinbox_specs = re.findall(
    r'\["WBP_[^"]+\.SpinBox[^"]*",\s*\["[^"]+"', app_js
)
if len(spinbox_specs) != 69:
    errors.append("Python parity requires 69 SpinBox runtime specs, got {}".format(len(spinbox_specs)))

line_block_match = re.search(
    r"const LINE_EDIT_BINDINGS = new Map\(\[(.*?)\]\);", app_js, re.DOTALL
)
line_bindings = re.findall(
    r'\["WBP_[^"]+\.EditableTextBox[^"]*",\s*"[^"]+"\]',
    line_block_match.group(1) if line_block_match else "",
)
if len(line_bindings) != 10:
    errors.append("Python parity requires 10 LineEdit runtime bindings, got {}".format(len(line_bindings)))

layout = load_json(ROOT / "ui" / "data" / "legacy_widget_layout.json")
runtime_classes = set()


def visit_layout(node):
    if isinstance(node, list):
        for child in node:
            visit_layout(child)
        return
    if not isinstance(node, dict):
        return
    if node.get("runtime_binding"):
        runtime_classes.add(str(node.get("class") or ""))
    visit_layout(node.get("children", []))


for sections in layout.get("pages", {}).values():
    for section in sections:
        visit_layout(section.get("body"))
expected_runtime_classes = {
    "TextBlock", "Button", "SpinBox", "ComboBoxString", "CheckBox"
}
missing_runtime_classes = expected_runtime_classes - runtime_classes
if missing_runtime_classes:
    errors.append("layout is missing expected runtime-bound classes: {}".format(sorted(missing_runtime_classes)))
for token, label in (
    ('kind: "label"', "TextBlock runtime registration"),
    ('kind: "button"', "Button runtime registration"),
    ('kind: "number"', "SpinBox runtime registration"),
    ('kind: "text"', "LineEdit runtime registration"),
    ('kind: "select"', "ComboBox runtime registration"),
    ('kind: "checkbox"', "CheckBox runtime registration"),
    ('shouldIgnoreStaleRuntimeValue', "stale runtime edit protection"),
    ('section.id === "WBP_ModSettings") body.append(createCustomHotkeyEditor())', "custom hotkey editor"),
    ('native.anticheat.clear_violation_logs', "embedded violation log clear action"),
    ('body.dataset.violationDialog = "1"', "embedded violation log dialog"),
    ('state.config.server_browser.filters', "server filter persistence"),
    ('seek.dataset.dragging', "music seek drag protection"),
    ('data.encoder_ready', "authoritative music encoder state"),
):
    if token not in app_js:
        errors.append("missing {}".format(label))

if app_js.count('"WBP_ModSettings.InputKeySelector') != 4:
    errors.append("all four Python InputKeySelector bindings must be present")

map_order = load_json(ROOT / "ui" / "data" / "map_order.json")
for name, expected in (("LevelCheat", 34), ("TunnelLevel", 45)):
    actual = map_order.index(name) if name in map_order else -1
    if actual != expected:
        errors.append("canonical map index {} must be {}, got {}".format(name, expected, actual))
if "SEMapCatalog.options(" not in app_js:
    errors.append("map selection must use the shared map catalog")
if 'src="amse-codec.js"' not in read(ROOT / "ui" / "index.html"):
    errors.append("the main UI must load the shared AMSE codec")

tauri_config = load_json(ROOT / "src-tauri" / "tauri.conf.json")
if tauri_config.get("identifier") != "top.sedet.semod.free":
    errors.append("Tauri identifier must be top.sedet.semod.free")
if tauri_config.get("build", {}).get("frontendDist") != "../ui":
    errors.append("Tauri frontendDist must point to ../ui")
if tauri_config.get("bundle", {}).get("windows", {}).get("webviewInstallMode", {}).get("type") != "downloadBootstrapper":
    errors.append("Tauri Windows bundle must bootstrap WebView2")
windows = {item.get("label"): item for item in tauri_config.get("app", {}).get("windows", [])}
for label, url in (("secommand", "secommand.html"), ("actor-card", "actor_card.html")):
    window = windows.get(label)
    if not window or window.get("url") != url or window.get("visible") is not False:
        errors.append("{} must be a pre-created hidden child window".format(label))
if "map-order" in windows:
    errors.append("map ordering must be an embedded main-window dialog, not a WebView window")
actor_card = windows.get("actor-card", {})
if actor_card.get("width") != 675 or actor_card.get("height") != 300 or actor_card.get("transparent") is not True:
    errors.append("Actor card must preserve the Python 675x300 transparent overlay")
for token, label in (
    ("GetAsyncKeyState", "configurable global hotkey polling"),
    ("configure_hotkeys", "hotkey configuration command"),
    ("set_hotkey_capture", "hotkey capture suspension"),
    ("control_values: Map<String, Value>", "persisted control values"),
    ("combo_state: Map<String, Value>", "persisted combo state"),
    ("#[serde(flatten)]", "unknown Python config preservation"),
):
    if token not in rust:
        errors.append("missing {}".format(label))

if any("map-editor" in label for label in windows):
    errors.append("the standalone map editor must be absent")

if errors:
    print("SEMOD Free static check failed")
    for error in errors:
        print("- {}".format(error))
    sys.exit(1)

print("SEMOD Free static check OK: {} features, pages={}".format(len(features), actual_pages))
