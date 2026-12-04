# Hardware

The program works with any ESP32-C5 board (see the main README). c5-stick-h4 is a board made
for this project and tested with it: a USB stick whose board edge is the USB-A plug, with the
module ESPC5-32-H4, a reset and a boot button, a status LED on GPIO23 and a few GPIO pads.

![c5-stick-h4, top: USB-A contacts, reset and boot button, LED and the ESP32-C5 module](pcb/c5-stick-h4/board-top.png)
![c5-stick-h4, bottom: the table of GPIO pads](pcb/c5-stick-h4/board-bottom.png)

[pcb/c5-stick-h4](pcb/c5-stick-h4) holds the files EasyEDA Pro exports:

- `schematic.pdf`: the schematic
- `gerber.zip`: Gerber and drill files for the board maker
- `bom.csv`: parts list with LCSC part numbers, for assembly at JLCPCB
- `cpl.csv`: part positions for assembly

`bom.csv` and `cpl.csv` are UTF-16 text with tabs, as EasyEDA writes them; JLCPCB takes
them as they are.

## Board thickness

The tested stick was ordered 1.6 mm thick, the JLCPCB default. A USB-A port expects a
thicker plug, so a 1.6 mm board needs a 0.5 mm spacer under the plug to sit firmly. The case
below has it built in. Alternatively, order the board 2.0 mm thick (not tried).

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
