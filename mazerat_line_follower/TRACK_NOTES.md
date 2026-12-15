# MAZERAT: track analysis and robot design notes

Measured from `Videosubmissionround.dxf` (units: mm). Map: `track_map.png`.

## The track

- Board 2000 x 2000 mm. Path length about 15 m.
- Line width about 37 mm (3.7 cm).
- Start box (bottom left) and finish box (top right): solid black, about 200 x 200 mm.

| # | Section | What the robot meets | How the code handles it |
|---|---------|----------------------|-------------------------|
| 1 | Start box | 200 mm of solid black | Drives straight out until a normal line appears |
| 2 | Diamond | Line splits at ±27°, branches 220 mm long and 200 mm apart, then they rejoin | Follows one branch (`FORK_BIAS`, -1 = left); either branch works |
| 3 | Squiggles | Wavy curves with radius down to about 20 mm, almost sharp kinks | PD steering, slows to `CURVE_SPEED`, inner wheel may reverse |
| 4 | Lightning spike | Two 135° turns (45° inside angle) | Junction probe, then pivot search |
| 5 | Trapezoid | One 120° turn, one 60° turn, one 90° corner | Junction probe, then pivot search |
| 6 | Figure-8 loop | Diagonal line crosses itself at 90° (X), loop is a 270° arc of radius 200 mm | At the X the line continues straight ahead, so the robot goes straight |
| 7 | Hairpin waves | Three tall U-turns with radius about 30 mm | PD steering, slow in curves |
| 8 | Zig-zag spikes | Turns up to about 150° (inside angle 30 to 45°), 170 mm legs | Junction probe or line-lost pivot toward the side the line went |
| 9 | S-hairpins | 225° and 270° arcs of radius about 120 mm | PD steering |
| 10 | Finish box | 200 mm of solid black | All black for `FINISH_MS` after `MIN_RUN_MS`, then stop |

Why the finish settings are safe: the X crossing is only about 40 mm of solid black,
but the finish box is about 200 mm. `FINISH_MS = 300` and `MIN_RUN_MS = 8000` mean
the robot won't mistake the X crossing or the start box for the finish.

## Settings tuned to this track

| Setting | Value | Reason |
|---------|-------|--------|
| `Kp` | 90 | Curves down to about 20 mm radius need strong steering |
| `CURVE_SPEED` | 135 | Slow in tight curves but above the motor stall point (~120) |
| `SIDE_JUNCTION_COUNT` | 5 | With a 37 mm line, a 90° branch to one side covers about 5 sensors |
| `TURN_TIMEOUT_MS` | 1500 | The zig-zag needs pivots of up to about 150° |
| `FINISH_MS` | 300 | Longer than the X crossing, shorter than the finish box |
| `MIN_RUN_MS` | 8000 | The track is about 15 m, so no run is shorter than this |
| `FORK_BIAS` | -1 | Takes the left branch of the diamond; both branches rejoin |

These values come from the track drawing, not from test runs. Expect to tune them on the real track.

## Robot design suggestions for this track

- **Sensor pitch:** with a 37 mm line, 12 to 15 mm between sensors puts 2 or 3 sensors on the line. That gives a smooth position reading.
- **Sensor bar width:** about 100 to 110 mm (8 sensors). That's wide enough to see a 90° branch on either side.
- **Sensor distance from the wheel axle:** the long arm in your video helps at speed but hurts in the 20 to 30 mm radius curves and the 150° spikes. If it keeps losing the line there, a shorter arm of about 60 to 80 mm in front of the axle will help.
- **Sensor height:** 3 to 8 mm above the track. Your tape and sheet are glossy, so tilting the sensors slightly or adding a small shield against room light reduces glare.
- **Speed:** start slow (current settings). Raise `STRAIGHT_SPEED` only after the robot completes a full lap.

## Things not in the drawing

The DXF only gives the shape of the track. The robot follows the line with its sensors and can't use the map to know where it is, because it has no wheel encoders. The map was used to choose the settings above.
