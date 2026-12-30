#!/usr/bin/env python3
"""Case of the transmitter: Seeed XIAO ESP32-C6 without pin headers, U.FL whip antenna, magnet in the bottom.

    python transmitter_case.py   ->  ../stl/transmitter_{tub,lid}.stl, ../transmitter_case.step

Frame: x = 0 at the board's antenna end, +x towards USB; y = 0..17.78 across the board; z = 0 is the magnet side.
Assembly: plug the antenna in, wind its cable once round the magnet boss, push the USB shell into its opening, press the
other end down until both arms click, press the antenna's thin sleeve into the mast, press the lid on.
The board outline and connector positions come from Seeed's KiCad files. Estimated from photos: antenna, U.FL plug, tape.
"""
import sys
from pathlib import Path
import cadquery as cq

HERE = Path(__file__).resolve().parent.parent
BL, BW, BR = 20.955, 17.78, 1.905          # board
MAG_D, MAG_H = 10.0, 5.0                   # magnet
POCKET_D, POCKET_H = 10.8, 5.4             # 10.3 was too tight in print; the roof of the pocket is a bridge and sags 0.1-0.2 mm
WALL, FLOOR = 1.6, 1.6
ZB = POCKET_H + 0.8 + 1.2                  # underside of the board: roof 0.8, room for solder 1.2
HEAD = 4.8                                 # above a 1.6 mm board
ZT = ZB + 1.6 + HEAD                       # top of the walls
LID = 1.6
X0, X1 = -9.0, BL + 0.3                    # inside, along the board
Y0, Y1 = -1.9, BW + 1.9                    # inside, across
BOSS = (12.0, BW / 2)
SLEEVE_D, MOUTH = 3.0, 2.4                 # antenna's thin sleeve, about 2.8 mm
MAST = (X0 + SLEEVE_D / 2 + 0.2, 5.0)
MAST_TOP = ZT + LID + 8
ARM_X = (4.8, 7.8)
USB_Z = ZB + 1.3 + 1.63                    # middle of the USB shell for a board between 1.0 and 1.6 mm


def box(x0, x1, y0, y1, z0, z1):
    return cq.Workplane("XY").box(x1 - x0, y1 - y0, z1 - z0, centered=False).translate((x0, y0, z0))


def cyl(x, y, d, z0, z1):
    return cq.Workplane("XY").center(x, y).circle(d / 2).extrude(z1 - z0).translate((0, 0, z0))


def outline(g=0.0, z0=0.0, z1=1.6):
    """Board outline, grown by g."""
    return box(-g, BL + g, -g, BW + g, z0, z1).edges("|Z").fillet(BR + g)


def outer(z0, z1):
    return box(X0 - WALL, X1 + WALL, Y0 - WALL, Y1 + WALL, z0, z1).edges("|Z").fillet(3)


def plug_recess():
    w, h = 13.6, 8.2                       # moulded body of the USB-C plug
    return box(X1 + 0.9, X1 + WALL + 1, BW / 2 - w / 2, BW / 2 + w / 2, USB_Z - h / 2, USB_Z + h / 2).edges("|X").fillet(2.5)


def groove(x0, x1, y, z, r):
    return cq.Workplane("YZ").center(y, z).circle(r).extrude(x1 - x0).translate((x0, 0, 0))


LIPS = [(-5.5, 2.5), (11.5, 19.5)]
ZL = ZT - 1.7                              # height of the lid's catches


