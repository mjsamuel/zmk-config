"""Draws each layer of the keymap as the keyboard itself, into images/ and the README.

keymap-drawer reads the keymap, and everything from there on is ours. The shape of the case comes
from case.json, and the screens from the nice!view's own drawing code. On the first layer the
screens move, with an animation inside the image itself, as an image in a README can't run a script.
Text is drawn as outlines, because such an image can't load a font either.

The draw-keymap workflow runs this after a push. To run it yourself, with a C compiler installed:

    pip install -r keymap-diagram/requirements.txt
    python keymap-diagram/draw.py
"""

import json
import re
import subprocess
import tempfile
from html import escape
from pathlib import Path

import yaml
from fontTools.misc.transform import Transform
from fontTools.pens.svgPathPen import SVGPathPen
from fontTools.pens.transformPen import TransformPen
from fontTools.ttLib import TTFont

HERE = Path(__file__).parent
ROOT = HERE.parent
KEYMAP = ROOT / "config" / "urchin.keymap"
SCREEN_CODE = ROOT / "modules" / "nice-view-blob" / "boards" / "shields" / "nice_view_blob" / "src"
README = ROOT / "README.md"
IMAGES = HERE / "images"

CASE = json.loads((HERE / "case.json").read_text())

WIDTH = 836  # Pixels, about as wide as a README gets.
SCALE = 3.3  # Pixels in a millimetre.
APART = 3  # Millimetres each half is moved away from the middle.
MARGIN = 4

THEMES = {
    "light": dict(
        case="#f4f5f6", edge="#b4bbc3", well="#a9b0b8", board="#15181c", board_edge="#15181c",
        cap="#e4e7ea", top="#ffffff", ink="#14181d", hold="#59636e",
        held_cap="#14181d", held_top="#2a3038", held_ink="#ffffff", combo="#14181d", combo_ink="#ffffff",
    ),
    "dark": dict(
        case="#2a3038", edge="#444d58", well="#171b21", board="#0b0e12", board_edge="#444d58",
        cap="#3a424d", top="#48515d", ink="#f3f5f7", hold="#b9c2cc",
        held_cap="#f3f5f7", held_top="#ffffff", held_ink="#14181d", combo="#f3f5f7", combo_ink="#14181d",
    ),
}  # fmt: skip

# Icons are lines in a 16 by 16 box.
SPEAKER = "M2.5 6.2h2.4L8.2 3.2v9.6L4.9 9.8H2.5z"
SUN = "M8 5.2a2.8 2.8 0 1 0 0 5.6a2.8 2.8 0 1 0 0-5.6"
ICONS = {
    "shift": "M8 2.5L13.5 8.3H10.6V13H5.4V8.3H2.5z",
    "control": "M3.5 9.5L8 5l4.5 4.5",
    "option": "M2 4h3.6l4.8 8H14M9.6 4H14",
    "command": "M6 6H4.3A1.8 1.8 0 1 1 6 4.3V11.7A1.8 1.8 0 1 1 4.3 10H11.7A1.8 1.8 0 1 1 10 11.7V4.3A1.8 1.8 0 1 1 11.7 6H6",
    "hyper": "M8 2v12M2.8 5l10.4 6M13.2 5L2.8 11",
    "return": "M13 3.5V9H3.5M6.5 6L3.5 9l3 3",
    "space": "M2.5 7v3.5h11V7",
    "backspace": "M5.8 3.8H14v8.4H5.8L2 8zM8 6.3l3.4 3.4M11.4 6.3L8 9.7",
    "tab": "M2 8h9M8 5l3 3-3 3M13.8 4v8",
    "up": "M8 13V3M4 7l4-4 4 4",
    "down": "M8 3v10M4 9l4 4 4-4",
    "left": "M13 8H3M7 4L3 8l4 4",
    "right": "M3 8h10M9 4l4 4-4 4",
    "lock": "M3.5 7.3h9v6h-9zM5.4 7.3V5.2a2.6 2.6 0 0 1 5.2 0v2.1",
    "mute": SPEAKER + "M10.8 6.3l3 3.4M13.8 6.3l-3 3.4",
    "quieter": SPEAKER + "M10.5 8h3.4",
    "louder": SPEAKER + "M10.4 8h3.8M12.3 6.1v3.8",
    "play": "M2.5 3.8v8.4L8.2 8zM10.8 4v8M13.6 4v8",
    "dimmer": SUN + "M8 2.6v.1M8 13.3v.1M2.6 8h.1M13.3 8h.1M4.2 4.2l.1.1M11.8 11.8l.1.1M11.8 4.2l.1.1M4.2 11.8l.1.1",
    "brighter": SUN + "M8 1v1.6M8 13.4V15M1 8h1.6M13.4 8H15M3.1 3.1l1.1 1.1M11.8 11.8l1.1 1.1M12.9 3.1l-1.1 1.1M4.2 11.8l-1.1 1.1",
    "bluetooth": "M5 5.2l6 5.4L8 13.4V2.6l3 2.8-6 5.4",
    "cross": "M5 5l6 6M11 5l-6 6",
}

