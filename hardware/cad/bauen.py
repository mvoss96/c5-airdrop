"""Build the Solid Edge parts of the C5-Stick case from the base table.

Usage (Solid Edge running or startable, target files closed):
    python bauen.py geometrie | schale | deckel | alle

Schale (shell): floor, side walls and front wall up to the inside of the lid, open
at the back; floor and side walls run on to the back end. The front wall rings the USB tongue and
carries the shim under it, so the shell alone holds the tongue up, down, sideways and forward. Two
stops beside the tongue slot follow the slanted shoulder of the board, a rib on the floor behind the
board end takes the plug-in force. Each side wall
has a groove with a 45 degree ceiling per hook of the lid and a window above the rear part of it.
Printed on its underside: the shim lies flat on the bed, so its layers run along the tongue.
Deckel (lid): top plate and an end cap between the side walls of the shell, two spring tongues with
a plunger over each button and the C5 logo. Four rigid hooks reach into the grooves of the side walls;
none of them springs. A catch in the middle reaches under the nose of the front wall. A bump on a cheek
at each side of the end cap snaps into a notch in the side wall at the end of the slide; only the free end
of the wall gives way while it passes.
A bar on the antenna keeps the board end down behind the rib. Printed upside down.

Assembly: slide the board into the shell from the back, tongue first through the ring, lifting
its end over the rib at the last millimetre. Lay the lid on 2 mm too far back, the hook feet drop
through the windows, and slide it forward until the feet reach the front ends of their grooves.
All parts use world coordinates (see geometrie.py).
"""
import json
import os
import sys

import win32com.client as wc

from formen import ARC_END, ARC_START, Expr, Form, drive
from geometrie import BASE, HELPERS, V, VALUES
from skizze import END, FRONT, IG_LEFT, IG_RIGHT, IG_SYMMETRIC, RIGHT, START, TOP, Part

D = wc.dynamic.Dispatch
HERE = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.dirname(HERE)                  # hardware/
MASTER = os.path.join(HERE, "geometrie.par")
E = Expr.of
UP, DOWN = IG_RIGHT, IG_LEFT                 # extrusion from a TOP plane
TO_BACK = IG_RIGHT                           # extrusion from a RIGHT plane towards +x
PI = 3.14159265

Vv = VALUES
BI, BA = Vv["Bi"], Vv["Ba"]
BODEN, Z_PO, Z_DECKE, Z_TOP, Z_UNTEN = Vv["Boden"], Vv["Z_PO"], Vv["Z_Decke"], Vv["Z_Top"], Vv["Z_Unten"]
X_INNEN, X_ENDE, X_HINTEN = Vv["X_Innen"], Vv["X_Ende"], Vv["X_Hinten"]
SECTION = 2 * BA * (Z_TOP - Z_UNTEN) - (4 - PI) * Vv["Ecke_R"] ** 2    # outline of the stick, mm2

STOESSEL_B = 1.4                            # plunger: width and length of its contact face
FEDER_VERSATZ = 0.6                         # tongue tip centre behind the button, keeps 0.8 to the lid edge
ANSCHLAG_L, ANSCHLAG_H = 0.8, 0.5           # floor rib behind the board end; the board end lifts about 0.65
LUFT_KLEIN = 0.1                            # gap above the antenna where the lid holds it down
RIEGEL_X, RIEGEL_L, RIEGEL_B2 = 41.0, 1.0, 8.0   # bar of the lid on the antenna: start, length, half width
SCHUB = 2.0                                 # the lid is laid on this far back, then slid forward
HAKEN = ((12.2, 6.0), (24.0, 9.1), (34.0, 9.1), (41.0, 9.1))   # hooks of the lid: front end x, inside y of the
                                            # post; the front one is a wide block beside the buttons, the others stand
                                            # beside the module; the rear window ends in front of the detent notch
