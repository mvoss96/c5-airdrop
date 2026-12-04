"""Base table of the C5-Stick case (values in mm) and the helper formulas derived from it.

geometrie.par holds BASE as variables; both parts link them and define HELPERS themselves.
World coordinates: x along the stick from the tip of the USB tongue (x = 0) towards the antenna,
y across, z up. z = 0 is the underside of the shim under the USB tongue, the board lies at z = Boden.
"""
from formen import Expr

BASE = {
    "Platine_D": 1.5,          # board thickness as ordered
    "Platine_B": 19.58,        # board width
    "Platine_L": 38.77,        # board length from the tongue tip
    "USB_B": 11.98,            # width of the USB tongue
    "Modul_Ende": 45.33,       # end of the ESP32 module (it overhangs the board end)
    "Modul_H": 3.1,            # module height above the board
    "Antenne_D": 0.85,         # module board at the antenna end, behind the board end
    "Boden": 0.5,              # shim under the USB tongue; board + shim = 2.0 thick USB plug
    "Boden_D": 0.5,            # floor under the board; its underside is level with the shim, both on the bed
    "Wand": 1.0,               # side walls and back wall
    "Decke": 0.8,              # lid plate, also the spring tongues
    "Spiel": 0.2,              # clearance of the tongue slot and around the cap
    "Luft": 0.2,               # air beside the board and above the module
    "Front_X": 10.9,           # front face of the sleeve
    "Front_D": 1.0,            # front wall; it rings the tongue and its inside stops the shoulder of the board
    "Taster_X": 14.0,          # button centre, x
    "Taster_Y": 3.0,           # button centre, distance from the middle
    "Taster_H": 1.95,          # button height above the board
    "Taster_Luft": 0.15,       # air between plunger and button
    "Feder_B": 2.6,            # width of the spring tongue over a button
    "Feder_L": 5.5,            # length of the spring tongue from the button centre to its root
    "Fuge": 0.5,               # slot around the spring tongue
    "Ecke_R": 0.8,             # rounded long edges, the same at top and bottom; leaves 0.5 at the floor corner
    "Kante_R": 0.6,            # rounded edges of the front and back faces
    "Schulter_X": 12.0,        # slanted shoulder of the board: x at the edge of the USB tongue
    "Schulter_S": 0.658,       # slope of the shoulder, x per y towards the board edge
    "Anlage_Spiel": 0.15,      # gap between the board and the shoulder stops and the rib
    "Logo_X": 32.5,            # centre of the logo on the top
    "Logo_T": 0.4,             # depth of the engraved logo; two 0.2 layers for the inlay in a second colour
    "Logo_S": 1.35,            # scale of the logo from logo.json
}

HELPERS = {
    "Bi": "Platine_B / 2 + Luft",              # inside of the side wall
    "Ba": "Bi + Wand",                         # outside of the sleeve
    "Z_PO": "Boden + Platine_D",               # board top
    "Z_Decke": "Z_PO + Modul_H + Luft",        # inside of the lid; the joint between shell and lid
    "Z_Top": "Z_Decke + Decke",                # top of the stick
    "Z_Unten": "Boden - Boden_D",              # underside of the shell
    "X_Innen": "Front_X + Front_D",            # inside of the front wall
    "X_Ende": "Modul_Ende + Luft + 0.1",       # end of the shell, inside of the back wall of the lid
    "X_Hinten": "X_Ende + Wand",               # back end of the stick
    "Schlitz_B2": "USB_B / 2 + Spiel",         # half width of the tongue slot in the front wall
    "Anschlag_X": "Platine_L + Anlage_Spiel",  # floor rib just behind the board end; it takes the plug-in force
}


def values():
    known = dict(BASE)
    for name, formula in HELPERS.items():
        known[name] = eval(formula, {}, dict(known))
    return known


VALUES = values()


def V(name):
    """Base or helper variable as Expr."""
    return Expr(VALUES[name], name)
