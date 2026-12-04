# Hardware

The program works with any ESP32-C5 board (see the main README). These are boards made for
this project: a USB stick whose board edge is the USB-A plug, with a reset and a boot
button, a status LED and a few GPIO pads.

![c5-stick-h4, parts side: reset and boot button, LED and GPIO pads](pcb/c5-stick-h4/board-parts.png)
![c5-stick-h4, module side: the USB-A contacts and the ESP32-C5 module](pcb/c5-stick-h4/board-module.png)

| Board | ESP32-C5 | Status |
|---|---|---|
| [c5-stick-h4](pcb/c5-stick-h4) | module ESPC5-32-H4 | Built and tested. LED on GPIO23 |
| [c5-stick-mini](pcb/c5-stick-mini) | module ESP32-C5-MINI-1 | **Not built, not tested** |
| [c5-stick-chip](pcb/c5-stick-chip) | ESP32-C5 chip, no module | **Not built, not tested. Layout not finished**: schematic and BOM only |

Each folder holds the files EasyEDA Pro exports:

- `schematic.pdf`: the schematic
- `gerber.zip`: Gerber and drill files for the board maker
- `bom.csv`: parts list with LCSC part numbers, for assembly at JLCPCB
- `cpl.csv`: part positions for assembly

`bom.csv` and `cpl.csv` are UTF-16 text with tabs, as EasyEDA writes them; JLCPCB takes
them as they are.

## Board thickness

The tested stick was ordered 1.6 mm thick, the JLCPCB default. A USB-A port expects a
thicker plug, so a 1.6 mm board needs a printed spacer on the plug to sit firmly; the case
will have one built in. Alternatively, order the board 2.0 mm thick (not tried).

Before ordering an untested board, check the schematic and the layout yourself. Set the
LED pin in the program (*Settings > LED on the stick*) to the GPIO the schematic shows.

## Case

A printed two-part case for c5-stick-h4, tested in print:

![c5-stick-h4 in its closed case](c5-stick-case.png)
![The board in the shell, lid removed](c5-stick-case-open.png)


- `c5-stick-schale-druck.stl`: the shell (floor, side walls, front wall around the USB tongue with
  the 0.5 mm shim under it). Print it on its underside, so the shim lies flat on the bed.
- `c5-stick-deckel-druck.stl`: the lid with the end cap, two spring tongues over the buttons and the
  C5 logo, already turned upside down for printing. `c5-stick-deckel-druck.3mf` is the same lid with
  the logo as a second part for a two-colour print (Bambu Studio format).
- `c5-stick-schale.step`, `c5-stick-deckel.step`: the parts as STEP solids.

All parts print without support (0.4 mm nozzle, 0.2 mm layers).

Assembly: slide the board into the shell from the back, tongue first through the front ring,
lifting its end over the floor rib at the last millimetre. Lay the lid on about 2 mm too far
back, let its hooks drop into the side walls and slide it forward until it snaps in.

The parts are built in Solid Edge by `cad/bauen.py` (`python bauen.py alle`; Windows,
pywin32). `cad/geometrie.py` holds every dimension; the script writes `cad/geometrie.par`,
`cad/schale.par` and `cad/deckel.par` and exports the STEP files.