# What keymap-drawer calls things, and the icon for each. Anything else is written out.
MODIFIERS = {
    "LSHFT": "shift", "RSHFT": "shift", "LSHIFT": "shift", "RSHIFT": "shift", "Sft": "shift",
    "LCTRL": "control", "RCTRL": "control", "Ctl": "control",
    "LALT": "option", "RALT": "option", "Alt": "option", "AltGr": "option",
    "LGUI": "command", "RGUI": "command", "Gui": "command",
}  # fmt: skip
NAMES = MODIFIERS | {
    "RET": "return", "ENTER": "return", "SPACE": "space", "BSPC": "backspace", "TAB": "tab",
    "UP": "up", "DOWN": "down", "LEFT": "left", "RIGHT": "right", "&quick_lock": "lock",
    "MUTE": "mute", "VOL DN": "quieter", "VOL UP": "louder", "PLAY PAUSE": "play",
    "BRI DEC": "dimmer", "BRI DN": "dimmer", "BRI INC": "brighter", "BRI UP": "brighter",
}  # fmt: skip

# Small characters sit too high or too low by themselves. Shares of their size: down, and larger.
NUDGES = {
    "*": (0.16, 1.15), "^": (0.16, 1.15), "`": (0.24, 1.15), "'": (0.2, 1.15), '"': (0.2, 1.15),
    ",": (-0.16, 1.1), ".": (-0.2, 1.1), "_": (-0.2, 1.1),
}  # fmt: skip


def number(value):
    return f"{value:.2f}".rstrip("0").rstrip(".")


class Font:
    def __init__(self, path):
        font = TTFont(path)
        self.glyphs = font.getGlyphSet()
        self.names = font.getBestCmap()
        self.unit = 1 / font["head"].unitsPerEm

    def _glyph(self, character):
        return self.glyphs[self.names.get(ord(character), ".notdef")]

    def width(self, text, size):
        return sum(self._glyph(c).width for c in text) * self.unit * size

    def draw(self, text, x, y, size, colour):
        """Text with its middle at x and its baseline at y."""
        pen = SVGPathPen(self.glyphs, number)
        scale = size * self.unit
        x -= self.width(text, size) / 2
        for character in text:
            glyph = self._glyph(character)
            glyph.draw(TransformPen(pen, Transform(scale, 0, 0, -scale, x, y)))
            x += glyph.width * scale
        return f'<path d="{pen.getCommands()}" fill="{colour}"/>'


FONT = Font(HERE / "font" / "InstrumentSans-SemiBold.woff")


def draw_icon(name, x, y, size, colour, weight=1.6):
    return (
        f'<path d="{ICONS[name]}" transform="translate({number(x - size / 2)} {number(y - size / 2)}) '
        f'scale({number(size / 16)})" fill="none" stroke="{colour}" stroke-width="{weight}" '
        f'stroke-linecap="round" stroke-linejoin="round"/>'
    )


def spell(name):
    """A legend as a list of icons, as ("icon", name), and text, as ("text", characters)."""
    parts = re.split(r"(?<=[^+])\+(?=.)", name)
    if len(parts) > 1 and all(part in MODIFIERS for part in parts[:-1]):
        if {MODIFIERS.get(part) for part in parts} == {"shift", "control", "option", "command"}:
            return [("icon", "hyper")]
        return [piece for part in parts for piece in spell(part)]
    if name in NAMES:
        return [("icon", NAMES[name])]
    if name == "BT CLR":
        return [("icon", "bluetooth"), ("icon", "cross")]
    if name == "ESC":
        return [("text", "esc")]
    if len(name) > 1 and not re.fullmatch(r"F\d+", name):
        name = re.sub(r"[_\s]+", " ", name.lstrip("&")).strip().capitalize()
    return [("text", name)]


