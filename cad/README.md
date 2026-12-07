# deskbot CAD (Haru, Mina, Tony, Tony v2)

> **Work in progress — the CAD is not final.**
> - The neck is the **r34 quarter-turn twist-lock** (bayonet). It has been modelled and interference-checked in CAD only; nothing has been printed and test-fitted yet.
> - The **NFC belly pocket is still pending** (the body currently has only stand-in geometry for the NFC reader).
> - Dimensions, part splits and file names may change between revisions. Verify fit before printing a full set.

Exported from the parametric Fusion model `Desk Buddy Rebuild` (revision `r34: quarter-turn twist-lock neck`). All STL files are in **millimetres**, fine mesh refinement, binary format. Each part is exported in its own component coordinates (not in assembly position).

## Files

| File | What it is |
|---|---|
| `deskbot_assembly.step` | Whole assembly (3 bodies + arms + 4 heads laid out side by side) as one STEP file, **without** third-party vendor models. |
| `body_front.stl`, `body_back.stl` | Shared torso halves (all robots use the same Body). Body top has the twist-lock entry notches, L-slots, stops and detent recesses. |
| `foot_left.stl`, `foot_right.stl` | Legs/feet (print one of each). |
| `arm_left.stl`, `arm_right.stl` | Arms. |
| `haru_head_front.stl`, `haru_head_back.stl`, `haru_head_bezel.stl` | Haru (cloud-shaped) head halves and the Ø51 screen bezel ring. |
| `mina_head_front.stl`, `mina_head_back.stl`, `mina_head_bezel.stl` | Mina (hex) head halves and bezel. |
| `tony_head_front.stl`, `tony_head_back.stl`, `tony_head_bezel.stl` | Tony (teardrop, v1) head halves and bezel. |
| `tony_v2_head_front.stl`, `tony_v2_head_back.stl`, `tony_v2_head_bezel.stl` | Tony v2 (upright) head halves and bezel. |

No `.f3d` is included: a Fusion archive always contains the vendor models, and making a copy without them would require editing the source design, so it was skipped.

## Twist-lock neck (r34)

- 3 L-shaped bayonet lugs on each head plug, deliberately **asymmetric** (at 20°, 130° and 255°), so the head only fits in one orientation.
- Lock rotation about 38°; the locked position leaves the screen facing forward.
- Lugs are ~8.2 mm wide with a 45° chamfer on top (no supports needed for the lugs); each lug has a small printed bump that clicks into a detent recess in the Body top wall.
- About 0.25 mm print clearance between lugs and slots. Ø16 mm wire bore kept; leave a slack loop of wire inside the head.
- Interference check at the locked pose: Mina ~13 mm³ (sliver contact), Haru ~4 mm³, Tony and Tony v2 0 mm³.
- Known gaps: Tony and Tony v2 only received the lugs (no shoulder relief cuts yet), and Haru's third lug has a small contact patch with the plug. Test-print the neck first and expect to tune lug/slot clearance.

## Print notes

- Material: PLA or PETG. Layer height 0.2 mm, 3+ perimeters, ~20% infill is a reasonable start.
- Print every half with its flat split face on the bed. No supports are expected for the lugs (45° chamfers). Overhangs in the body ports and arm/leg sockets and the head screen pocket have not been slicer-verified, so check your slicer preview and add supports where needed.
- Small parts such as the bezels print flat and fast; print them in a contrasting colour if you like.
- Tolerances: slot/lug clearance of 0.25 mm is tuned for a 0.4 mm nozzle at 0.2 mm layers; adjust for your printer.
- Fasteners: if your build still uses M2 screws with M2 heat-set inserts for closing the halves or mounting boards, check the matching holes/bosses in your print before assembly. The old M2 neck screws are replaced by the twist-lock.
- Electronics are modelled as clearance only. The model uses stand-ins for the LiPo battery, its cradle, the NFC reader (PN532 and NTAG disc) and the boost converter, with real dimensions only where noted in the design. Those stand-ins are not part of the exports.

## Third-party models (deliberately excluded)

The CAD design uses vendor models for fit checking. They are **not** redistributed here; each is under its own license/terms from its maker. Download them from the official sources if you want to open the full design:

- **Waveshare ESP32-S3-Touch-AMOLED-1.75** (round 1.75" AMOLED touch display board): https://www.waveshare.com/wiki/ESP32-S3-Touch-AMOLED-1.75 (3D model/STEP in the resources section of the wiki).
- **Adafruit 815**: 16-channel PWM/servo driver (PCA9685) and **Adafruit 1143**: Micro servo MG90D. Both from the official Adafruit CAD repository: https://github.com/adafruit/Adafruit_CAD_Parts (folders `815 Servo Driver 16 Channel` and `1143 Micro Servo - High Torque Metal Gear`).
- Servo pockets were fit-checked against Adafruit's MG90D model, which has the same body size as the MG90S in the BOM. Buy the MG90S.
- Stand-in placeholder models (battery, battery cradle, PN532 NFC reader, NTAG disc, boost converter) were generic boxes and are also excluded.

Apache-2.0 applies only to the original deskbot parts in this folder, not to the third-party models above.
