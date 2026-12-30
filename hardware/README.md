# Case of the receiver

Belt pack, 77.8 x 123.8 x 28.8 mm without clip and knob. The step by step guide is in [`docs/HOWTO.md`](../docs/HOWTO.md).

| File | Part | Print time (Bambu Lab P2S) |
|---|---|---|
| `stl/receiver_tub.stl` | box with mounts for all modules | 1 h 31 min, 47 g |
| `stl/receiver_lid.stl` | lid | in the full set |
| `stl/receiver_clip.stl` | belt clip | in the full set |
| `stl/receiver_cradle.stl` | snap-in cradle for the 18650 cell, up to 19.0 mm thick | about 1 h, 6 g |
| `stl/pcb_template.stl` | template of the carrier board: outline and all holes | 46 min, 4 g |
| `stl/switch_gauge.stl` | test piece, switch opening 12.0 / 12.5 / 13.0 mm wide | a few minutes |
| `3mf/receiver_case_print.3mf` | tub, lid, clip and cradle on one plate | about 3 h 10 min, 90 g |
| `3mf/*_print.3mf` | the single parts as Bambu Studio projects | see above |
| `receiver_case.step` | the four parts in assembled position, for CAD programs | |

All STL files are turned the way they should be printed. PLA, 0.4 mm nozzle, 0.2 mm layers, **no supports**.

- **Clip:** 4 walls and 40 % infill, because it bends.
- **Cradle:** standing upright, with a 5 mm brim. Tear the brim off afterwards.
- **Template:** 100 % infill.

## Screws

Pilot holes are 2.6 mm (M3) and 2.1 mm (M2.5). The screws cut their own thread, no nuts or inserts. Tighten them by hand.

| Where | Count | Screw |
|---|---|---|
| clip, from inside the tub (do this first) | 4 | M3 x 8 countersunk |
| lid | 2 | M3 x 8 pan or button head |
| cell cradle | 1 | M3 x 8 pan or button head |
| carrier board | 2 | M2.5 x 6, **not longer**: 8 mm would go through the back |
| DAC, lower two holes | 2 | M2.5 x 6 |
| MT3608 | 1 | M2.5 x 6 |

Heads at most 6 mm in diameter.

## Fit

- The DAC may have pin headers on its lower side. Solder wires to them: Dupont plugs are too long.
- The MT3608 goes under the hook with its upper edge first, then one screw holds the lower edge.
- The TP4056 lies in guides without a screw. A drop of glue or tape keeps it in place.
- The left row of the ESP32 socket has three pins above the board supports: cut them flush (red X in the solder drawing).

## Changing the model

```sh
pip install cadquery
cd cad
python receiver_case.py     # writes stl/*.stl and receiver_case.step, and reports parts that overlap
python pcb_template.py      # writes stl/pcb_template.stl
```
All sizes are at the top of the functions in `receiver_case.py`, in mm.