def tub():
    s = outer(0, ZT).faces("<Z").edges().chamfer(0.5)
    s = s.cut(box(X0, X1, Y0, Y1, FLOOR, ZT + 1).edges("|Z").fillet(1.4))
    # magnet boss, with rests for the board on top
    s = s.union(cyl(*BOSS, POCKET_D + 3.2, FLOOR - .1, POCKET_H + 0.8))
    for dx in (-4.2, 4.2):
        for dy in (-3.6, 3.6):
            s = s.union(cyl(BOSS[0] + dx, BOSS[1] + dy, 2.0, POCKET_H, ZB))
    s = s.cut(cyl(*BOSS, POCKET_D, -1, POCKET_H))
    s = s.cut(cq.Workplane("XY").center(*BOSS).circle(POCKET_D / 2 + 0.4).workplane(offset=0.4).circle(POCKET_D / 2).loft())
    # rests under the USB end, stops and rests at the antenna end
    for y0, y1 in ((0.6, 3.4), (BW - 3.4, BW - 0.6)):
        s = s.union(box(BL - 1.2, X1 + .1, y0, y1, FLOOR - .1, ZB))
    for y0, y1 in ((-0.3, 2.3), (BW - 2.3, BW + 0.3)):
        s = s.union(box(-2.0, 1.2, y0, y1, FLOOR - .1, ZB)).union(box(-2.0, 1.2, y0, y1, ZB - .1, ZB + 1.3).cut(outline(0.45, ZB, ZB + 9)))
    # two spring arms with hooks
    p = [(-1.05, FLOOR - .1), (-0.15, FLOOR - .1), (-0.15, ZB + 1.15), (0.5, ZB + 1.8), (0.5, ZB + 2.05), (-0.45, ZB + 3.3), (-1.05, ZB + 3.3)]
    arm = cq.Workplane("YZ").polyline(p).close().extrude(ARM_X[1] - ARM_X[0]).translate((ARM_X[0], 0, 0))
    root = cq.Workplane("YZ").polyline([(-1.45, FLOOR - .1), (0.25, FLOOR - .1), (-0.15, FLOOR + .4), (-1.05, FLOOR + .4)]).close().extrude(ARM_X[1] - ARM_X[0]).translate((ARM_X[0], 0, 0))
    arm = arm.union(root)
    s = s.union(arm).union(arm.mirror("XZ").translate((0, BW, 0)))
    # USB: opening for the shell, recess for the plug
    s = s.cut(box(X1 - .5, X1 + 3, BW / 2 - 4.75, BW / 2 + 4.75, ZB + 0.9, ZB + 5.4).edges("|X").fillet(1.2)).cut(plug_recess())
    # antenna mast: a tube that is open towards the board
    mx, my = MAST
    r = SLEEVE_D / 2 + 1.3
    m = cyl(mx, my, 2 * r, FLOOR - .1, MAST_TOP).union(box(X0 - WALL, mx, my - r, my + r, FLOOR - .1, MAST_TOP - 3))
    m = m.union(cq.Workplane("XZ").polyline([(X0 - WALL, MAST_TOP - 3.01), (mx, MAST_TOP - 3.01), (mx, MAST_TOP)]).close().extrude(-2 * r).translate((0, my - r, 0)))
    m = m.intersect(box(X0 - WALL, 0, -50, 50, 0, 60))
    s = s.union(m)
    s = s.cut(cyl(mx, my, SLEEVE_D, FLOOR + 5.0, 60))
    s = s.cut(box(mx, mx + 5, my - MOUTH / 2, my + MOUTH / 2, FLOOR + 5.0, 60))
    s = s.cut(cq.Workplane("XY").polyline([(mx + 1.6, my - MOUTH / 2), (mx + 1.6, my + MOUTH / 2), (mx + 3.2, my + 2.4), (mx + 3.2, my - 2.4)]).close().extrude(60).translate((0, 0, FLOOR + 5.0)))
    s = s.cut(box(mx - 1, mx + 5, my - 3, my + 3, FLOOR, FLOOR + 5.0))       # the cable turns here, below the mast
    # catches for the lid and a slot to lever it off
    for a, b in LIPS:
        for y in (Y0 + .15, Y1 - .15):
            s = s.cut(groove(a - .5, b + .5, y, ZL, 0.65))
    s = s.cut(box(X1 - 14, X1 - 6, Y0 - WALL - 1, Y0 - WALL + 0.8, ZT - 0.9, ZT + 1))
    return s


def lid():
    s = outer(ZT, ZT + LID).faces(">Z").edges().chamfer(0.5)
    mx, my = MAST
    r = SLEEVE_D / 2 + 1.3 + 0.25
    s = s.cut(cyl(mx, my, 2 * r, 0, 60)).cut(box(-30, mx, my - r, my + r, 0, 60))
    for a, b in LIPS:
        for y, d in ((Y0 + .15, 1), (Y1 - .15, -1)):
            y0, y1 = sorted((y, y + d * 1.2))
            s = s.union(box(a, b, y0, y1, ZT - 3, ZT + .1)).union(groove(a + .5, b - .5, y + d * .15, ZL, 0.6).intersect(box(a, b, min(y - .5, y1), max(y + .5, y1), 0, 60)))
    # posts that keep the board down, and a rib over the USB shell
    for y0, y1 in ((0.2, 1.6), (BW - 1.6, BW - 0.2)):
        s = s.union(box(9, 12, y0, y1, ZB + 1.6 + 0.2, ZT + .1))
    s = s.union(box(BL - 4, BL - 2.6, BW / 2 - 3.5, BW / 2 + 3.5, ZB + 1.6 + 3.3 + 0.2, ZT + .1))
    for x in (5.5, 8.5, 11.5):
        s = s.cut(box(x - .7, x + .7, BW / 2 - 4.5, BW / 2 + 4.5, ZT - .5, ZT + 3).edges("|Z").fillet(.6))
    for y in (2.27, BW - 2.27):
        s = s.cut(cyl(BL - 1.1, y, 2.0, ZT - 1, ZT + 3))        # RESET and BOOT, with a paper clip
    return s.cut(plug_recess())