HAKEN_L = 1.7                               # hook length along x
NUT_T = 0.45                                # depth of the hook groove in the side wall
NUT_Z0, NUT_ZC = 3.6, 4.4                   # groove: floor, ceiling at its deep face; the ceiling rises 45 deg inward
FUSS_Z0 = 3.7                               # underside of the hook foot
HAKEN_SPIEL = 0.4                           # vertical gap between foot and groove ceiling: no contact at rest
SEITE_SPIEL = 0.3                           # gap between post and wall
FUSS_SPIEL = 0.2                            # gap between foot and the deep groove face
KAPPE_SPIEL = 0.3                           # gap around the end cap of the lid between the walls and over the floor
RAST_T, RAST_Z0 = 0.45, 2.6                 # detent bump on the end cap: depth, lower end (above the board path)
RAST_B2 = 0.45                              # half length of the bump along x; its flanks are the ramps
RAST_X = 45.3                               # bump centre: in front of the back face, behind the hook window
WANGE_X, WANGE_Y = 44.7, 9.2                # cheek of the end cap carrying the bump: front end, inside y
FANG_X0, FANG_X1, FANG_Z0 = 13.9, 15.4, 3.9  # middle catch under the nose: tip, back, underside
FANG_B2, FANG_SPIEL = 0.8, 0.3              # half width; vertical gap under the 45 degree underside of the nose
NASE_B2, NASE_L = 0.9, 2.6                  # support between the buttons: half width, length from the front wall


# ------------------------------------------------------------------------------------ helpers
UNLINKED = []


def new_part(title):
    part = Part(title)
    try:
        part.link(MASTER, {name: 1 for name in BASE})
    except Exception as e:
        print(f"  {title}: base table not linked ({e.args[0]}), local values used")
        UNLINKED.append(title)
        for name, value in BASE.items():
            if name not in part.names:
                part.param(name, value)
    for name, formula in HELPERS.items():
        part.helper(name, formula, 1)
    return part


def check(part, before, expected, label, tol=0.05):
    """Compare the volume change of the last feature with the expected value (mm3); None skips it."""
    if expected is None:
        return
    change = part.volume - before
    if abs(change - expected) > max(tol * abs(expected), 0.15):
        raise SystemExit(f"{label}: volume change {change:.2f}, expected {expected:.2f}")


def depth(part, feature, e, label):
    """Drive the extent dimension of a feature by formula."""
    count, dims = D(feature._oleobj_).GetDimensions()
    if not count:
        part.problems.append(f"{label}: no extent dimension")
        return
    for dim in dims:
        drive(part, D(dim), e, f"{label} depth")


def protrude(part, base, label, side, d, shape, expect, plane=None):
    before = part.volume
    s = part.sketch(plane or part.plane(base), base, label)
    shape(Form(s))
    s.end()
    feat = part.extrude(s, side, d.m, label)
    depth(part, feat, d, label)
    check(part, before, expect, label)
    return feat


def cut(part, base, label, side, d, shape, expect, plane=None):
    before = part.volume
    s = part.sketch(plane or part.plane(base), base, label)
    shape(Form(s))
    s.end()
    feat = part.extrude_cut(s, side, d.m, label)
    depth(part, feat, d, label)
    check(part, before, None if expect is None else -expect, label)
    return feat


def mirror(part, features, label, expect):
    """Mirror features across the middle plane (y = 0)."""
    before = part.volume
    mc = wc.gencache.EnsureDispatch(part.model.MirrorCopies)
    mc.Add(part.plane(FRONT), len(features), list(features))
    part.model = part.doc.Models.Item(1)
    part.volume = part.model.Body.Volume * 1e9
    print(f"  {label:30s} volume {part.volume:12.1f} mm3 ({part.volume - before:+.1f})")
    check(part, before, expect, label)
    feats = part.doc.DesignEdgebarFeatures
    feat = D(feats.Item(feats.Count)._oleobj_)
    feat.Name = label


def at_z(part, z):
    return part.plane_at(TOP, z / 1000)


def at_x(part, x):
    return part.plane_at(RIGHT, x / 1000)


def ccw(points):
    """Counter-clockwise order; Solid Edge cuts the outside of a clockwise profile."""
    area = sum(a[0].value * b[1].value - b[0].value * a[1].value for a, b in zip(points, points[1:] + points[:1]))
    return points if area > 0 else points[::-1]


def area(points):
    return abs(sum(a[0] * b[1] - b[0] * a[1] for a, b in zip(points, points[1:] + points[:1]))) / 2


def polygon(points, label):
    return lambda f: f.polygon(ccw([(E(u), E(v)) for u, v in points]), label)


