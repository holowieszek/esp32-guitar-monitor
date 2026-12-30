"""Belt-pack case of the guitar monitor receiver. Run: python receiver_case.py (needs CadQuery). All sizes in mm.

Axes of the inner space: X width (0..W), Y height (0 = bottom, H = top with jack, knob and switch), Z depth (0 = back, D = lid).
Parts are printed separately: tub, lid, clip. Sizes marked PHOTO were read from a photo and need a caliper check.
"""
import sys
import cadquery as cq

W, H, D = 73.0, 119.0, 24.0   # 9 mm beside the terminals for the wires
T = 2.4            # walls, back, lid
C = 0.3            # clearance


def box(x0, x1, y0, y1, z0, z1):
    return cq.Workplane("XY").box(x1 - x0, y1 - y0, z1 - z0, centered=False).translate((x0, y0, z0))


def cyl_z(x, y, z0, z1, d):
    return cq.Workplane("XY").circle(d / 2).extrude(z1 - z0).translate((x, y, z0))


def cyl_y(x, z, y0, y1, d):
    return cq.Workplane("XZ").circle(d / 2).extrude(-(y1 - y0)).translate((x, y0, z))


# ---- positions
SW_X, SW_Z = 8.5, D / 2                 # KCD1 15 x 21: opening 12.5 x 19.2 (seller data 12.5-13 x 19-19.2; body measured 11.6), 21 along Z
SW_W, SW_L = 12.5, 19.2
POT_X, POT_Z = 34.0, D / 2              # WH148 double: body 17, pins reach 16.5 from the axis (PHOTO), to -X
DAC_X0, DAC_Y1 = W - 23.0, H - 0.2          # Adafruit 6421: 22.92 x 35.56 (board file), jack to the top
DAC_Z = 14.5                            # lower side of its board; the soldered pin headers end 8.5 mm lower, above the charger
DAC_PINS_X = (DAC_X0 + 2.6, DAC_X0 + 20.38)     # two rows of 10 pins (official board model), soldered below the board
DAC_PINS_Y = [DAC_Y1 - 29.21 + 2.54 * k for k in range(10)]
PIN_PLASTIC, PIN_LEN = 2.5, 8.5         # header below the board: plastic, total length with pins (standard header, not measured)
JACK_X = DAC_X0 + 11.43
JACK_Z = DAC_Z + 3.87                   # axis of the jack in the official Adafruit model
TP_X, TP_Z = JACK_X, 1.6                # TP4056 USB-C 17.3 x 28, below the DAC
USB_Z = TP_Z + 1.6 + 1.6
LED_X, LED_Z, LED_D = 19.6, 18.6, 5.0   # 5 mm LED, flange 5.8 inside
MT_X, MT_Y1, MT_Z, MT_L, MT_W, MT_PCB = 18.2, 95.6, 3.0, 29.8, 16.6, 1.6   # MT3608 board only (photo on the cutting mat): left edge, top edge
# The caliper sizes 31.5 x 18 include the USB socket (1.8 to the left) and the trimmer screw (1.1 beyond the top edge).
MT_SCREW = (MT_X + 20.0, MT_Y1 - MT_W - 1.5)
# Carrier board on a 2.54 mm grid. Grid point (0, 0) = pin 1 of the left ESP32 socket. The screw posts (x 38.2, y 16.5 / 67.5) lie on
# grid points (5, 1) and (5, 21) within 0.1 mm. The board is cut half way between the holes: 15 x 25 holes, 38.1 x 63.5 mm.
G = 2.54
GRID_X, GRID_Y = 25.5, 14.06
PCB = (GRID_X - G / 2, GRID_X + 14.5 * G, GRID_Y - 1.5 * G, GRID_Y + 23.5 * G)
PCB_SUPPORT_X, PCB_SUPPORT_Y = (25.1, 62.1), (14.0, 70.0)      # supports in the tub printed on 2026-12-29
TERM_X, TERM_N = GRID_X + 13 * G, 4                            # screw terminals: 3 pins of 5.08 mm each, first pin in the row of GRID_Y
PCB_Z = 3.6
ESP_X0, ESP_Y0 = GRID_X - 1.3, GRID_Y - 1.83             # board 28 x 57, antenna 5.8 beyond it, towards the bottom
CELL_X, CELL_Y0, CELL_L = 11.3, 10.0, 66.6   # room for the cell with folded nickel tabs (Samsung 20R: 18.4 x 65)
CR_R, CR_T, CR_FLOOR, CR_TIP = 9.6, 1.4, 2.0, 25.0   # cradle (v2 for a cell wrapped in Kapton tape, v1 had 9.35): inner radius, arm, floor, arms end 25 degrees above the middle
CELL_Z = 0.2 + CR_FLOOR + CR_R
CR_POST = (CELL_X, 88.5, 7.4)           # screw post of the cradle
BMS_A = 48.0                            # protection strip glued to the cell, degrees above the middle, towards the board
LID_SCREWS = [(4.0, 3.4), (W - 4.0, 3.4)]
PCB_SCREWS = [(38.2, 16.5), (38.2, 67.5)]
CLIP_X, CLIP_W = W / 2, 26.0
CLIP_SCREWS = [(CLIP_X - 8, 101 - 6), (CLIP_X + 8, 101 - 6), (CLIP_X - 8, 60), (CLIP_X + 8, 60)]


