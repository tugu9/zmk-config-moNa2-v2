#!/usr/bin/env python3
"""Generate a moNa2 keymap cheatsheet (HTML) straight from config/mona2.keymap.

Usage: gen.py <path/to/mona2.keymap> <out.html>   (scripts/cheatsheet/render.sh wraps this and makes the JPEG)
"""
import re, sys, html

src = open(sys.argv[1]).read()
out = sys.argv[2]

# strip comments
body = re.sub(r"/\*.*?\*/", "", src, flags=re.S)
body = re.sub(r"//[^\n]*", "", body)

layers = []
for m in re.finditer(r"ZMK_LAYER\((\w+),(.*?)\n\)", body, flags=re.S):
    name, content = m.group(1), m.group(2)
    content = content.split("\n,")[0]  # drop sensor bindings
    toks = content.split()
    binds, cur = [], None
    for t in toks:
        if t.startswith("&") or t == "___":
            if cur: binds.append(cur)
            cur = [t]
        else:
            cur.append(t)
    if cur: binds.append(cur)
    assert len(binds) == 42, (name, len(binds))
    layers.append((name, binds))

LAYER_IDX = {"DEF": 0, "NAV": 1, "FUN": 2, "NUM": 3, "HYM": 4, "SYM": 5, "SYS": 6, "PTR": 7}

KEY = {
    "SQT": "'", "COMMA": ",", "DOT": ".", "SLASH": "/", "FSLH": "/", "SEMI": ";", "COLON": ":",
    "LBKT": "[", "RBKT": "]", "LBRC": "{", "RBRC": "}", "LPAR": "(", "RPAR": ")", "LT": "<", "GT": ">",
    "GRAVE": "`", "TILDE": "~", "HASH": "#", "AMPS": "&", "PIPE": "|", "CARET": "^", "EXCL": "!",
    "UNDER": "_", "EQUAL": "=", "KP_EQUAL": "=", "DLLR": "$", "AT": "@", "PRCNT": "%", "QMARK": "?",
    "ASTRK": "*", "PLUS": "+", "BSLH": "\\", "MINUS": "-", "DQT": "\"",
    "SPACE": "Space", "TAB": "Tab", "ENTER": "Enter", "BSPC": "Bksp", "DEL": "Del", "ESC": "Esc",
    "LEFT": "←", "RIGHT": "→", "UP": "↑", "DOWN": "↓", "CLCK": "Caps", "INS": "Ins",
    "HOME": "Home", "END": "End", "PG_UP": "PgUp", "PG_DN": "PgDn",
    "LGUI": "Super", "RGUI": "Super", "LALT": "Alt", "RALT": "AltGr", "LCTRL": "Ctrl", "RCTRL": "Ctrl",
    "LSHFT": "Shift", "RSHFT": "Shift",
    "LC(BSPC)": "Ctrl+Bksp",
}
LAYER_TAPS = ("&lt", "&ltl", "&ltr", "&ltt")  # stock + achordion layer-taps
LAYER_NAME = {"NAV": "Nav", "FUN": "Fn", "NUM": "Num", "HYM": "Sym 2", "SYM": "Sym", "SYS": "System", "PTR": "Mouse"}

def kc(c):
    if c in KEY: return KEY[c]
    if re.fullmatch(r"N\d", c): return c[1]
    return c