def draw_legend(pieces, x, y, size, room, colour, weight=1.6):
    """Icons and text side by side around x and y, made smaller if they need more than the room."""

    def size_of(piece):
        kind, value = piece
        if kind == "text" and len(value) > 1:
            return size * (0.86 if value == "esc" else 0.8)
        return size if len(pieces) == 1 else size * 0.9

    def width_of(piece):
        kind, value = piece
        return size_of(piece) if kind == "icon" else FONT.width(value, size_of(piece))

    gap = size * 0.04 if len(pieces) > 1 else 0
    total = sum(map(width_of, pieces)) + gap * (len(pieces) - 1)
    shrink = min(1, room / total)
    drawing = ""
    x -= total * shrink / 2
    for piece in pieces:
        kind, value = piece
        width, height = width_of(piece) * shrink, size_of(piece) * shrink
        if kind == "icon":
            drawing += draw_icon(value, x + width / 2, y, height, colour, weight)
        else:
            down, larger = NUDGES.get(value, (0, 1))
            middle = 0.29 if value == "esc" else 0.36
            drawing += FONT.draw(value, x + width / 2, y + height * (down + larger * middle), height * larger, colour)
        x += width + gap * shrink
    return drawing


def read_keymap():
    parsed = subprocess.run(["keymap", "parse", "-z", KEYMAP], check=True, stdout=subprocess.PIPE, text=True)
    keymap = yaml.safe_load(parsed.stdout)
    for name, keys in keymap["layers"].items():
        if len(keys) != len(CASE["keys"]) * 2:
            raise SystemExit(f"{name} has {len(keys)} keys, but the keyboard has {len(CASE['keys']) * 2}")
    return keymap


def read_key(key):
    """The tap and hold legends of a key, or None if it does nothing of its own on this layer."""
    if not isinstance(key, dict):
        key = {"t": key}
    tap, hold = str(key.get("t", "")), str(key.get("h", ""))
    if key.get("type") == "trans" or not tap + hold:
        return None
    if tap == "BT" and hold:
        return [("icon", "bluetooth"), ("text", hold)], None
    return spell(tap), spell(hold) if hold else None


def place(x, y, side):
    """From millimetres on the left half to pixels, on the left (-1) or right (1) half."""
    return WIDTH / 2 + side * (APART - x) * SCALE, MARGIN + (y - TOP) * SCALE


def key_places():
    """Where each key of the keymap is, in order: pixels, and how far it is turned."""
    left = CASE["keys"]
    places = []
    for start in range(0, len(left), 5):
        row = left[start : start + 5]
        places += [(*place(x, y, -1), turn) for x, y, turn in row]
        places += [(*place(x, y, 1), -turn) for x, y, turn in reversed(row)]
    return places


TOP = min(y for _, y in CASE["outline"])
HEIGHT = 2 * MARGIN + (max(y for _, y in CASE["outline"]) - TOP) * SCALE
KEYS = key_places()


def shape(points, side, fill, extra=""):
    path = "L".join(f"{number(x)} {number(y)}" for x, y in (place(*point, side) for point in points))
    return f'<path d="M{path}Z" fill="{fill}"{extra}/>'


def box(x, y, width, height, radius, fill, extra=""):
    return (
        f'<rect x="{number(x - width / 2)}" y="{number(y - height / 2)}" width="{number(width)}" '
        f'height="{number(height)}" rx="{radius}" fill="{fill}"{extra}/>'
    )


def build_screens(layers):
    """The picture on each half's screen for each layer, and the film. Pictures are rows of 0 and 1."""
    with tempfile.TemporaryDirectory() as folder:
        program = Path(folder) / "screen"
        code = [HERE / "screen.c", SCREEN_CODE / "blob_render.c"]
        subprocess.run(["cc", "-std=gnu11", "-O1", f"-I{SCREEN_CODE}", *code, "-o", program], check=True)

        def run(*arguments):
            result = subprocess.run([program, *arguments], check=True, stdout=subprocess.PIPE, text=True)
            return [picture.split() for picture in result.stdout.strip().split("\n\n")]

        screens = [[run(half, str(i), name)[0] for half in ("left", "right")] for i, name in enumerate(layers)]
        return screens, run("film")