def rect(x1, y1, x2, y2, label):
    return lambda f: f.rect(E(x1), E(y1), E(x2), E(y2), label)


def xbar(v1, v2, uc, uend, label):
    """Bar v1..v2 from uc to uend (uend > uc), ending in a half circle in front of uc (all Expr)."""
    def shape(f):
        V1, V2, UC, UE = v1.m, v2.m, uc.m, uend.m
        vm = (V1 + V2) / 2
        line = lambda a, b: D(f.s.p.Lines2d.AddBy2Points(a[0], a[1], b[0], b[1])._oleobj_)
        bottom = line((UC, V1), (UE, V1))
        end = line((UE, V1), (UE, V2))
        top = line((UE, V2), (UC, V2))
        arc = f._arc((UC, vm), (UC, V2), (UC, V1))
        f._join([(bottom, "line"), (end, "line"), (top, "line"), (arc, "arc")])
        rel = f.s.rel
        rel.AddHorizontal(bottom); rel.AddHorizontal(top); rel.AddVertical(end)
        mid = (UC + UE) / 2
        f.at_v(bottom, mid, V1, v1, f"{label} v1")
        f.at_v(top, mid, V2, v2, f"{label} v2")
        f.at_u(end, UE, vm, uend, f"{label} end")
        f.at_u(arc, UC, vm, uc, f"{label} arc centre", key=True)
    return shape


def edges_where(part, select):
    """Edges of the body whose range (mm) passes select(lo, hi)."""
    found = []
    edges = part.model.Body.Edges(1)
    for i in range(1, edges.Count + 1):
        e = edges.Item(i)
        lo, hi = D(e._oleobj_).GetRange()
        if select([v * 1000 for v in lo], [v * 1000 for v in hi]):
            found.append(e)
    return found


def round_edges(part, edges, r, label):
    before = part.volume
    part.model.Rounds.Add(len(edges), [[e] for e in edges], [r.m] * len(edges))
    feat = part._after(label, cut=True)
    count, dims = D(feat._oleobj_).GetDimensions()
    for dim in dims[:count] if count else ():
        drive(part, D(dim), r, label)
    return part.volume - before


def chamfer_edges(part, edges, d, label, expect):
    before = part.volume
    part.model.Chamfers.AddEqualSetback(len(edges), edges, d.m)
    feat = part._after(label, cut=True)
    count, dims = D(feat._oleobj_).GetDimensions()
    for dim in dims[:count] if count else ():
        drive(part, D(dim), d, label)
    check(part, before, -expect, label)


def save(part, name):
    part.finish(os.path.join(HERE, name + ".par"), None, 0)


def export(name):
    """Open the saved part and write STEP into hardware/; the STLs are turned into print position from it."""
    app = wc.gencache.EnsureDispatch("SolidEdge.Application")
    doc = app.Documents.Open(os.path.join(HERE, name + ".par"))
    target = os.path.join(OUT, f"c5-stick-{name}.step")
    if os.path.exists(target):
        os.remove(target)
    doc.SaveAs(target)
    print("  exported", target)
    doc.Close(False)


# ---------------------------------------------------------------------------------- geometrie
def geometrie():
    part = Part("geometrie")
    for name, value in BASE.items():
        part.var.Add(name, str(value), 1)
    if os.path.exists(MASTER):
        os.remove(MASTER)
    part.doc.SaveAs(MASTER)
    part.doc.Close(False)
    print("saved", MASTER, "with", len(BASE), "variables")


# --------------------------------------------------------------------------------------- body
def koerper(p):
    """Outer body with rounded long edges and rounded front and back faces."""
    protrude(p, RIGHT, "Grundkoerper", TO_BACK, V("X_Hinten") - V("Front_X"),
             lambda f: f.rounded_rect(-V("Ba"), V("Z_Unten"), V("Ba"), V("Z_Top"), V("Ecke_R"), "Grundkoerper"),
             SECTION * (X_HINTEN - Vv["Front_X"]), plane=at_x(p, Vv["Front_X"]))
    for label, x in (("Kanten vorn", Vv["Front_X"]), ("Kanten hinten", X_HINTEN)):
        edges = edges_where(p, lambda lo, hi, x=x: abs(lo[0] - x) < 1e-3 and abs(hi[0] - x) < 1e-3)
        if len(edges) != 8:
            raise SystemExit(f"{label}: {len(edges)} edges")
        print(f"  {label}: {round_edges(p, edges, V('Kante_R'), label):+.2f} mm3")


