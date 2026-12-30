#!/usr/bin/env python3
"""Template of the carrier board of the receiver: same outline, thickness and 2.54 mm grid as the real board.

Use: test fit of the pin sockets and screw terminals, outline for cutting, guide for the drill. The side with the text is the
component side; the copper is on the other side. Run: python pcb_template.py -> stl/pcb_template.stl (needs CadQuery)
"""
import sys
import cadquery as cq
import receiver_case as r
from receiver_case import cyl_z, box

TH = 1.6
D_GRID, D_SOCKET, D_TERM, D_SCREW = 1.1, 1.3, 1.6, 2.9      # printed holes come out about 0.1 to 0.2 mm smaller


def holes():
    sock = [(r.GRID_X + 10 * r.G * i, r.GRID_Y + r.G * k) for i in (0, 1) for k in range(22)]
    term = [(r.TERM_X, r.GRID_Y + 2 * r.G * k) for k in range(3 * r.TERM_N)]
    used = {(round(x, 2), round(y, 2)) for x, y in sock + term}
    grid = [(r.GRID_X + r.G * i, r.GRID_Y + r.G * k) for i in range(15) for k in range(-1, 24)]
    grid = [p for p in grid if (round(p[0], 2), round(p[1], 2)) not in used and all((p[0] - x) ** 2 + (p[1] - y) ** 2 > 2 for x, y in r.PCB_SCREWS)]
    return grid, sock, term


def template():
    a, b, c, d = r.PCB
    s = box(a, b, c, d, 0, TH)
    grid, sock, term = holes()
    e = r.G / 2
    lines = None
    for x0, x1, y0, y1 in [(r.GRID_X + 10 * r.G * i - e, r.GRID_X + 10 * r.G * i + e, r.GRID_Y - e, r.GRID_Y + 21.5 * r.G) for i in (0, 1)] + [(r.TERM_X - e, r.TERM_X + e, r.GRID_Y - e + 6 * r.G * i, r.GRID_Y + 4.5 * r.G + 6 * r.G * i) for i in range(r.TERM_N)]:
        q = box(x0 - .25, x1 + .25, y0 - .25, y1 + .25, TH - .4, TH + 1).cut(box(x0 + .25, x1 - .25, y0 + .25, y1 - .25, 0, TH + 2))
        lines = q if lines is None else lines.union(q)
    s = s.cut(lines)
    m = r.GRID_X + 5 * r.G
    for t, y, h in (("USB", r.GRID_Y + 17.5 * r.G, 8), ("ANT", r.GRID_Y + 4.5 * r.G, 8)):
        s = s.cut(cq.Workplane("XY", origin=(m, y, TH - .6)).text(t, h, 2, kind="bold", combine=False))
    for pts, dia in ((grid, D_GRID), (sock, D_SOCKET), (term, D_TERM), (r.PCB_SCREWS, D_SCREW)):
        s = s.cut(cq.Workplane("XY").workplane(offset=-1).pushPoints(pts).circle(dia / 2).extrude(TH + 2))
    return s, (grid, sock, term)


if __name__ == "__main__":
    s, (g, k, t) = template(); b = s.val().BoundingBox()
    print("solids", s.solids().size(), "valid", s.val().isValid(), "%.2f x %.2f x %.2f" % (b.xlen, b.ylen, b.zlen), "holes: grid", len(g), "sockets", len(k), "terminals", len(t), "screws", len(r.PCB_SCREWS))
    cq.exporters.export(s.translate((-b.xmin, -b.ymin, 0)), "stl/pcb_template.stl", tolerance=0.02, angularTolerance=0.2)
