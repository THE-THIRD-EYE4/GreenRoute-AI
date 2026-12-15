# MAZERAT line follower — notes for the coding agent

Sketch: `mz1.ino` (same code as `mazerat_line_follower.ino` in the original repo).
Read this whole file before editing the sketch.
Track geometry, per-section handling and design notes: `TRACK_NOTES.md` and `track_map.png`.

## Hardware

- ESP32 DevKit ("ESP32 Dev Module"), Arduino-ESP32 **core 2.0.17** installed.
  The code supports core 2.x and 3.x through `pwmInit()` / `pwmWrite()`; keep that.
- TB6612FNG motor driver: PWMA 25, AIN1 26, AIN2 27, PWMB 14, BIN1 12, BIN2 13, STBY 23.
- 8 analog IR sensors, S1..S8 = GPIO 39, 36, 34, 35, 32, 4, 33, 15.
  Black reads HIGH (old code used threshold 3000 on 0..4095).
  GPIO 4 and 15 are ADC2: never enable WiFi/Bluetooth.
  S7 may really be wired to GPIO0 on the PCB; check with the `s` sensor view.
- Track: 4 cm black tape on a glossy light sheet, start/finish black boxes,
  90° corners, acute zig-zags, S-curves, a figure-8 X crossing, a diamond split/merge.
  The tape and sheet are SHINY: glare may make black read low.

## Build / upload / monitor (Windows, arduino-cli)

```
arduino-cli compile --fqbn esp32:esp32:esp32 mz1
arduino-cli upload  --fqbn esp32:esp32:esp32 -p COM5 mz1
arduino-cli monitor -p COM5 -c baudrate=115200
```

Replace COM5 with the real port (`arduino-cli board list`).
Close the Arduino IDE Serial Monitor before uploading, or the port is busy.

## Serial commands (115200 baud)

`s` live sensor view · `m` motor test (lift wheels) · `c` calibrate · `p` print
calibration · `e` erase calibration · `r` run · `b` run from start box · `x` stop

## Rules learned the hard way

- Do NOT use a sketch-defined type (enum/struct) as a function parameter.
  The Arduino IDE adds function declarations above the enum and the build
  fails ("RobotState was not declared"). Use bool/int instead.
- `Kd` is per SECOND (loop runs at 1 kHz). The old code's Kd 20 per ~2.5 ms
  loop equals about 0.05 here. Kd = 4 made the robot shake and lose the line.
- These motors barely move below ~120 PWM. Keep all speeds at or above ~130.
- Boot calibration wiggle is off (`AUTO_CALIBRATE_ON_BOOT = false`).
  A fixed ~3000 threshold is used unless `USE_SAVED_CALIBRATION = true`.

## Current status (not yet working on the track)

1. First version wiggled at boot, moved too slowly and lost the line
   (fixed: Kd, speeds, no boot wiggle).
2. Latest report: the robot **spins on the spot forever in one direction**.
   That means one motor turns backwards. Fix with ONE flag:
   - spins clockwise (seen from above)  -> `RIGHT_MOTOR_REVERSED = false`
   - spins anticlockwise                -> `LEFT_MOTOR_REVERSED  = true`
   - if it then drives backwards        -> set both to `true`
   Confirm with the `m` motor test: each "forward" must roll the robot forward.
   Not yet confirmed which motor it is.

## Next steps, in order

1. Motor directions: run `m`, fix the flags until both "forward" steps go forward.
2. Steering side: send `s`, move the line under the LEFT sensors. `pos` must go
   negative. If positive, set `SENSORS_REVERSED = true`.
3. Sensor levels: read the `RAW` values from `s` with the line under the middle
   sensors and with only white below. If black is not clearly above ~3060 and
   white clearly below ~2940, change `DEFAULT_WHITE` / `DEFAULT_BLACK` so their
   midpoint sits between the real white and black readings.
4. Only then tune on the track: Kp, Kd, speeds, junction and turn timings
   (section 5 of the sketch), FORK_BIAS for the diamond.

Make one change at a time, re-upload, and test on the robot. Don't guess
several settings at once.