def everything(label, z0, z1, x0=-1.0, x1=None):
    """Cut the whole body between z0 and z1 and between x0 and x1 (mm)."""
    x1 = X_HINTEN + 1 if x1 is None else x1
    return lambda p: cut(p, TOP, label, DOWN, E(z1 - z0), rect(x0, -BA - 1, x1, BA + 1, label),
                         None, plane=at_z(p, z1))


def decke(y):
    """z of the 45 degree groove ceiling at y; it rises towards the inside of the wall."""
    return NUT_ZC + (BI + NUT_T - y)


def trapez(y0, y1, z0, top):
    """Area under top(y) above z0 between y0 and y1 (top linear)."""
    return (y1 - y0) * ((top(y0) + top(y1)) / 2 - z0)


def hook_x(hx):
    """x range of groove and window of the hook at hx in the shell."""
    return hx, hx + HAKEN_L + SCHUB + 0.1          # the front end stops the hook: lid flush with the front wall


# -------------------------------------------------------------------------------------- schale
def schale():
    p = new_part("schale")
    koerper(p)
    inside = 2 * BI * (Z_DECKE - BODEN)
    # Floor and side walls run on to the back end; the end cap of the lid sits between them.
    cut(p, RIGHT, "Innenraum", TO_BACK, V("X_Hinten") + 1 - V("X_Innen"),
        lambda f: f.rect(-V("Bi"), V("Boden"), V("Bi"), V("Z_Decke"), "Innenraum"),
        inside * (X_HINTEN - X_INNEN), plane=at_x(p, X_INNEN))
    everything("Deckel ab", Z_DECKE, Z_TOP + 0.5)(p)

    # Slot for the USB tongue in the front wall, closed above the tongue: the wall rings the tongue
    # and holds it in every direction except backward.
    sb2 = Vv["Schlitz_B2"]
    slot_top = Z_PO + Vv["Spiel"]
    cut(p, TOP, "Zungenschlitz", DOWN, V("Z_PO") + V("Spiel") - V("Boden"),
        lambda f: f.rect(V("Front_X") - 0.5, -V("Schlitz_B2"), V("X_Innen") + 0.5, V("Schlitz_B2"), "Zungenschlitz"),
        2 * sb2 * (slot_top - BODEN) * Vv["Front_D"], plane=at_z(p, slot_top))

    # Shim under the USB tongue, grown out of the front wall; its tip follows the chamfer of the board.
    fx = Vv["Front_X"]
    ub = Vv["USB_B"] / 2
    root = fx + 0.6
    shim = [(0.0, -(ub - 1.0)), (1.0, -ub), (root, -ub), (root, ub), (1.0, ub), (0.0, ub - 1.0)]
    protrude(p, TOP, "Zungenboden", UP, V("Boden"), polygon(shim, "Zungenboden"),
             (area(shim) - 0.6 * 2 * ub) * BODEN)

    # Stops on the floor beside the tongue slot, their back face parallel to the slanted shoulder of the
    # board, so the board bears along the shoulder instead of on one point.
    y0, y1 = sb2, BI
    sx = lambda y: Vv["Schulter_X"] + Vv["Schulter_S"] * (y - ub) - Vv["Anlage_Spiel"]
    stop = [(X_INNEN - 0.1, y0), (sx(y0), y0), (sx(y1), y1), (X_INNEN - 0.1, y1)]
    stops = [protrude(p, TOP, "Schulteranschlag", UP, V("Platine_D"), polygon(stop, "Schulteranschlag"),
                      (area(stop) - 0.1 * (y1 - y0)) * Vv["Platine_D"], plane=at_z(p, BODEN))]
    mirror(p, stops, "Schulteranschlag gespiegelt", (area(stop) - 0.1 * (y1 - y0)) * Vv["Platine_D"])

    # Nose from the front wall between the buttons, just under the lid: it carries the lid when a button is
    # pressed hard. A box with a 45 degree chamfer underneath, so it prints without support.
    n_top, n_x1 = Z_DECKE - 0.05, X_INNEN + NASE_L
    n_z0 = n_top - NASE_L - 0.05
    protrude(p, TOP, "Nase", UP, E(n_top - n_z0), rect(X_INNEN - 0.1, -NASE_B2, n_x1, NASE_B2, "Nase"),
             NASE_L * 2 * NASE_B2 * (n_top - n_z0), plane=at_z(p, n_z0))
    edges = edges_where(p, lambda lo, hi: abs(lo[0] - n_x1) < 1e-3 and abs(hi[0] - n_x1) < 1e-3
                        and abs(lo[2] - n_z0) < 1e-3 and abs(hi[2] - n_z0) < 1e-3)
    if len(edges) != 1:
        raise SystemExit(f"Nase edges: {len(edges)}")
    chamfer_edges(p, edges, E(NASE_L - 0.05), "Nase Fase", (NASE_L - 0.05) ** 2 / 2 * 2 * NASE_B2)

    # Rib on the floor behind the board end: it takes the plug-in force. The board end is lifted over
    # it while sliding in; the lid keeps it from lifting again.
    ax = Vv["Anschlag_X"]
    protrude(p, TOP, "Anschlag", UP, E(ANSCHLAG_H), rect(ax, -BI, ax + ANSCHLAG_L, BI, "Anschlag"),
             ANSCHLAG_L * 2 * BI * ANSCHLAG_H, plane=at_z(p, BODEN))

    # Groove in the inside of each side wall for every hook of the lid, with a 45 degree ceiling so it prints
    # without support. Behind each groove a window open to the top lets the hook foot down when the lid is laid
    # on SCHUB too far back; sliding the lid forward moves the foot under the ceiling.
    nut = [(BI - 0.1, NUT_Z0), (BI + NUT_T, NUT_Z0), (BI + NUT_T, decke(BI + NUT_T)), (BI - 0.1, decke(BI - 0.1))]
    nut_area = trapez(BI, BI + NUT_T, NUT_Z0, decke)
    nuten, vol = [], 0.0
    for hx, _ in HAKEN:
        x0, x1 = hook_x(hx)
        length = x1 - x0
        nuten.append(cut(p, RIGHT, f"Nut {hx:g}", TO_BACK, E(x1 - x0), polygon(nut, "Nut"),
                         nut_area * length, plane=at_x(p, x0)))
        w0 = hx + SCHUB - 0.1
        w_len = x1 - w0
        w_vol = w_len * (NUT_T * (Z_DECKE - NUT_Z0) - nut_area)
        nuten.append(cut(p, TOP, f"Fenster {hx:g}", DOWN, E(Z_DECKE + 0.1 - NUT_Z0),
                         rect(w0, BI - 0.1, x1, BI + NUT_T, "Fenster"), w_vol, plane=at_z(p, Z_DECKE + 0.1)))
        vol += nut_area * length + w_vol
    mirror(p, nuten, "Nuten gespiegelt", -vol)

    # Notch for the detent bump of the end cap: a vertical slot in the inside of each side wall, open at the
    # top under the lid, closed towards the back face.
    rx, nb2, nt = RAST_X, RAST_B2 + 0.05, RAST_T - KAPPE_SPIEL + 0.25
    kerbe = [(rx - nb2, BI - 0.1), (rx + nb2, BI - 0.1), (rx, BI + nt)]
    k_vol = nb2 * nt ** 2 / (nt + 0.1) * (Z_DECKE - RAST_Z0 + 0.1)
    rast = cut(p, TOP, "Rastkerbe", DOWN, E(Z_DECKE - RAST_Z0 + 0.2), polygon(kerbe, "Rastkerbe"),
               k_vol, plane=at_z(p, Z_DECKE + 0.1))
    mirror(p, [rast], "Rastkerbe gespiegelt", -k_vol)
    save(p, "schale")