def tub():
    outer = cq.Workplane("XY").box(W + 2 * T, H + 2 * T, D + T, centered=False).translate((-T, -T, -T))
    outer = outer.edges("|Z").fillet(5).faces("<Z").edges().fillet(1.6)
    s = outer.cut(cq.Workplane("XY").box(W, H, D + 1, centered=False).edges("|Z").fillet(2.6))
    # lid screws
    for x, y in LID_SCREWS:
        s = s.union(cyl_z(x, y, -0.5, D, 7.4).union(box(min(x, 0 if x < W / 2 else W), max(x, 0 if x < W / 2 else W), 0, y + 3.7, -0.5, D)
                                                    .intersect(box(-1, W + 1, -1, 7.1, -1, D))))
    for x, y in LID_SCREWS:
        s = s.cut(cyl_z(x, y, D - 12, D + 1, 2.6))
    # carrier board: two screw posts, four supports
    for x, y in PCB_SCREWS:
        s = s.union(cyl_z(x, y, -0.5, PCB_Z, 7)).cut(cyl_z(x, y, -1.0, PCB_Z + 1, 2.1))   # M2.5 x 6
    for x in PCB_SUPPORT_X:
        for y in PCB_SUPPORT_Y:
            s = s.union(box(x - 1.5, x + 1.5, y - 2, y + 2, -0.5, PCB_Z))
    # cell cradle: a hook over its lower end wall, a screw post at the other end
    y = CELL_Y0 - 2.2
    hook = cq.Workplane("YZ").polyline([(y - 3.4, -0.5), (y - 0.3, -0.5), (y - 0.3, 9.0), (y + 1.7, 11.0), (y + 1.7, 12.4), (y - 3.4, 12.4)]).close()
    s = s.union(hook.extrude(7).translate((CELL_X - 2.4, 0, 0)))
    x, y, z = CR_POST
    s = s.union(cyl_z(x, y, -0.5, z, 7)).cut(cyl_z(x, y, 0.4, z + 1, 2.6))
    # MT3608: top edge under a hook, lower edge under the head of one M2.5 x 6 screw; walls stay clear of the clip screws
    t, y0, y1 = MT_Z + MT_PCB, MT_Y1 - 17.15, MT_Y1 + 0.15      # pocket 17.3 for the board of 16.6
    x, y = MT_SCREW
    s = s.union(cyl_z(x, y, -0.5, MT_Z + 1.1, 5.6).cut(box(x - 5, x + 5, y0, y1, MT_Z, t + 5))).union(box(x - 2.8, x + 2.8, y, y0 + 1.6, -0.5, MT_Z))
    for a, b, c, d in ((MT_X + 3.4, MT_X + 6.7, MT_Y1 - 2.7, y1), (MT_X + 17.5, MT_X + 21.5, MT_Y1 - 2.7, y1), (MT_X + 9.0, MT_X + 12.0, y0 + 2.5, y0 + 5.5)):
        s = s.union(box(a, b, c, d, -0.5, MT_Z))                                                             # supports
    s = s.union(box(MT_X + 3.4, MT_X + 6.7, y1, y1 + 1.8, -0.5, t + 2.0)).union(box(MT_X + 14.8, MT_X + 21.5, y1, y1 + 1.6, -0.5, t + 0.4))
    hook = cq.Workplane("YZ").polyline([(y1 + 0.1, t + 0.15), (y1 - 0.9, t + 1.1), (y1 - 0.9, t + 2.0), (y1 + 0.1, t + 2.0)]).close()
    s = s.union(hook.extrude(3.3).translate((MT_X + 3.4, 0, 0)))
    s = s.union(box(MT_X + 6, MT_X + 13, y0 - 1.5, y0, -0.5, t + 0.4))
    for a in (MT_X + 7.5, MT_X + 11.5):                                                                      # crush ribs
        s = s.union(cq.Workplane("XY").polyline([(a - 0.8, y0 - 0.1), (a, y0 + 0.5), (a + 0.8, y0 - 0.1)]).close().extrude(t + 0.4 - MT_Z + 3).translate((0, 0, MT_Z - 3)))
    s = s.union(box(MT_X + MT_L + 0.3, MT_X + MT_L + 1.5, y0 + 5, y1 - 5, -0.5, t + 0.4)).union(box(MT_X - 1.5, MT_X - 0.3, y0 + 0.5, y0 + 2.9, -0.5, t + 0.4))
    s = s.cut(cyl_z(x, y, -1.7, MT_Z + 2, 2.1))
    # DAC: two screw posts below, two ledges at the top wall
    # The posts end 0.2 mm before the plastic of the pin headers. M2.5 x 6.
    y, yp = DAC_Y1 - 33.02, DAC_PINS_Y[0]
    for x, x0, x1 in ((DAC_X0 + 2.54, DAC_X0 - 1.0, DAC_X0 + 5.8), (DAC_X0 + 20.38, DAC_X0 + 17.1, W + 0.1)):
        s = s.union(box(x0, x1, y - 4.2, yp - 1.27 - 0.2, -0.5, DAC_Z)).cut(cyl_z(x, y, DAC_Z - 7, DAC_Z + 1, 2.1))
    for a, b in ((DAC_X0 - 0.6, DAC_X0 + 2.6), (W - 2.4, W + 0.1)):
        s = s.union(box(a, b, H - 4, H + 0.1, DAC_Z - 3, DAC_Z))
    # TP4056: two rails and a stop that takes the force of the plug
    a, b = TP_X - 8.65 - C, TP_X + 8.65 + C
    s = s.union(box(a - 1.4, a, H - 24, H - 6, -0.5, 4.6)).union(box(b, b + 1.4, H - 24, H - 6, -0.5, 4.6))
    s = s.union(box(a, b, H - 27, H - 5, -0.5, TP_Z).cut(box(a + 3, b - 3, H - 26, H, -1, 9)))
    s = s.union(box(a + 2, b - 2, H - 30.4, H - 28.5, -0.5, 6.0))
    # openings in the top wall
    s = s.cut(box(SW_X - SW_W / 2, SW_X + SW_W / 2, H - 1, H + T + 1, SW_Z - SW_L / 2, SW_Z + SW_L / 2))
    s = s.cut(cyl_y(POT_X, POT_Z, H - 1, H + T + 1, 7.3))
    s = s.cut(cyl_y(JACK_X, JACK_Z, H - 1, H + T + 1, 6.6)).cut(cyl_y(JACK_X, JACK_Z, H + 0.9, H + T + 1, 11))
    # open towards the lid: the DAC with its pins goes straight down, it cannot be tilted in behind the posts
    s = s.cut(box(JACK_X - 3.3, JACK_X + 3.3, H - 1, H + T + 1, JACK_Z, D + 1))
    usb = cq.Workplane("XY").box(9.6, 6, 3.8).edges("|Y").fillet(1.8).translate((TP_X, H + 1, USB_Z))
    grip = cq.Workplane("XY").box(13, 3, 7.4).edges("|Y").fillet(2.4).translate((TP_X, H + T + 0.4, USB_Z))
    s = s.cut(usb).cut(grip)
    s = s.cut(cyl_y(LED_X, LED_Z, H - 1, H + T + 1, LED_D + 0.2))
    # charging lights of the TP4056, right side
    for y in (H - 14, H - 17, H - 20):
        s = s.cut(box(W - 1, W + T + 1, y - 0.7, y + 0.7, 2.6, 5.6))
    # clip screws from inside, countersunk
    for x, y in CLIP_SCREWS:
        s = s.cut(cyl_z(x, y, -T - 1, 1, 3.3))
        s = s.cut(cq.Workplane("XY").circle(3.2).workplane(offset=-1.7).circle(1.65).loft().translate((x, y, 0.01)))
    # slots for the tongues of the lid
    for x in (26.2, 45.0):
        s = s.cut(box(x - 3.2, x + 3.2, H - 0.1, H + 1.3, D - 3.3, D - 1.3))
    return s