def parts(t=1.6):
    """Models for the overlap check, for a board of thickness t."""
    z = ZB + t
    P = {"board": outline(0, ZB, z)}
    P["usb"] = box(BL - 6.0, BL + 1.35, BW / 2 - 4.47, BW / 2 + 4.47, z, z + 3.26).edges("|X").fillet(1.2)
    P["usb plug"] = box(X1 + 1.0, X1 + 20, BW / 2 - 6.25, BW / 2 + 6.25, z + 1.63 - 3.3, z + 1.63 + 3.3).edges("|X").fillet(2)
    P["shield"] = box(3.2, 13.6, 3.6, 15.7, z, z + 2.6)
    P["ceramic antenna"] = box(0.3, 2.0, 3.1, 8.5, z, z + 1.2)
    P["ufl plug"] = box(-3.4, 3.1, 13.2 - 1.6, 13.2 + 1.6, z + 0.3, z + 2.6)
    P["buttons"] = box(BL - 2.6, BL - .1, 0.9, 3.6, z, z + 1.6).union(box(BL - 2.6, BL - .1, BW - 3.6, BW - .9, z, z + 1.6))
    b = None
    for x in (2.5, 17.8, 15.2):            # solder on the pads next to the corners, above and below
        for y in (0.9, BW - 0.9):
            c = cyl(x, y, 2.0, ZB - 0.9, z + 0.9)
            b = c if b is None else b.union(c)
    P["solder"] = b.cut(outline(0, ZB, z))
    P["magnet"] = cyl(*BOSS, MAG_D, 0.1, 0.1 + MAG_H)
    zs = FLOOR + 5.2
    mx, my = MAST
    P["antenna"] = cyl(mx, my, 2.8, zs, zs + 18).union(cyl(mx, my, 4.3, zs + 18, zs + 34)).union(cyl(mx, my, 1.6, zs + 34, zs + 38))
    # one turn of the cable round the boss
    rc = POCKET_D / 2 + 1.6 + 0.8
    P["cable turn"] = cq.Workplane("XZ").center(BOSS[0] + rc, 3.2).circle(0.6).revolve(360, (-rc, 0, 0), (-rc, 1, 0)).translate((0, BOSS[1], 0))
    return P


def main():
    T, L = tub(), lid()
    ok = True
    for n, s in (("tub", T), ("lid", L)):
        v = s.val()
        k = len(s.solids().vals())
        b = v.BoundingBox()
        print(f"{n}: solids {k}, valid {v.isValid()}, {b.xlen:.1f} x {b.ylen:.1f} x {b.zlen:.1f} mm, {s.combine().val().Volume()/1000*1.24:.1f} g solid")
        ok &= k == 1 and v.isValid()
    def ov(a, b):
        r = a.intersect(b)
        return sum(x.Volume() for x in r.solids().vals()) if r.solids().vals() else 0
    print("tub/lid overlap %.3f mm3" % ov(T, L))
    for t in (1.0, 1.6):
        P = parts(t)
        N = list(P)
        hit = [(f"{c}/{n}", ov(s, P[n])) for c, s in (("tub", T), ("lid", L)) for n in N]
        hit += [(f"{a}/{b}", ov(P[a], P[b])) for i, a in enumerate(N) for b in N[i + 1:]]
        print(f"board {t} mm, overlaps:", {k: round(v, 3) for k, v in hit if v > 0.001} or "none")
    if "--check" in sys.argv:
        return
    (HERE / "stl").mkdir(exist_ok=True)
    put = lambda s: s.translate((-(X0 + X1) / 2, -(Y0 + Y1) / 2, 0))
    cq.exporters.export(put(T), str(HERE / "stl/transmitter_tub.stl"), tolerance=0.02, angularTolerance=0.15)
    flat = L.rotate((0, 0, 0), (1, 0, 0), 180).translate((0, 0, ZT + LID)).translate((-(X0 + X1) / 2, (Y0 + Y1) / 2, 0))
    cq.exporters.export(flat, str(HERE / "stl/transmitter_lid.stl"), tolerance=0.02, angularTolerance=0.15)
    a = cq.Assembly().add(T, name="tub", color=cq.Color(.55, .55, .56)).add(L, name="lid", color=cq.Color(.65, .65, .66))
    a.export(str(HERE / "transmitter_case.step"))
    sys.exit(0 if ok else "not one valid solid per part")


if __name__ == "__main__":
    main()