def trace(rows, down=0):
    """The lit pixels as a path, in which a run of them is joined with the same run in the rows below."""
    path, running = "", {}
    for y, row in enumerate([*rows, ""], down):
        runs = {match.span() for match in re.finditer("1+", row)}
        for run in sorted(running.keys() - runs):
            start, end = run
            first = running.pop(run)
            path += f"M{start} {first}h{end - start}v{y - first}h{start - end}z"
        for run in runs - running.keys():
            running[run] = y
    return path


# The blobs are symmetrical both ways, so the film only holds the top left quarter, up to and
# including the middle. The rest is that quarter, reflected.
FILM_TOP, FILM_MIDDLE = 16, 87
FILM_ROWS = FILM_MIDDLE + 1 - FILM_TOP
FILM_COLUMNS = 35  # One more than half, so that no line shows where the reflections meet.
FILM_PITCH = FILM_ROWS + 8  # From one frame to the next, so that none shows at the edge of another.
FILM_STILL = 50  # The frame to show to people who prefer less motion.
FILM_FRAME_MS = 83  # As in screen.c.


def draw_film(frames):
    """All frames below each other in one shape, and the style that moves it along behind a window."""
    for frame in frames:
        blobs = frame[FILM_TOP : 2 * FILM_MIDDLE + 1 - FILM_TOP]
        if blobs != blobs[::-1] or any(row != row[::-1] for row in frame) or "1" in "".join(frame[:FILM_TOP]):
            raise SystemExit("The blobs are no longer symmetrical, which the moving screens rely on")
    if frames[0] != frames[-1]:
        raise SystemExit("The film doesn't end as it starts, so it would jump")
    path = "".join(
        trace([row[:FILM_COLUMNS] for row in frame[FILM_TOP : FILM_MIDDLE + 1]], FILM_TOP + i * FILM_PITCH)
        for i, frame in enumerate(frames)
    )
    return (
        "<style>"
        f".film{{animation:film {len(frames) * FILM_FRAME_MS}ms steps({len(frames)}) infinite}}"
        f"@keyframes film{{to{{transform:translateY(-{len(frames) * FILM_PITCH}px)}}}}"
        "@media (prefers-reduced-motion:reduce){"
        f".film{{animation:none;transform:translateY(-{FILM_STILL * FILM_PITCH}px)}}}}"
        "</style>"
        f'<defs><clipPath id="window"><rect y="{FILM_TOP}" width="{FILM_COLUMNS}" height="{FILM_ROWS}"/></clipPath>'
        f'<path id="film" d="{path}"/></defs>'
    )


def show_film(width):
    quarter = '<g clip-path="url(#window)"><use href="#film" class="film"/></g>'
    top = f'{quarter}<g transform="matrix(-1 0 0 1 {width} 0)">{quarter}</g>'
    return f'{top}<g transform="matrix(1 0 0 -1 0 {2 * FILM_MIDDLE + 1})">{top}</g>'


def draw_screen(rows, side, moving):
    bay = [x for x, _ in CASE["bay"]]
    x, top = place((min(bay) + max(bay)) / 2, -17.5, side)
    pixel = 25.2 / 160 * SCALE * 1.2  # A little larger than life, to be readable.
    width, height = len(rows[0]) * pixel, len(rows) * pixel
    # A moving screen only has its top row from the still picture.
    picture = f'<path d="{trace(rows[:FILM_TOP] if moving else rows)}"/>'
    if moving:
        picture += show_film(len(rows[0]))
    return box(x, top + height / 2, width + 9, height + 9, 3, "#000000", ' stroke="#3b434d"') + (
        f'<g transform="translate({number(x - width / 2)} {number(top)}) '
        f'scale({pixel:.4f})" fill="#e9eef0">{picture}</g>'
    )