def lid():
    s = cq.Workplane("XY").box(W + 2 * T, H + 2 * T, T, centered=False).translate((-T, -T, D))
    s = s.edges("|Z").fillet(5).faces(">Z").edges().fillet(1.4)
    rim = cq.Workplane("XY").box(W - 2 * C, H - 7.4 - C, 1.2, centered=False).edges("|Z").fillet(2.4).translate((C, 7.4, D - 1.2))
    rim = rim.cut(cq.Workplane("XY").box(W - 2 * C - 3, H - 7.4 - C - 3, 3, centered=False).translate((C + 1.5, 7.4 + 1.5, D - 2)))
    rim = rim.cut(box(-1, 17, H - 4, H + 1, D - 3, D)).cut(box(LED_X - 3.6, LED_X + 3.4, H - 4, H + 1, D - 3, D))
    s = s.union(rim)
    for x in (26.2, 45.0):
        s = s.union(box(x - 2.9, x + 2.9, H - 3, H - C, D - 3.0, D + 0.1)).union(box(x - 2.9, x + 2.9, H - 1.5, H + 1.0, D - 3.0, D - 1.6))
    for x, y in LID_SCREWS:
        s = s.cut(cyl_z(x, y, D - 1, D + T + 1, 3.4)).cut(cyl_z(x, y, D + 0.9, D + T + 1, 6.4))
    for i in range(5):  # air over the ESP32 regulator and the charger
        s = s.cut(cq.Workplane("XY").slot2D(18, 1.6).extrude(6).translate((38.2, 46 + 4 * i, D - 2)))
    return s