def label(b):
    """-> (tap, hold, cls)"""
    n = b[0]
    if n == "___": return ("", "", "trans")
    if n == "&none": return ("", "", "none")
    if n == "&kp": return (kc(b[1]), "", "")
    if n in ("&hml", "&hmr"): return (kc(b[2]), kc(b[1]), "hrm")
    if n in LAYER_TAPS: return (kc(b[2]), LAYER_NAME[b[1]], "lt lt-" + b[1].lower())
    if n == "&sk": return (kc(b[1]), "", "sk")
    if n == "&mkp": return ({"LCLK": "Left", "MCLK": "Mid", "RCLK": "Right"}[b[1]], "click", "mouse")
    if n == "&bt":
        if b[1] == "BT_SEL": return (f"BT {b[2]}", "", "bt")
        if b[1] == "BT_CLR": return ("BT clr", "this", "bt danger")
        if b[1] == "BT_CLR_ALL": return ("BT clr", "all", "bt danger")
    if n == "&out":
        return ({"OUT_USB": "USB", "OUT_BLE": "BT", "OUT_TOG": "USB/BT"}[b[1]], "out", "out")
    if n == "&bootloader": return ("Boot", "", "boot")
    if n == "&sys_reset": return ("Reset", "", "reset")
    if n == "&caps_word": return ("Caps Word", "", "")
    if n == "&clr_all": return ("CLR ALL", "hold 3s", "bt danger")
    if n == "&ind_bat": return ("Batt", "LED", "led")
    if n == "&ind_con": return ("Conn", "LED", "led")
    return (" ".join(b), "", "")

# grid positions (keymap-drawer moNa2 grid, unit = 56px)
COLS = [0,1,2,3,4, 8,9,10,11,12,
        0,1,2,3,4, 7,8,9,10,11,12,
        0,1,2,3,4,5, 7,8,9,10,11,12,
        0,1,2,3,4,5, 7,8, 12]
ROWS = [0]*10 + [1]*11 + [2]*12 + [3]*9

# which default-layer key activates each layer
ACTIVATOR = {}
for i, b in enumerate(layers[0][1]):
    if b[0] in LAYER_TAPS: ACTIVATOR.setdefault(LAYER_IDX[b[1]], []).append(i)

META = [
    ("Base", "Always on", "Tap for the letter, hold for the modifier or layer shown underneath."),
    ("Nav", "Hold Space", "Arrows and paging on the right. Trackball scrolls while this layer is held."),
    ("Fn", "Hold Tab", "Function keys laid out like a numpad. Backspace becomes Delete."),
    ("Num", "Hold Backspace", "Numpad on the left hand."),
    ("Sym 2", "Hold Enter", "Shifted number-row symbols, numpad layout."),
    ("Sym", "Hold G or H", "Programming symbols on both hands."),
    ("System", "Hold Esc", "Bluetooth profiles, USB / Bluetooth output, LED status checks, bootloader and reset."),
    ("Mouse", "Hold V", "Mouse buttons for the trackball."),
]

def board(li, big=False):
    name, binds = layers[li]
    u = 64 if big else 46
    g = 5 if big else 4
    w, h = 13 * u, 4 * u
    act = set(ACTIVATOR.get(li, []))
    parts = [f'<div class="board" style="width:{w}px;height:{h}px">']
    for i, b in enumerate(binds):
        tap, hold, cls = label(b)
        if i in act:
            cls += " held"
            tap, hold = "HOLD", ""
        if li != 0 and cls.startswith("trans") and i not in act:
            # show the base-layer key faintly so the layer is easy to place
            btap = label(layers[0][1][i])[0]
            tap = btap
        x, y = COLS[i] * u, ROWS[i] * u
        t = html.escape(tap)
        size = ""
        if len(tap) >= 3: size = " m"
        if len(tap) >= 5: size = " small"
        if len(tap) >= 7: size = " tiny"
        hh = f'<span class="h">{html.escape(hold)}</span>' if hold else ""
        parts.append(f'<div class="k {cls}" style="left:{x}px;top:{y}px;width:{u-g}px;height:{u-g}px">'
                     f'<span class="t{size}">{t}</span>{hh}</div>')
    parts.append("</div>")
    return "".join(parts)

layer_cards = []
for li in range(1, 8):
    title, how, desc = META[li]
    layer_cards.append(f'''<section class="card c{li}">
      <header><h2>{title}</h2><span class="how">{how}</span></header>
      <p>{desc}</p>{board(li)}</section>''')

base_title, _, base_desc = META[0]

