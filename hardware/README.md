# Hardware

The program works with any ESP32-C5 board (see the main README). These are boards made for
this project: a USB stick whose board edge is the USB-A plug, with a reset and a boot
button, a status LED and a few GPIO pads.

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

A case for the stick will follow as STEP files.