# -------------------------------------------------------------------------------------- deckel
def deckel():
    p = new_part("deckel")
    koerper(p)
    # The lid is the top plate over the whole length; it lies on the side walls and the front wall.
    everything("Schale ab", Z_UNTEN - 0.5, Z_DECKE, -1.0)(p)
    # End cap: closes the open back of the shell between its side walls and above its floor, so the joint
    # runs on along the sides instead of around the end.
    kb2, kz0 = BI - KAPPE_SPIEL, BODEN + KAPPE_SPIEL
    protrude(p, TOP, "Endkappe", DOWN, E(Z_DECKE - kz0), rect(X_ENDE, -kb2, X_HINTEN, kb2, "Endkappe"),
             (X_HINTEN - X_ENDE) * 2 * kb2 * (Z_DECKE - kz0), plane=at_z(p, Z_DECKE))

    # Hooks: a rigid post down from the lid and a foot that reaches into the groove of the side wall. None of
    # them springs. The foot top runs parallel to the 45 degree groove ceiling.
    y_steg, y_fuss0, y_fuss1 = BI - SEITE_SPIEL, BI - SEITE_SPIEL - 0.04, BI + NUT_T - FUSS_SPIEL
    haken, vol = [], 0.0
    top = lambda y: decke(y) - HAKEN_SPIEL
    for hx, y0 in HAKEN:
        haken.append(protrude(p, TOP, f"Steg {hx:g}", DOWN, E(Z_DECKE - FUSS_Z0),
                              rect(hx, y0, hx + HAKEN_L, y_steg, "Steg"),
                              HAKEN_L * (y_steg - y0) * (Z_DECKE - FUSS_Z0), plane=at_z(p, Z_DECKE)))
        fuss = [(y_fuss0, FUSS_Z0), (y_fuss1, FUSS_Z0), (y_fuss1, top(y_fuss1)), (y_fuss0, top(y_fuss0))]
        f_vol = HAKEN_L * trapez(y_steg, y_fuss1, FUSS_Z0, top)
        haken.append(protrude(p, RIGHT, f"Fuss {hx:g}", TO_BACK, E(HAKEN_L), polygon(fuss, "Fuss"),
                              f_vol, plane=at_x(p, hx)))
        vol += HAKEN_L * (y_steg - y0) * (Z_DECKE - FUSS_Z0) + f_vol
    mirror(p, haken, "Haken gespiegelt", vol)

    # Cheek on each side of the end cap, beside the module end, carrying the detent bump. Sliding in, the bump
    # pushes the free end of the side wall out by RAST_T - KAPPE_SPIEL and drops into the notch of the wall.
    w_vol = (X_ENDE - WANGE_X) * (kb2 - WANGE_Y) * (Z_DECKE - RAST_Z0)
    wange = protrude(p, TOP, "Wange", DOWN, E(Z_DECKE - RAST_Z0), rect(WANGE_X, WANGE_Y, X_ENDE + 0.1, kb2, "Wange"),
                     w_vol, plane=at_z(p, Z_DECKE))
    mirror(p, [wange], "Wange gespiegelt", w_vol)
    rx = RAST_X
    bump = [(rx - RAST_B2, kb2 - 0.05), (rx + RAST_B2, kb2 - 0.05), (rx, kb2 + RAST_T)]
    b_vol = RAST_B2 * RAST_T ** 2 / (RAST_T + 0.05) * (Z_DECKE - RAST_Z0)
    rast = protrude(p, TOP, "Rastnase", DOWN, E(Z_DECKE - RAST_Z0), polygon(bump, "Rastnase"),
                    b_vol, plane=at_z(p, Z_DECKE))
    mirror(p, [rast], "Rastnase gespiegelt", b_vol)

    # Catch in the middle between the buttons: a block behind the nose of the front wall whose 45 degree top
    # reaches under the underside of the nose, so the middle of the lid is held down. Laid on SCHUB too far
    # back it clears the nose and the parts on the board.
    sx = lambda x: x - X_INNEN - NASE_L + Z_DECKE - 0.15 - FANG_SPIEL    # nose underside z(x) minus the gap
    fx_post = X_INNEN + NASE_L + 0.25
    fang = [(FANG_X0, FANG_Z0), (FANG_X1, FANG_Z0), (FANG_X1, Z_DECKE + 0.1), (fx_post, Z_DECKE + 0.1),
            (fx_post, sx(fx_post)), (FANG_X0, sx(FANG_X0))]
    fang_in = [(u, min(v, Z_DECKE)) for u, v in fang]
    protrude(p, FRONT, "Mittelfang", IG_SYMMETRIC, E(2 * FANG_B2), polygon(fang, "Mittelfang"),
             area(fang_in) * 2 * FANG_B2, plane=p.plane(FRONT))

    # Bar on the antenna end of the module: it keeps the board end from lifting over the rib.
    rh = Z_DECKE - Z_PO - Vv["Antenne_D"] - LUFT_KLEIN
    protrude(p, TOP, "Riegel", DOWN, V("Z_Decke") - V("Z_PO") - V("Antenne_D") - LUFT_KLEIN,
             rect(RIEGEL_X, -RIEGEL_B2, RIEGEL_X + RIEGEL_L, RIEGEL_B2, "Riegel"),
             RIEGEL_L * 2 * RIEGEL_B2 * rh, plane=at_z(p, Z_DECKE))

    # Spring tongue over each button, cut free by a U-slot in the lid, with a plunger under its tip.
    fuge, fb2 = Vv["Fuge"], Vv["Feder_B"] / 2
    tx, ty, fl = Vv["Taster_X"], Vv["Taster_Y"], Vv["Feder_L"]
    r_out = fb2 + fuge
    slot_area = 2 * r_out * (fl - FEDER_VERSATZ) + PI * r_out ** 2 / 2
    schlitz = cut(p, TOP, "Federschlitz", DOWN, V("Decke") + 0.3,
                  xbar(V("Taster_Y") - V("Feder_B") / 2 - V("Fuge"), V("Taster_Y") + V("Feder_B") / 2 + V("Fuge"),
                       V("Taster_X") + FEDER_VERSATZ, V("Taster_X") + V("Feder_L"), "Federschlitz"),
                  slot_area * Vv["Decke"], plane=at_z(p, Z_TOP))
    tongue_area = 2 * fb2 * (fl - FEDER_VERSATZ) + PI * fb2 ** 2 / 2
    feder = protrude(p, TOP, "Feder", DOWN, V("Decke"),
                     xbar(V("Taster_Y") - V("Feder_B") / 2, V("Taster_Y") + V("Feder_B") / 2,
                          V("Taster_X") + FEDER_VERSATZ, V("Taster_X") + V("Feder_L") + 0.1, "Feder"),
                     tongue_area * Vv["Decke"], plane=at_z(p, Z_TOP))
    sb = STOESSEL_B
    p_bottom = Z_PO + Vv["Taster_H"] + Vv["Taster_Luft"]
    p_len = Z_DECKE - p_bottom
    stoessel = protrude(p, TOP, "Stoessel", DOWN, V("Z_Decke") + 0.1 - V("Z_PO") - V("Taster_H") - V("Taster_Luft"),
                        rect(tx - sb / 2, ty - sb / 2, tx + sb / 2, ty + sb / 2, "Stoessel"),
                        sb * sb * p_len, plane=at_z(p, Z_DECKE + 0.1))
    mirror(p, [schlitz], "Federschlitz gespiegelt", -slot_area * Vv["Decke"])
    mirror(p, [feder, stoessel], "Feder gespiegelt", tongue_area * Vv["Decke"] + sb * sb * p_len)

    # Logo engraved in the top, one cut per outline. The outlines are fixed polylines from logo.json.
    with open(os.path.join(HERE, "logo.json"), encoding="utf-8") as f:
        loops = json.load(f)["loops"]
    lx, ls = Vv["Logo_X"], Vv["Logo_S"]
    for i, loop in enumerate(loops, 1):
        pts = [(lx + ls * u, ls * v) for u, v in loop]
        if sum(a[0] * b[1] - b[0] * a[1] for a, b in zip(pts, pts[1:] + pts[:1])) < 0:
            pts = pts[::-1]                                  # counter-clockwise, see ccw()
        def outline(f, pts=pts):
            f.s.chain([(u / 1000, v / 1000) for u, v in pts])
        cut(p, TOP, f"Logo {i}", DOWN, V("Logo_T"), outline, area(pts) * Vv["Logo_T"], plane=at_z(p, Z_TOP))
    save(p, "deckel")


if __name__ == "__main__":
    what = sys.argv[1] if len(sys.argv) > 1 else "alle"
    steps = {"geometrie": [geometrie], "schale": [schale], "deckel": [deckel],
             "alle": [geometrie, schale, deckel]}[what]
    for step in steps:
        step()
        if step is not geometrie:
            export(step.__name__)
    if UNLINKED:
        print("not linked to geometrie.par:", ", ".join(UNLINKED))