def cradle():
    """Snap-in cradle for one 18650. Push the cell in from the lid side; a finger fits into the window to take it out.

    Printed standing on its lower end wall, so the arms bend along the layers, not across them.
    """
    import math
    y0, y1 = CELL_Y0 - 2.2, CELL_Y0 + CELL_L
    ro, a = CR_R + CR_T, math.radians(CR_TIP)

    def ring(z_top):
        w = cyl_y(CELL_X, CELL_Z, y0, y1, 2 * ro).cut(cyl_y(CELL_X, CELL_Z, y0 - 1, y1 + 1, 2 * CR_R))
        return w.intersect(box(CELL_X - 20, CELL_X + 20, y0 - 1, y1 + 1, -1, z_top))
    s = ring(CELL_Z + CR_R * math.sin(a))
    for k in (-1, 1):                    # round, slightly flared tips
        s = s.union(cyl_y(CELL_X + k * (CR_R + CR_T / 2 + 0.15) * math.cos(a), CELL_Z + (CR_R + CR_T / 2) * math.sin(a), y0, y1, CR_T + 0.5)
                    .cut(cyl_y(CELL_X, CELL_Z, y0 - 1, y1 + 1, 2 * CR_R)))
    s = s.union(box(CELL_X - 6.5, CELL_X + 6.5, y0, y1, 0.2, CELL_Z - 7.5).cut(cyl_y(CELL_X, CELL_Z, y0 - 1, y1 + 1, 2 * CR_R)))
    # lower end wall with a chamfer for the hook
    wall = cyl_y(CELL_X, CELL_Z, y0, CELL_Y0, 2 * ro - 0.6).intersect(box(0, 30, y0, CELL_Y0, 0.2, 10.4))
    s = s.union(wall)
    s = s.cut(cq.Workplane("YZ").polyline([(y0 - 0.1, 8.4), (y0 + 2.1, 10.6), (y0 - 0.1, 10.6)]).close().extrude(9).translate((CELL_X - 3.4, 0, 0)))
    # upper end: 45 degree ramp (also the stop of the cell) up to the screw tab
    x, y, z = CR_POST
    tab = cq.Workplane("YZ").polyline([(y1 - 0.5, 0.2), (y1 - 0.5, 2.2), (y1 + 0.2, 2.2), (y1 + 8.2, z + 2.6), (y + 4, z + 2.6), (y + 4, z + 0.2), (y1 + 9.0, z + 0.2), (y1 + 1.8, 0.2)]).close()
    s = s.union(tab.extrude(8.4).translate((x - 4.2, 0, 0))).cut(cyl_z(x, y, z - 1, z + 4, 3.4))
    # windows for the fingers, 45 degree ends print without support
    m = (y0 + y1) / 2
    win = cq.Workplane("YZ").polyline([(m - 8, CELL_Z - 3), (m + 8, CELL_Z - 3), (m + 16, CELL_Z + 5), (m + 16, 30), (m - 16, 30), (m - 16, CELL_Z + 5)]).close()
    return s.cut(win.extrude(40).translate((-5, 0, 0)))