# output-select row, only when the System layer has &out keys
OUT_ROW = ""
_sys = layers[LAYER_IDX["SYS"]][1]
_out = {b[1]: i for i, b in enumerate(_sys) if b[0] == "&out"}
if "OUT_USB" in _out and "OUT_BLE" in _out:
    _letter = lambda i: label(layers[0][1][i])[0]
    OUT_ROW = (f'<tr><td>Output</td><td>Hold <kbd>Esc</kbd> + <kbd>{_letter(_out["OUT_USB"])}</kbd> = USB (wired computer), '
               f'<kbd>{_letter(_out["OUT_BLE"])}</kbd> = Bluetooth (current profile). Cable stays in and charging; the choice is remembered</td></tr>')

# hold-tap timing straight from the homerow-mod behavior (&hml)
hml = re.search(r"hml: hml \{(.*?)\};", body, flags=re.S).group(1)
TERM = re.search(r"tapping-term-ms = <(\d+)>", hml).group(1)
QUICK = re.search(r"quick-tap-ms = <(\d+)>", hml).group(1)
ACH = re.search(r"achordion-timeout-ms = <(\d+)>", hml).group(1)

page = f'''<!doctype html><html><head><meta charset="utf-8">
<link rel="stylesheet" href="https://fonts.googleapis.com/css2?family=IBM+Plex+Mono:wght@400;600&family=IBM+Plex+Sans:wght@400;500;600;700&display=swap">
<style>
:root {{
  --bg:#f3f4f1; --surface:#ffffff; --fg:#1b211e; --muted:#6a736e; --line:#d3d9d5; --key:#eceeec;
  --hrm:#2f6fd6; --hrm-soft:#dfe9fb; --lt:#0f8a6a; --lt-soft:#d9f1e8; --sk:#8a5a00; --sk-soft:#fbefd2;
  --held:#c2410c; --held-soft:#fde3d4; --danger:#b42318; --danger-soft:#fbe0dd; --boot-soft:#fde3d4;
}}
* {{ box-sizing:border-box }}
body {{ margin:0; background:var(--bg); color:var(--fg); font-family:"IBM Plex Sans",sans-serif; }}
.page {{ width:2800px; padding:56px 64px 48px; display:grid; gap:32px; }}
.top {{ display:flex; justify-content:space-between; align-items:flex-end; gap:40px; }}
h1 {{ margin:0; font-size:44px; font-weight:700; letter-spacing:-.01em }}
.sub {{ color:var(--muted); font-size:19px; margin-top:6px }}
.legend {{ display:flex; gap:22px; font-size:16px; color:var(--muted); flex-wrap:wrap; justify-content:flex-end; max-width:1100px }}
.legend span {{ display:inline-flex; align-items:center; gap:8px }}
.sw {{ width:20px; height:20px; border-radius:5px; border:2px solid; display:inline-block }}
.row1 {{ display:grid; grid-template-columns:auto 1fr; gap:32px; align-items:stretch }}
.card {{ background:var(--surface); border:1px solid var(--line); border-radius:14px; padding:22px 24px 24px; display:grid; gap:10px; align-content:start; justify-items:start }}
.card header {{ display:flex; align-items:baseline; gap:14px; }}
.card h2 {{ margin:0; font-size:26px; font-weight:700 }}
.how {{ font-family:"IBM Plex Mono",monospace; font-size:16px; font-weight:600; color:var(--held); background:var(--held-soft); padding:3px 10px; border-radius:6px }}
.card p {{ margin:0 0 6px; color:var(--muted); font-size:16px }}
.grid {{ display:grid; grid-template-columns:repeat(4, auto); gap:28px; justify-content:space-between }}
.board {{ position:relative; }}
.k {{ position:absolute; background:var(--key); border:1px solid var(--line); border-radius:8px;
      display:flex; flex-direction:column; align-items:center; justify-content:center; gap:1px; text-align:center; line-height:1.1 }}
.k .t {{ font-family:"IBM Plex Mono",monospace; font-weight:600; font-size:17px }}
.big .k .t {{ font-size:22px }}
.k .t.m {{ font-size:13px }} .big .k .t.m {{ font-size:18px }}
.k .t.small {{ font-size:11px }} .big .k .t.small {{ font-size:15px }}
.k .t.tiny {{ font-size:9px }} .big .k .t.tiny {{ font-size:12px }}
.k .h {{ font-size:10px; font-weight:600; text-transform:uppercase; letter-spacing:.04em; color:var(--muted) }}
.big .k .h {{ font-size:12px }}
.k.trans {{ background:transparent; border-style:dashed; }}
.k.trans .t {{ color:#b9c0bc; font-weight:400 }}
.k.hrm {{ background:var(--hrm-soft); border-color:var(--hrm) }} .k.hrm .h {{ color:var(--hrm) }}
.k.lt {{ background:var(--lt-soft); border-color:var(--lt) }} .k.lt .h {{ color:var(--lt) }}
.k.sk {{ background:var(--sk-soft); border-color:var(--sk) }} .k.sk .h {{ color:var(--sk) }}
.k.held {{ background:var(--held); border-color:var(--held) }} .k.held .t {{ color:#fff; font-size:14px; letter-spacing:.06em }}
.k.boot {{ background:var(--boot-soft); border-color:var(--held) }} .k.boot .t {{ color:var(--held) }}
.k.reset, .k.danger {{ background:var(--danger-soft); border-color:var(--danger) }} .k.reset .t, .k.danger .t {{ color:var(--danger) }}
.k.bt {{ border-color:#7c8fb3 }}
.k.out {{ background:#ece6f8; border-color:#6b4fbb }} .k.out .t {{ color:#4b3391 }} .k.out .h {{ color:#6b4fbb }}
.k.led {{ background:#e6f4f1; border-color:#2a9d8f }} .k.led .t {{ color:#1f7a6f }} .k.led .h {{ color:#2a9d8f }}
.k.mouse {{ background:var(--hrm-soft); border-color:var(--hrm) }}
.k.held {{ background:var(--held) !important; border-color:var(--held) !important }} .k.held .t {{ color:#fff !important; font-size:11px !important; letter-spacing:.06em }} .big .k.held .t {{ font-size:13px !important }}
.side {{ display:grid; grid-template-columns:repeat(3, 1fr); gap:24px; align-items:stretch }}
.side h3 {{ margin:0 0 8px; font-size:20px }}
.side .card {{ gap:6px }}
table {{ border-collapse:collapse; font-size:17px; width:100% }}
td {{ padding:7px 0; border-top:1px solid var(--line); vertical-align:top }}
tr:first-child td {{ border-top:0 }}
td:first-child {{ font-family:"IBM Plex Mono",monospace; font-weight:600; white-space:nowrap; padding-right:22px }}
td:last-child {{ color:var(--muted) }}
kbd {{ font-family:"IBM Plex Mono",monospace; background:var(--key); border:1px solid var(--line); border-radius:5px; padding:1px 7px; font-size:15px; color:var(--fg) }}
.foot {{ color:var(--muted); font-size:14px; display:flex; justify-content:space-between }}
</style></head><body><div class="page">
  <div class="top">
    <div><h1>moNa2 keymap</h1><div class="sub">tugu-keymap branch · 8 layers · home-row mods · trackball + scroll encoder</div></div>
    <div class="legend">
      <span><i class="sw" style="background:var(--hrm-soft);border-color:var(--hrm)"></i>Home-row mod (tap / hold)</span>
      <span><i class="sw" style="background:var(--lt-soft);border-color:var(--lt)"></i>Layer key (tap / hold)</span>
      <span><i class="sw" style="background:var(--sk-soft);border-color:var(--sk)"></i>One-shot modifier</span>
      <span><i class="sw" style="background:var(--held);border-color:var(--held)"></i>Key you hold to get here</span>
      <span><i class="sw" style="border-style:dashed;border-color:#b9c0bc"></i>Same as base (grey text)</span>
    </div>
  </div>

  <div class="row1">
    <section class="card big">
      <header><h2>{base_title}</h2><span class="how" style="color:var(--lt);background:var(--lt-soft)">Default</span></header>
      <p>{base_desc}</p>{board(0, big=True)}
    </section>
    <div class="side">
      <section class="card"><h3>Combos (press together)</h3><table>
        <tr><td><kbd>W</kbd> + <kbd>E</kbd></td><td>Esc</td></tr>
        <tr><td><kbd>E</kbd> + <kbd>I</kbd></td><td>Caps Word (capitalizes until a non-letter key)</td></tr>
        <tr><td><kbd>I</kbd> + <kbd>O</kbd></td><td>Ctrl+Backspace (delete word)</td></tr>
        <tr><td>30 ms</td><td>Both keys must go down within this window</td></tr>
        <tr><td>150 ms idle</td><td>Only fire after a short pause in typing, so rolls don't trigger them</td></tr>
      </table></section>
      <section class="card"><h3>Timing</h3><table>
        <tr><td>Hold {TERM} ms</td><td>Home-row and layer keys switch to their hold action, or sooner if another key is tapped while held</td></tr>
        <tr><td>Tap, then hold</td><td>Within {QUICK} ms: repeats the tap key (e.g. <kbd>Bksp</kbd><kbd>Bksp</kbd>… or <kbd>jjjj</kbd>)</td></tr>
        <tr><td>Same hand</td><td>A home-row mod becomes a modifier only with the opposite hand or a thumb; same hand types both letters. Same-hand mods (D+F = Ctrl+Shift) still work. Decided within {ACH} ms.</td></tr>
        <tr><td>Thumbs</td><td>Thumb layer keys skip the same-hand check: thumb + any key reaches the layer</td></tr>
      </table></section>
      <section class="card"><h3>Trackball &amp; encoder</h3><table>
        <tr><td>Trackball</td><td>Moves the pointer on every layer</td></tr>
        <tr><td>Hold Space</td><td>Trackball scrolls instead (Nav layer)</td></tr>
        <tr><td>Hold V</td><td>Mouse layer: <kbd>J</kbd> left · <kbd>K</kbd> middle · <kbd>L</kbd> right click</td></tr>
        <tr><td>Left encoder</td><td>Scrolls up / down (configurable in DYA Studio)</td></tr>
      </table></section>
    </div>
  </div>

  <div class="grid">{"".join(layer_cards)}
    <section class="card" style="justify-items:stretch">
      <header><h2>System &amp; flashing</h2></header>
      <table>
        <tr><td>Left half</td><td>Hold <kbd>Esc</kbd> + <kbd>Tab</kbd>, then drop <kbd>mona2_l.uf2</kbd> on the XIAO-SENSE drive</td></tr>
        <tr><td>Right half</td><td>Hold <kbd>Esc</kbd> + <kbd>Enter</kbd>, then drop <kbd>mona2_r-pmw3610.uf2</kbd></td></tr>
        <tr><td>Fallback</td><td>Double-press the reset button on the XIAO board</td></tr>
        <tr><td>Reset</td><td>Hold <kbd>Esc</kbd> + <kbd>Space</kbd> (left) or <kbd>Bksp</kbd> (right) restarts that half, no flashing</td></tr>
        <tr><td>Bluetooth</td><td>Hold <kbd>Esc</kbd> + <kbd>Y U I O P</kbd> = profiles 0–4. <kbd>Esc</kbd> + <kbd>/</kbd> clears the current one</td></tr>
        {OUT_ROW}
        <tr><td>Clear all</td><td>Hold right <kbd>Esc</kbd> and hold <kbd>Q</kbd> for 3 s: wipes every profile</td></tr>
        <tr><td>Battery</td><td>Hold <kbd>Esc</kbd> + <kbd>B</kbd>: each half blinks green &gt;30%, yellow 20–30%, red &lt;20%</td></tr>
        <tr><td>Connection</td><td>Hold <kbd>Esc</kbd> + <kbd>C</kbd>: blue connected, yellow pairing, red disconnected</td></tr>
      </table>
    </section>
  </div>
  <div class="foot"><span>Generated from config/mona2.keymap</span><span>Key positions follow the keymap-drawer grid, not the exact physical stagger</span></div>
</div></body></html>'''

open(out, "w").write(page)
print("ok", [l[0] for l in layers])
