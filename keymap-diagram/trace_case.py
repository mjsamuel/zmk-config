"""Traces hardware/case into case.json. Only needed again if the case changes.

Needs shapely. Everything is in millimetres on the left half, seen from above with y going down.
"""

import json
import struct
from pathlib import Path

from shapely import affinity
from shapely.geometry import Polygon, box
from shapely.ops import unary_union

HERE = Path(__file__).parent
CASE = HERE.parent / "hardware" / "case"

# Moves the bottom half of the case onto the top half, which was exported somewhere else.
BOTTOM_TO_TOP = (-165, 148.89)
WALL = 3  # Thickness of the wall around the controller.
CAP = (17.5, 16.5)

# Middles of the key holes in left_top.stl: five columns of three, 17 apart, then the thumb keys.
COLUMNS = [(-109.4, 17.7), (-91.4, 29.7), (-73.4, 35.6), (-55.4, 29.1), (-37.4, 26.7)]
THUMBS = [(-45.5, -25, 15), (-26.9, -32.7, 30)]


def seen_from_above(path):
    data = path.read_bytes()
    triangles = []
    for i in range(struct.unpack("<I", data[80:84])[0]):
        x1, y1, _, x2, y2, _, x3, y3, _ = struct.unpack("<9f", data[84 + 50 * i + 12 : 84 + 50 * i + 48])
        triangle = Polygon([(x1, y1), (x2, y2), (x3, y3)])
        if triangle.area > 1e-6:
            triangles.append(triangle)
    return largest(unary_union(triangles).buffer(0.02).buffer(-0.02))


def largest(shape):
    return max(getattr(shape, "geoms", [shape]), key=lambda part: part.area)


def points(shape):
    return [[round(x, 2), round(-y, 2)] for x, y in list(shape.simplify(0.03).exterior.coords)[:-1]]


outline = affinity.translate(Polygon(seen_from_above(CASE / "left_bottom_magsafe_cutout.stl").exterior), *BOTTOM_TO_TOP)
keys = [(x, y - 17 * row, 0) for row in range(3) for x, y in COLUMNS] + THUMBS

w, h = CAP
caps = [
    affinity.translate(affinity.rotate(box(-w / 2, -h / 2, w / 2, h / 2), -turn, origin=(0, 0)), x, y)
    for x, y, turn in keys
]
# The dark gap around the keycaps.
wells = unary_union([cap.buffer(0.35, join_style="mitre") for cap in caps])

# The space the controller and the screen sit in: right of the keys, inside the wall.
bay = outline.buffer(-WALL).intersection(box(-28.2, -31, 0, 25.6))
bay = largest(bay.difference(wells.buffer(0.1, join_style="mitre"))).buffer(-0.8).buffer(0.8)

case = {
    "cap": CAP,
    "keys": [[x, round(-y, 2), turn] for x, y, turn in keys],
    "outline": points(outline),
    "wells": [points(part) for part in getattr(wells, "geoms", [wells])],
    "bay": points(bay),
}
(HERE / "case.json").write_text(
    "{\n" + ",\n".join(f'  "{name}": {json.dumps(value)}' for name, value in case.items()) + "\n}\n"
)