def switch_gauge():
    """Small test piece: the same wall with the switch opening, 3 candidates for the width."""
    s = box(0, 62, 0, 26, 0, T)
    for i, w in enumerate((12.0, 12.5, 13.0)):
        s = s.cut(box(10.5 + 20.5 * i - w / 2, 10.5 + 20.5 * i + w / 2, 3.4, 3.4 + SW_L, -1, T + 1))
    return s


GAP, BASE, ARM = 6.0, 6.0, 3.2          # base: 5.6 mm of thread for M3 x 8 countersunk


def clip():
    """Opening at the bottom; 66 mm deep, for belts up to 5 mm thick and guitar straps up to 60 mm wide."""
    y1, y0, z = 104.0, 34.0, -T
    pts_out = [(y1, z), (y1, z - BASE - GAP - ARM), (y0, z - BASE - GAP - ARM), (y0, z - BASE - GAP), (y1 - 4, z - BASE - GAP),
               (y1 - 4, z - BASE), (54, z - BASE), (54, z)]
    s = cq.Workplane("YZ").polyline(pts_out).close().extrude(CLIP_W).translate((CLIP_X - CLIP_W / 2, 0, 0))
    s = s.edges(cq.selectors.BoxSelector((0, y1 - 1, z - BASE - GAP - ARM - 1), (99, y1 + 1, z - BASE - GAP - ARM + 1))).fillet(5)
    inner = cq.selectors.AndSelector(cq.selectors.ParallelDirSelector(cq.Vector(1, 0, 0)),
                                     cq.selectors.BoxSelector((0, y1 - 5, z - BASE - GAP - 1), (99, y1 - 3, z - BASE + 1)))
    s = s.edges(inner).fillet(2.6)
    lip = cq.Workplane("YZ").polyline([(y0, z - BASE - GAP - 1), (y0, z - BASE - GAP + 0.4), (y0 + 5, z - BASE - GAP + 2.6), (y0 + 9, z - BASE - GAP - 1)]).close()
    s = s.union(lip.extrude(CLIP_W).translate((CLIP_X - CLIP_W / 2, 0, 0)))
    for x, y in CLIP_SCREWS:
        s = s.cut(cyl_z(x, y, z - BASE - 0.1, z + 1, 2.6))
    return s