def draw_key(key, base_key, theme):
    held = isinstance(key, dict) and key.get("type") == "held"
    width, height = (side * SCALE for side in CASE["cap"])
    room = width - 17
    prefix = "held_" if held else ""
    drawing = box(0, 0, width, height, 5, theme[prefix + "cap"])
    drawing += box(0, -1, width - 13, height - 12, 9, theme[prefix + "top"])

    legends = read_key(base_key if held else key)
    if legends and held:
        drawing += draw_legend(legends[0], 0, -1, 20, room, theme["held_ink"])
    elif legends:
        tap, hold = legends
        drawing += draw_legend(tap, 0, -8 if hold else -1, 20, room, theme["ink"])
        if hold:
            is_word = hold[0][0] == "text"
            drawing += draw_legend(hold, 0, 11.5, 15 if is_word else 12.5, room, theme["hold"], 1.7)
    return drawing


def draw_combo(combo, theme):
    places = [KEYS[i] for i in combo["p"]]
    x, y = (sum(place[axis] for place in places) / len(places) for axis in (0, 1))
    key = combo["k"]
    pieces = spell(str(key.get("t", "") if isinstance(key, dict) else key))
    small = len(pieces) == 1 and (pieces[0][0] == "icon" or len(pieces[0][1]) == 1)
    width = 18 if small else 26
    return box(x, y, width, 18, 9, theme["combo"], f' stroke="{theme["cap"]}" stroke-width="1.5"') + draw_legend(
        pieces, x, y, 12.5, width - 6, theme["combo_ink"], 1.9
    )


def draw_layer(name, keymap, screens, film, theme):
    layers = keymap["layers"]
    base = next(iter(layers.values()))
    drawing = draw_film(film) if film else ""
    for side, rows in zip((-1, 1), screens):
        drawing += shape(CASE["outline"], side, theme["case"], f' stroke="{theme["edge"]}" stroke-width="1.5"')
        drawing += shape(CASE["bay"], side, theme["board"], f' stroke="{theme["board_edge"]}"')
        for well in CASE["wells"]:
            drawing += shape(well, side, theme["well"])
        drawing += draw_screen(rows, side, bool(film))
    for (x, y, turn), key, base_key in zip(KEYS, layers[name], base):
        rotate = f" rotate({turn})" if turn else ""
        drawing += f'<g transform="translate({number(x)} {number(y)}){rotate}">{draw_key(key, base_key, theme)}</g>'
    for combo in keymap.get("combos", []):
        if name in combo.get("l", layers):
            drawing += draw_combo(combo, theme)
    title = escape(f"{name.capitalize()} layer")
    return (
        f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {WIDTH} {number(HEIGHT)}" width="{WIDTH}" '
        f'height="{number(HEIGHT)}" role="img"><title>{title}</title>{drawing}</svg>\n'
    )


def main():
    keymap = read_keymap()
    layers = list(keymap["layers"])
    files = {name: re.sub(r"[^a-z0-9]+", "-", name.lower()).strip("-") or "layer" for name in layers}
    if len(set(files.values())) < len(files):
        files = {name: f"{file}-{i}" for i, (name, file) in enumerate(files.items())}

    IMAGES.mkdir(exist_ok=True)
    for old in IMAGES.glob("*.svg"):
        old.unlink()
    pictures = []
    all_screens, film = build_screens(layers)
    for i, (name, screens) in enumerate(zip(layers, all_screens)):
        # Four moving keyboards on one page would be too much.
        moving = None if i else film
        for theme, colours in THEMES.items():
            (IMAGES / f"{files[name]}-{theme}.svg").write_text(draw_layer(name, keymap, screens, moving, colours))
        source = f"./{(IMAGES / files[name]).relative_to(ROOT).as_posix()}"
        pictures.append(
            f'<p>\n<picture>\n  <source media="(prefers-color-scheme: dark)" srcset="{source}-dark.svg">\n'
            f'  <img src="{source}-light.svg" alt="{escape(name.capitalize())} layer">\n</picture>\n</p>'
        )

    start, end = "<!-- keymap: drawn by keymap-diagram/draw.py -->", "<!-- /keymap -->"
    readme = README.read_text()
    if readme.count(start) != 1 or readme.count(end) != 1:
        raise SystemExit(f"README.md needs one {start} and one {end}")
    before, rest = readme.split(start)
    README.write_text(before + start + "\n" + "\n\n".join(pictures) + "\n" + end + rest.split(end)[1])


if __name__ == "__main__":
    main()