def parts():
    """Simple models of the electronics: name -> (shape, colour)."""
    p = {}
    import math
    p["cell"] = (cyl_y(CELL_X, CELL_Z, CELL_Y0 + 0.5, CELL_Y0 + 65.7, 18.4), "#1f9e78")
    k = math.radians(BMS_A)
    bms = box(-2.05, 2.05, CELL_Y0 + 22, CELL_Y0 + 43, 9.3, 11.7).rotate((0, 0, 0), (0, 1, 0), 90 - BMS_A).translate((CELL_X, 0, CELL_Z))
    p["bms"] = (bms, "#2f8f3f")
    a, b, c, d = PCB
    p["carrier"] = (box(a, b, c, d, PCB_Z, PCB_Z + 1.6), "#b98a4a")
    sock = box(ESP_X0 + 0.1, ESP_X0 + 2.6, ESP_Y0 + 1.5, ESP_Y0 + 57, PCB_Z + 1.6, PCB_Z + 12.6)
    p["sockets"] = (sock.union(sock.translate((25.4, 0, 0))), "#1c1c1c")
    ez = PCB_Z + 12.6
    p["esp"] = (box(ESP_X0, ESP_X0 + 28, ESP_Y0, ESP_Y0 + 57, ez, ez + 1.6), "#161616")
    p["module"] = (box(ESP_X0 + 5, ESP_X0 + 23, ESP_Y0, ESP_Y0 + 19.5, ez + 1.6, ez + 4.7), "#c9c9c4")
    p["antenna"] = (box(ESP_X0 + 5, ESP_X0 + 23, ESP_Y0 - 5.8, ESP_Y0, ez + 1.6, ez + 2.4), "#222222")
    u = box(ESP_X0 + 3.8, ESP_X0 + 12.8, ESP_Y0 + 51, ESP_Y0 + 58.4, ez + 1.6, ez + 4.8)
    p["esp_usb"] = (u.union(u.translate((11.8, 0, 0))), "#d8d8d8")
    t = None
    for i in range(4):
        k = box(TERM_X - 5.1, TERM_X + 4.9, GRID_Y - G + 15.24 * i, GRID_Y - G + 15.24 * i + 15.0, PCB_Z + 1.6, PCB_Z + 12.0)
        for j in range(3):
            k = k.cut(cyl_z(TERM_X - 0.1, GRID_Y + 15.24 * i + 5.08 * j, PCB_Z + 9, PCB_Z + 13, 3.6))
        t = k if t is None else t.union(k)
    p["terminals"] = (t, "#1768b8")
    p["mt3608"] = (box(MT_X, MT_X + MT_L, MT_Y1 - MT_W, MT_Y1, MT_Z, MT_Z + MT_PCB).union(box(MT_X - 1.8, MT_X + 5.2, MT_Y1 - 12.6, MT_Y1 - 4, MT_Z + 1.6, MT_Z + 4.8))
                   .union(box(MT_X + 15.8, MT_X + 26.1, MT_Y1 - 11, MT_Y1 - 0.5, MT_Z + 1.6, MT_Z + 6.4)).union(cyl_y(MT_X + 24.4, MT_Z + 4.2, MT_Y1 - 1, MT_Y1 + 1.1, 2.2)), "#1b4fa0")
    p["dac"] = (box(DAC_X0, DAC_X0 + 22.92, DAC_Y1 - 35.56, DAC_Y1, DAC_Z, DAC_Z + 1.6).edges("|Z").chamfer(2.5), "#1d1d2b")
    pins = None
    for x in DAC_PINS_X:
        q = box(x - 1.27, x + 1.27, DAC_PINS_Y[0] - 1.27, DAC_PINS_Y[-1] + 1.27, DAC_Z - PIN_PLASTIC, DAC_Z)
        for y in DAC_PINS_Y:
            q = q.union(box(x - .32, x + .32, y - .32, y + .32, DAC_Z - PIN_LEN, DAC_Z + 3))
        pins = q if pins is None else pins.union(q)
    p["dac_pins"] = (pins.cut(p["dac"][0]), "#d8b45a")
    p["jack"] = (box(JACK_X - 3, JACK_X + 3, DAC_Y1 - 12, DAC_Y1 - 0.1, DAC_Z + 1.6, DAC_Z + 6.6).union(cyl_y(JACK_X, JACK_Z, DAC_Y1 - 0.5, DAC_Y1 + 2.4, 5)
                 .cut(cyl_y(JACK_X, JACK_Z, DAC_Y1 - 8, DAC_Y1 + 3, 3.5))), "#c9a13b")
    p["tp4056"] = (box(TP_X - 8.65, TP_X + 8.65, H - 28.3, H - 0.3, TP_Z, TP_Z + 1.6), "#1b4fa0")
    p["tp_usb"] = (box(TP_X - 4.5, TP_X + 4.5, H - 7, H + 0.4, TP_Z + 1.6, TP_Z + 4.8), "#d8d8d8")
    sw = box(SW_X - 5.8, SW_X + 5.8, H - 11, H + T, SW_Z - 8.9, SW_Z + 8.9)
    sw = sw.union(box(SW_X - 7.5, SW_X + 7.5, H + T, H + T + 1.8, SW_Z - 10.5, SW_Z + 10.5))
    rock = cq.Workplane("YZ").polyline([(H + T + 1, SW_Z - 8.5), (H + T + 5.4, SW_Z - 8.5), (H + T + 2.4, SW_Z), (H + T + 2.2, SW_Z + 8.5), (H + T + 1, SW_Z + 8.5)]).close()
    p["switch"] = (sw.union(rock.extrude(10.6).translate((SW_X - 5.3, 0, 0)))
                   .union(box(SW_X - 2.4, SW_X + 2.4, H - 18, H - 11, SW_Z - 0.4, SW_Z + 0.4)).union(box(SW_X - 2.4, SW_X + 2.4, H - 18, H - 11, SW_Z + 6.6, SW_Z + 7.4)), "#151515")
    pot = cyl_y(POT_X, POT_Z, H - 20, H - 0.2, 17).union(cyl_y(POT_X, POT_Z, H - 1, H + 7, 6.9)).union(cyl_y(POT_X, POT_Z, H + 6, H + 20, 5.9))
    p["pot"] = (pot, "#a9a9a5")
    p["pot_pins"] = (box(POT_X - 16.5, POT_X - 7, H - 9.6, H - 8.2, POT_Z - 7, POT_Z + 7).union(box(POT_X - 16.5, POT_X - 7, H - 17, H - 15.6, POT_Z - 7, POT_Z + 7)), "#a0632f")
    p["nut"] = (cq.Workplane("XZ").polygon(6, 11.2).extrude(-2).translate((POT_X, H + T, POT_Z)), "#c8c8c8")
    p["knob"] = (cyl_y(POT_X, POT_Z, H + T + 4, H + T + 20, 15).faces(">Y").edges().fillet(1.2), "#101010")
    p["led"] = (cyl_y(LED_X, LED_Z, H - 1.1, H + T + 5.1, 5).union(cyl_y(LED_X, LED_Z, H - 1.1, H - 0.1, 5.8)), "#38c14a")
    return p


def check(shapes):
    """Prints every overlap of more than 0.5 mm3."""
    names, bad = list(shapes), []
    allowed = {("cell", "cradle"), ("bms", "cell"), ("pot", "pot_pins"), ("knob", "pot"), ("nut", "pot"), ("jack", "tub"), ("led", "tub"), ("switch", "tub")}
    for i, a in enumerate(names):
        for b in names[i + 1:]:
            A, B = shapes[a].val().BoundingBox(), shapes[b].val().BoundingBox()
            if A.xmin > B.xmax or B.xmin > A.xmax or A.ymin > B.ymax or B.ymin > A.ymax or A.zmin > B.zmax or B.zmin > A.zmax:
                continue
            v = shapes[a].intersect(shapes[b])
            vol = sum(s.Volume() for s in v.solids().vals())
            if vol > 0.5:
                bad.append((a, b, round(vol, 1)))
                print("OVERLAP" if tuple(sorted((a, b))) not in allowed else "overlap (expected contact)", a, b, round(vol, 1))
    return bad


if __name__ == "__main__":
    case = {"tub": tub(), "lid": lid(), "clip": clip(), "cradle": cradle()}
    for n, s in case.items():
        b = s.val().BoundingBox()
        print(n, "solids", s.solids().size(), "valid", s.val().isValid(), f"{b.xlen:.1f} x {b.ylen:.1f} x {b.zlen:.1f}", f"{s.val().Volume() / 1000:.1f} cm3")
    comp = {k: v[0] for k, v in parts().items()}
    check({**case, **comp})
    import os
    os.makedirs("stl", exist_ok=True)
    cq.exporters.export(case["tub"], "stl/receiver_tub.stl", tolerance=0.05, angularTolerance=0.15)
    cq.exporters.export(case["lid"].rotate((0, 0, 0), (1, 0, 0), 180), "stl/receiver_lid.stl", tolerance=0.05, angularTolerance=0.15)
    cq.exporters.export(case["clip"].rotate((0, 0, 0), (0, 1, 0), 90), "stl/receiver_clip.stl", tolerance=0.05, angularTolerance=0.15)
    cq.exporters.export(case["cradle"].rotate((0, 0, 0), (1, 0, 0), 90), "stl/receiver_cradle.stl", tolerance=0.05, angularTolerance=0.15)
    cq.exporters.export(switch_gauge(), "stl/switch_gauge.stl", tolerance=0.05, angularTolerance=0.15)
    # one plate: tub, lid and clip next to each other, lowest point at 0
    plate, x = [], 0.0
    for q in (case["tub"], case["lid"].rotate((0, 0, 0), (1, 0, 0), 180), case["clip"].rotate((0, 0, 0), (0, 1, 0), 90), case["cradle"].rotate((0, 0, 0), (1, 0, 0), 90)):
        b = q.val().BoundingBox()
        plate.append(q.translate((x - b.xmin, -b.ymin, -b.zmin)).val())
        x += b.xlen + 8
    cq.exporters.export(cq.Workplane(obj=cq.Compound.makeCompound(plate)), "stl/receiver_plate.stl", tolerance=0.05, angularTolerance=0.15)
    a = cq.Assembly()
    for n, s in case.items():
        a.add(s, name=n, color=cq.Color(0.2, 0.2, 0.22) if n != "clip" else cq.Color(0.5, 0.5, 0.5))
    a.export("receiver_case.step")
