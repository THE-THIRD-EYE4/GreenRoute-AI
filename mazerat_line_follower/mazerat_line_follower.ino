/*
  ============================================================
        MAZERAT  -  ESP32 LINE FOLLOWER  (v2, PCB version)
  ============================================================

  Board        : ESP32 Dev Module   (Arduino-ESP32 core 2.x or 3.x)
  Motor driver : TB6612FNG
  Sensors      : 8 analog IR sensors (S1 = far LEFT ... S8 = far RIGHT)
  Track        : 4 cm BLACK line on WHITE, start/finish boxes

  TRACK GEOMETRY (measured from Videosubmissionround.dxf, 2 m x 2 m)
  ------------------------------------------------------------
   - Line width ~37 mm. Total path ~15 m.
   - Start box / finish box: solid black ~200 x 200 mm.
   - Tightest curves (squiggles, hairpin waves): radius ~20-30 mm,
     i.e. almost sharp kinks -> robot slows down in curves.
   - Zig-zag spikes: turns up to ~150 deg (inside angle ~30-45 deg).
   - Lightning spike: two 135 deg turns. Trapezoid: 120 deg turn.
   - S-hairpins at the top: 225-270 deg arcs, radius ~120 mm.
   - Figure-8 loop: 270 deg arc, radius ~200 mm, X crossing at 90 deg
     (both lines 37 mm) -> drive STRAIGHT through.
   - Diamond: branches split at +-27 deg, 220 mm sides, 200 mm apart,
     both branches rejoin -> either branch is fine (FORK_BIAS).

  WHAT THIS VERSION HANDLES (all of it is on the video-round map)
  ------------------------------------------------------------
   - Start box (all black)       -> drives straight out of it
   - Smooth curves / S-waves     -> PD on an analog-interpolated position,
                                    slows down automatically in curves,
                                    inner wheel may run backwards
   - 90 deg corners              -> "junction probe": drive over the corner,
                                    if the line ends, pivot to the side seen
   - Acute zig-zag spikes        -> same probe + pivot search
   - X crossing (figure 8 loop)  -> line continues after the wide patch,
                                    so it goes STRAIGHT through
   - Diamond split / merge       -> two separate black runs: follows the
                                    one nearest to where the line was;
                                    on a tie uses FORK_BIAS (left/right)
   - Line lost                   -> short straight, then pivot search
                                    towards the side the line was last seen
   - Finish box                  -> all black for FINISH_MS -> stop

  HOW TO START
  ------------------------------------------------------------
   * Power on with the robot INSIDE the start box (all sensors black)
       -> waits START_DELAY_MS, then runs, using the saved calibration.
   * Power on with the robot ON A LINE (not in the box)
       -> waits START_DELAY_MS, then follows the line (no wiggle).
   * Uses a fixed threshold (~3000, like your old code) unless you set
     USE_SAVED_CALIBRATION = true after a good 'c' calibration.

  SERIAL COMMANDS (115200 baud, USB connected)
  ------------------------------------------------------------
     s : live sensor view (raw values, 0-1000 values, pattern, position)
     c : calibrate now          p : print calibration
     e : erase calibration      m : motor test (checks directions)
     r : run (follow from here) b : run from start box
     x : stop
*/

#include <Arduino.h>
#include <Preferences.h>

// ============================================================
// 1. PINS  (from your PCB schematic / old code)
// ============================================================

#define PWMA 25
#define AIN1 26
#define AIN2 27

#define PWMB 14
#define BIN1 12
#define BIN2 13

#define STBY 23

const uint8_t NUM_SENSORS = 8;

//                                       S1  S2  S3  S4  S5  S6 S7  S8
const uint8_t SENSOR_PIN[NUM_SENSORS] = {39, 36, 34, 35, 32, 4, 33, 15};

// true  = sensor reading goes UP on black (your old code: black > 3000)
// false = sensor reading goes DOWN on black
const bool LINE_READS_HIGH = true;

// Robot steers AWAY from the line (line on the left, robot turns right)?
// Then your S1 is physically on the RIGHT side: set this to true.
const bool SENSORS_REVERSED = false;

// ============================================================
// 2. MOTOR / PWM SETTINGS
// ============================================================

#define PWM_FREQ 1000   // you can try 20000 for quieter motors (retune speeds)
#define PWM_RES  8      // 0..255

// Works on BOTH Arduino-ESP32 core 2.x (ledcSetup/ledcAttachPin, channels)
// and core 3.x (ledcAttach/ledcWrite on the pin).
#define PWMA_CH 0
#define PWMB_CH 1

#if defined(ESP_ARDUINO_VERSION_MAJOR) && (ESP_ARDUINO_VERSION_MAJOR >= 3)
  #define LEDC_CORE3 1
#else
  #define LEDC_CORE3 0
#endif

void pwmInit() {
#if LEDC_CORE3
  ledcAttach(PWMA, PWM_FREQ, PWM_RES);
  ledcAttach(PWMB, PWM_FREQ, PWM_RES);
#else
  ledcSetup(PWMA_CH, PWM_FREQ, PWM_RES);
  ledcSetup(PWMB_CH, PWM_FREQ, PWM_RES);
  ledcAttachPin(PWMA, PWMA_CH);
  ledcAttachPin(PWMB, PWMB_CH);
#endif
}

void pwmWrite(uint8_t pin, uint32_t duty) {
#if LEDC_CORE3
  ledcWrite(pin, duty);
#else
  ledcWrite(pin == PWMA ? PWMA_CH : PWMB_CH, duty);
#endif
}

// Matches your old forwardMotor():
//   left  forward = AIN1 HIGH, AIN2 LOW
//   right forward = BIN1 LOW,  BIN2 HIGH
// If a wheel spins the wrong way in the motor test ('m'), flip its flag.
const bool LEFT_MOTOR_REVERSED  = false;
const bool RIGHT_MOTOR_REVERSED = true;

// ============================================================
// 3. SPEED SETTINGS  (PWM 0..255)
// ============================================================

// Your motors barely move below ~120 PWM, so nothing here goes lower.
int   STRAIGHT_SPEED  = 180;  // base speed when the line is centred
int   CURVE_SPEED     = 135;  // base speed when the line is at the edge
int   MAX_PWM         = 230;  // max forward PWM on any wheel
int   MAX_REVERSE     = 80;   // inner wheel may go backwards this much in sharp curves
int   JUNCTION_SPEED  = 150;  // speed while crossing corners/crossings
int   TURN_SPEED      = 160;  // pivot speed for 90 deg / acute turns
int   TURN_SLOW_SPEED = 130;  // pivot speed once the line is close to centre
int   START_SPEED     = 170;  // speed leaving the start box
int   CAL_SPEED       = 150;  // pivot speed during calibration ('c' command)
float ACCEL_PER_MS    = 0.5;  // how fast base speed may rise (PWM per ms)

// ============================================================
// 4. PD CONTROL
// ============================================================
// error = line position, -1.0 (under S1, left) .. +1.0 (under S8, right)

float Kp       = 90.0;  // PWM per unit error (track has ~20 mm radius kinks)
float Kd       = 0.05;  // PWM per (unit error / second). 0.05 = same as your old
                        // Kd 20 at the old ~2.5 ms loop. Robot wobbles? raise it a bit.
float D_FILTER = 0.35;  // 0..1, low-pass on derivative (lower = smoother)

// ============================================================
// 5. TRACK BEHAVIOUR
// ============================================================

int      FORK_BIAS            = -1;   // -1 = take LEFT branch at diamond/T, +1 = RIGHT
float    FORK_TIE             = 0.30; // two runs this close in distance count as a "tie"
uint8_t  SIDE_JUNCTION_COUNT  = 5;    // black run touching an edge this long = corner
                                      // (37 mm line + 90 deg branch to one side)
uint8_t  JUNCTION_CONFIRM     = 2;    // readings in a row before treating as junction
uint16_t JUNCTION_MAX_MS      = 400;  // max time driving straight over a junction
uint16_t TURN_ADVANCE_MS      = 30;   // extra forward drive before a pivot
uint16_t TURN_BLIND_MS        = 40;   // ignore centre sensors at start of a pivot
uint16_t TURN_TIMEOUT_MS      = 1500; // give up pivoting one way after this
                                      // (zig-zag spikes need up to ~150 deg)
uint16_t BRAKE_MS             = 15;   // reverse pulse to stop a pivot
uint16_t LOST_STRAIGHT_MS     = 60;   // centred line vanished: go straight this long first
uint16_t FINISH_MS            = 300;  // all black this long = finish box (box ~200 mm,
                                      // X crossing only ~40 mm, so no false finish)
uint32_t MIN_RUN_MS           = 8000; // never finish before this (track is ~15 m)
uint16_t FINISH_EXTRA_MS      = 150;  // roll into finish box before stopping
uint16_t START_DELAY_MS       = 1500; // wait after power-on before starting
uint16_t CAL_SWEEP_MS         = 350;  // one calibration swing (increase if outer
                                      // sensors don't reach the line)
bool     AUTO_CALIBRATE_ON_BOOT = false; // true = wiggle-calibrate at power-on
bool     USE_SAVED_CALIBRATION  = false; // false = fixed threshold ~3000 like your old code
                                         // true  = use the values saved by 'c'
bool     DEBUG_RUN            = false; // print state while running (slows a bit)

const uint32_t LOOP_US = 1000;        // control loop period (1 kHz)

// ============================================================
// 6. SENSOR CALIBRATION DATA
// ============================================================

// Defaults if no calibration is saved: midpoint 3000 = your old threshold
const uint16_t DEFAULT_WHITE = 2000;
const uint16_t DEFAULT_BLACK = 4000;
const uint16_t MIN_CAL_RANGE = 800;   // a sensor must change at least this much

const int BLACK_ON  = 530;            // 0..1000 scale, hysteresis
const int BLACK_OFF = 470;            // (with defaults: black > ~3060, white < ~2940)

uint16_t calMin[NUM_SENSORS];
uint16_t calMax[NUM_SENSORS];

Preferences prefs;

// ============================================================
// 7. STATE
// ============================================================

enum RobotState {
  ST_IDLE,
  ST_START_BOX,
  ST_FOLLOW,
  ST_FINISHED,
  ST_LOST,
  ST_SENSOR_VIEW
};

RobotState state = ST_IDLE;

uint16_t raw[NUM_SENSORS];
int16_t  val[NUM_SENSORS];      // 0 = white .. 1000 = black
bool     blk[NUM_SENSORS];      // black with hysteresis
uint8_t  blackCount = 0;

int8_t   runStart[4], runEnd[4];
uint8_t  runCount = 0;

float    linePos   = 0;         // last valid position -1..+1
int8_t   lastSide  = -1;        // -1 left, +1 right: where the line was last off-centre

float    prevError = 0;
float    dFilt     = 0;
bool     pdFresh   = true;
float    baseNow   = 0;

uint8_t  junctionHits = 0;
uint8_t  boxExitHits  = 0;
uint32_t lostSince    = 0;
uint32_t runStartMs   = 0;
uint32_t lastLoopUs   = 0;
uint32_t lastPrintMs  = 0;

// ============================================================
// 8. MOTORS
// ============================================================

void driveOne(uint8_t in1, uint8_t in2, uint8_t pwmPin, int speed, bool reversed) {
  if (reversed) speed = -speed;
  speed = constrain(speed, -255, 255);

  if (speed > 0) {
    digitalWrite(in1, HIGH);
    digitalWrite(in2, LOW);
  } else if (speed < 0) {
    digitalWrite(in1, LOW);
    digitalWrite(in2, HIGH);
    speed = -speed;
  } else {
    digitalWrite(in1, LOW);   // coast
    digitalWrite(in2, LOW);
  }
  pwmWrite(pwmPin, speed);
}

// Signed speeds: + forward, - backward
void setMotors(int left, int right) {
  driveOne(AIN1, AIN2, PWMA, left,  LEFT_MOTOR_REVERSED);
  driveOne(BIN1, BIN2, PWMB, right, RIGHT_MOTOR_REVERSED);
}

// TB6612 short brake (IN1 = IN2 = HIGH)
void brakeMotors() {
  digitalWrite(AIN1, HIGH); digitalWrite(AIN2, HIGH);
  digitalWrite(BIN1, HIGH); digitalWrite(BIN2, HIGH);
  pwmWrite(PWMA, 255);
  pwmWrite(PWMB, 255);
}

void stopMotors() {
  setMotors(0, 0);
}

// ============================================================
// 9. SENSORS
// ============================================================

inline uint8_t sensorPin(uint8_t i) {   // logical sensor i (0 = left) -> GPIO
  return SENSOR_PIN[SENSORS_REVERSED ? (NUM_SENSORS - 1 - i) : i];
}

inline float sensorX(uint8_t i) {          // S1 = -1.0 ... S8 = +1.0
  return (i - 3.5f) / 3.5f;
}

void readSensors() {
  blackCount = 0;
  for (uint8_t i = 0; i < NUM_SENSORS; i++) {
    raw[i] = analogRead(sensorPin(i));

    int32_t range = (int32_t)calMax[i] - (int32_t)calMin[i];
    if (range < 1) range = 1;
    int32_t v = ((int32_t)raw[i] - (int32_t)calMin[i]) * 1000 / range;
    v = constrain(v, 0, 1000);
    if (!LINE_READS_HIGH) v = 1000 - v;
    val[i] = v;

    if (v > BLACK_ON)       blk[i] = true;
    else if (v < BLACK_OFF) blk[i] = false;   // in between: keep old value

    if (blk[i]) blackCount++;
  }

  // Find separate black "runs" (needed for forks / crossings)
  runCount = 0;
  for (uint8_t i = 0; i < NUM_SENSORS; i++) {
    if (!blk[i]) continue;
    if (i == 0 || !blk[i - 1]) {
      runStart[runCount] = i;      // max 4 runs with 8 sensors
      runEnd[runCount]   = i;
      runCount++;
    } else {
      runEnd[runCount - 1] = i;
    }
  }
}

bool centreBlack() { return blk[3] || blk[4]; }
bool middleBlack() { return blk[2] || blk[3] || blk[4] || blk[5]; }
bool leftEdge()    { return blk[0] && blk[1]; }
bool rightEdge()   { return blk[6] && blk[7]; }

// Corner / crossing / box: (almost) everything black, or one long run
// from the middle out to an edge.
bool isJunctionPattern() {
  if (blackCount >= 7) return true;
  for (uint8_t r = 0; r < runCount; r++) {
    uint8_t len = runEnd[r] - runStart[r] + 1;
    bool touchesEdge = (runStart[r] == 0) || (runEnd[r] == NUM_SENSORS - 1);
    if (touchesEdge && len >= SIDE_JUNCTION_COUNT) return true;
  }
  return false;
}

// Picks the black run to follow and updates linePos. false = no line.
bool findLine() {
  if (runCount == 0) return false;

  uint8_t best = 0;

  if (runCount > 1) {
    float bestD = 99, secondD = 99;
    for (uint8_t r = 0; r < runCount; r++) {
      float c = sensorX(0) + (runStart[r] + runEnd[r]) * 0.5f / 3.5f;  // centre of run
      float d = fabsf(c - linePos);
      if (d < bestD) { secondD = bestD; bestD = d; best = r; }
      else if (d < secondD) { secondD = d; }
    }
    // Symmetric split (diamond / Y): use the preferred side
    if (secondD - bestD < FORK_TIE) {
      best = (FORK_BIAS < 0) ? 0 : runCount - 1;
    }
  }

  // Analog weighted average over the run +1 sensor each side
  int8_t a = max(0, runStart[best] - 1);
  int8_t b = min((int)NUM_SENSORS - 1, runEnd[best] + 1);

  float sumW = 0, sumX = 0;
  for (int8_t i = a; i <= b; i++) {
    sumW += val[i];
    sumX += val[i] * sensorX(i);
  }
  if (sumW > 0) linePos = sumX / sumW;

  if (linePos < -0.4f) lastSide = -1;
  if (linePos >  0.4f) lastSide =  1;
  return true;
}

// ============================================================
// 10. CALIBRATION (saved in flash)
// ============================================================

void setDefaultCalibration() {
  for (uint8_t i = 0; i < NUM_SENSORS; i++) {
    calMin[i] = DEFAULT_WHITE;
    calMax[i] = DEFAULT_BLACK;
  }
}

bool loadCalibration() {
  prefs.begin("lfcal", true);
  bool ok = prefs.getBool("ok", false) &&
            prefs.getBytes("min", calMin, sizeof(calMin)) == sizeof(calMin) &&
            prefs.getBytes("max", calMax, sizeof(calMax)) == sizeof(calMax);
  prefs.end();
  if (!ok) setDefaultCalibration();
  return ok;
}

void saveCalibration() {
  prefs.begin("lfcal", false);
  prefs.putBytes("min", calMin, sizeof(calMin));
  prefs.putBytes("max", calMax, sizeof(calMax));
  prefs.putBool("ok", true);
  prefs.end();
}

void eraseCalibration() {
  prefs.begin("lfcal", false);
  prefs.clear();
  prefs.end();
  setDefaultCalibration();
  Serial.println("Calibration erased, using defaults (threshold ~3000).");
}

void printCalibration() {
  Serial.println("Sensor :  min   max   range");
  for (uint8_t i = 0; i < NUM_SENSORS; i++) {
    Serial.printf("  S%u   : %4u  %4u  %4u\n", i + 1, calMin[i], calMax[i],
                  calMax[i] - calMin[i]);
  }
}

// Robot must sit ON a line (white on both sides). It swings left/right
// so every sensor sees black and white.
void calibrateSensors() {
  Serial.println("Calibrating... keep the robot on the line.");

  uint16_t newMin[NUM_SENSORS], newMax[NUM_SENSORS];
  for (uint8_t i = 0; i < NUM_SENSORS; i++) { newMin[i] = 4095; newMax[i] = 0; }

  const int8_t   dir[]  = {-1, 1, -1, 1, -1};
  const uint16_t mult[] = { 1, 2,  2, 2,  1};

  for (uint8_t s = 0; s < 5; s++) {
    setMotors(dir[s] * CAL_SPEED, -dir[s] * CAL_SPEED);
    uint32_t t0 = millis();
    while (millis() - t0 < (uint32_t)CAL_SWEEP_MS * mult[s]) {
      for (uint8_t i = 0; i < NUM_SENSORS; i++) {
        uint16_t r = analogRead(sensorPin(i));
        if (r < newMin[i]) newMin[i] = r;
        if (r > newMax[i]) newMax[i] = r;
      }
      delayMicroseconds(500);
    }
  }
  brakeMotors();
  delay(100);
  stopMotors();

  bool allOk = true;
  for (uint8_t i = 0; i < NUM_SENSORS; i++) {
    if (newMax[i] - newMin[i] >= MIN_CAL_RANGE) {
      calMin[i] = newMin[i];
      calMax[i] = newMax[i];
    } else {
      allOk = false;
      calMin[i] = DEFAULT_WHITE;
      calMax[i] = DEFAULT_BLACK;
      Serial.printf("  WARNING: S%u range too small (%u). Using default.\n",
                    i + 1, newMax[i] - newMin[i]);
    }
  }
  saveCalibration();
  printCalibration();
  Serial.println(allOk ? "Calibration OK & saved."
                       : "Calibration saved with warnings (increase CAL_SWEEP_MS?).");
}

// ============================================================
// 11. PIVOT SEARCH  (90 deg corners, acute spikes, line lost)
// ============================================================

void resetPD() {
  pdFresh = true;
  dFilt = 0;
  junctionHits = 0;
}

// dir: -1 = pivot LEFT, +1 = pivot RIGHT.  true when centre sensors find the line.
bool pivotSearch(int dir, uint16_t blindMs, uint16_t timeoutMs) {
  uint32_t t0 = millis();
  int sp = TURN_SPEED;

  while (millis() - t0 < timeoutMs) {
    readSensors();

    if (millis() - t0 >= blindMs) {
      if (centreBlack()) {
        // reverse pulse to kill the spin, then brake
        setMotors(-dir * TURN_SPEED, dir * TURN_SPEED);
        delay(BRAKE_MS);
        brakeMotors();
        readSensors();
        findLine();
        resetPD();
        return true;
      }
      // line is entering from the turning side -> slow down to avoid overshoot
      bool leading = (dir < 0) ? (blk[0] || blk[1] || blk[2])
                               : (blk[5] || blk[6] || blk[7]);
      if (leading) sp = TURN_SLOW_SPEED;
    }

    setMotors(dir * sp, -dir * sp);
    delayMicroseconds(300);
  }

  brakeMotors();
  return false;
}

// Search one way, then sweep back the other way.
bool searchLine(int dir, uint16_t blindMs) {
  if (pivotSearch(dir, blindMs, TURN_TIMEOUT_MS)) { lastSide = dir; return true; }
  if (pivotSearch(-dir, 0, TURN_TIMEOUT_MS * 2))  { lastSide = -dir; return true; }
  return false;
}

// ============================================================
// 12. RUN CONTROL
// ============================================================

void startRun(bool fromBox) {   // bool, not RobotState: avoids the Arduino prototype error
  runStartMs  = millis();
  baseNow     = START_SPEED;
  linePos     = 0;
  boxExitHits = 0;
  lostSince   = 0;
  resetPD();
  state = fromBox ? ST_START_BOX : ST_FOLLOW;
  Serial.println(fromBox ? "GO (leaving start box)" : "GO (following)");
}

void finishRun() {
  setMotors(JUNCTION_SPEED, JUNCTION_SPEED);   // roll into the box
  delay(FINISH_EXTRA_MS);
  brakeMotors();
  delay(300);
  stopMotors();
  state = ST_FINISHED;
  Serial.printf("FINISH! time = %.2f s\n", (millis() - runStartMs) / 1000.0);
}

void lineLostStop() {
  brakeMotors();
  delay(200);
  stopMotors();
  state = ST_LOST;
  Serial.println("Line lost - stopped. Send 'r' to resume.");
}

// Drive straight over a wide black patch and decide what it was.
void handleJunction() {
  bool sawLeft = false, sawRight = false;
  uint32_t t0 = millis();
  uint32_t allBlackSince = 0;

  setMotors(JUNCTION_SPEED, JUNCTION_SPEED);

  while (true) {
    readSensors();
    uint32_t now = millis();

    if (leftEdge())  sawLeft  = true;
    if (rightEdge()) sawRight = true;

    // Finish box: everything black for a long time
    if (blackCount >= 7) {
      if (allBlackSince == 0) allBlackSince = now;
      if (now - allBlackSince > FINISH_MS && now - runStartMs > MIN_RUN_MS) {
        finishRun();
        return;
      }
    } else {
      allBlackSince = 0;
    }

    bool stillWide = (blackCount >= 7) ||
                     ((blk[0] || blk[NUM_SENSORS - 1]) && blackCount >= 5);
    if (!stillWide) break;
    if (now - t0 > JUNCTION_MAX_MS && blackCount < 7) break;

    delayMicroseconds(LOOP_US);
  }

  // Patch passed. Does the line continue straight ahead?
  readSensors();
  bool straight = middleBlack();

  int dir = 0;
  if (!straight) {
    if (sawLeft && sawRight) dir = FORK_BIAS;   // T junction
    else if (sawLeft)        dir = -1;          // left corner / acute left
    else if (sawRight)       dir =  1;          // right corner / acute right
  }

  if (sawLeft != sawRight) lastSide = sawLeft ? -1 : 1;

  if (dir == 0) {               // crossing, merge, or false alarm: keep following
    if (straight) findLine();
    resetPD();
    return;
  }

  // Bring the wheels closer to the corner, then pivot until centre finds the line
  setMotors(JUNCTION_SPEED, JUNCTION_SPEED);
  delay(TURN_ADVANCE_MS);
  brakeMotors();
  delay(10);

  if (!searchLine(dir, TURN_BLIND_MS)) lineLostStop();
  baseNow = CURVE_SPEED;
}

// No black under any sensor.
void handleLost() {
  uint32_t now = millis();
  if (lostSince == 0) lostSince = now;

  // Line was centred and just vanished (gap / glare): go straight briefly
  if (fabsf(linePos) < 0.35f && now - lostSince < LOST_STRAIGHT_MS) {
    setMotors(CURVE_SPEED, CURVE_SPEED);
    return;
  }

  int dir = (fabsf(linePos) >= 0.35f) ? (linePos < 0 ? -1 : 1) : lastSide;

  brakeMotors();
  delay(10);
  lostSince = 0;

  if (!searchLine(dir, 0)) lineLostStop();
  baseNow = CURVE_SPEED;
}

// One 1 kHz control step
void followStep(float dt) {
  readSensors();

  // ---- Corners / crossings / finish ----
  if (isJunctionPattern()) {
    if (++junctionHits >= JUNCTION_CONFIRM) {
      junctionHits = 0;
      handleJunction();
      return;
    }
  } else {
    junctionHits = 0;
  }

  // ---- Line position ----
  if (!findLine()) {
    handleLost();
    return;
  }
  lostSince = 0;

  // ---- PD ----
  float error = linePos;
  if (pdFresh) { prevError = error; dFilt = 0; pdFresh = false; }

  float dRaw = (error - prevError) / dt;
  dFilt += D_FILTER * (dRaw - dFilt);
  prevError = error;

  float correction = Kp * error + Kd * dFilt;

  // ---- Adaptive speed: fast on straights, slow in curves ----
  float ae = fminf(1.0f, fabsf(error) * 1.5f);
  float target = STRAIGHT_SPEED - (STRAIGHT_SPEED - CURVE_SPEED) * ae;
  if (target > baseNow) baseNow = fminf(target, baseNow + ACCEL_PER_MS * dt * 1000.0f);
  else                  baseNow = target;

  int left  = (int)(baseNow + correction);
  int right = (int)(baseNow - correction);

  left  = constrain(left,  -MAX_REVERSE, MAX_PWM);
  right = constrain(right, -MAX_REVERSE, MAX_PWM);
  setMotors(left, right);

  if (DEBUG_RUN && millis() - lastPrintMs > 100) {
    lastPrintMs = millis();
    Serial.printf("pos=%+.2f corr=%+.0f L=%d R=%d black=%u runs=%u\n",
                  error, correction, left, right, blackCount, runCount);
  }
}

// Leaving the start box: straight until we see a normal line
void startBoxStep() {
  readSensors();
  setMotors(START_SPEED, START_SPEED);
  if (blackCount >= 6) {
    boxExitHits = 0;
  } else if (++boxExitHits >= 3) {
    findLine();
    resetPD();
    state = ST_FOLLOW;
  }
}

// ============================================================
// 13. DEBUG TOOLS
// ============================================================

void printSensorView() {
  readSensors();
  bool found = findLine();

  Serial.print("RAW ");
  for (uint8_t i = 0; i < NUM_SENSORS; i++) Serial.printf("%5u", raw[i]);
  Serial.print(" | VAL ");
  for (uint8_t i = 0; i < NUM_SENSORS; i++) Serial.printf("%5d", val[i]);
  Serial.print(" | ");
  for (uint8_t i = 0; i < NUM_SENSORS; i++) Serial.print(blk[i] ? 'B' : 'W');
  Serial.printf(" | runs=%u ", runCount);
  if (found) Serial.printf("pos=%+.2f", linePos);
  else       Serial.print("pos= none");
  if (isJunctionPattern()) Serial.print("  JUNCTION");
  Serial.println();
}

void motorTest() {
  Serial.println("Motor test - lift the wheels!");
  const char* name[] = {"LEFT forward", "LEFT backward", "RIGHT forward", "RIGHT backward"};
  const int   l[]    = {150, -150, 0, 0};
  const int   r[]    = {0, 0, 150, -150};
  for (uint8_t k = 0; k < 4; k++) {
    Serial.println(name[k]);
    setMotors(l[k], r[k]);
    delay(1000);
    stopMotors();
    delay(400);
  }
  Serial.println("Done. Wrong direction? flip LEFT/RIGHT_MOTOR_REVERSED.");
}

void handleSerial() {
  if (!Serial.available()) return;
  char c = Serial.read();

  switch (c) {
    case 's': stopMotors(); state = (state == ST_SENSOR_VIEW) ? ST_IDLE : ST_SENSOR_VIEW; break;
    case 'c': stopMotors(); state = ST_IDLE; calibrateSensors(); break;
    case 'p': printCalibration(); break;
    case 'e': eraseCalibration(); break;
    case 'm': stopMotors(); state = ST_IDLE; motorTest(); break;
    case 'r': startRun(false); break;
    case 'b': startRun(true); break;
    case 'x': brakeMotors(); delay(100); stopMotors(); state = ST_IDLE; Serial.println("Stopped."); break;
    default: break;
  }
}

// ============================================================
// 14. SETUP
// ============================================================

void setup() {
  Serial.begin(115200);

  pinMode(AIN1, OUTPUT); pinMode(AIN2, OUTPUT);
  pinMode(BIN1, OUTPUT); pinMode(BIN2, OUTPUT);
  pinMode(STBY, OUTPUT);
  digitalWrite(STBY, HIGH);

  pwmInit();                             // works on core 2.x and 3.x
  stopMotors();

  analogReadResolution(12);              // 0..4095
  analogSetAttenuation(ADC_11db);        // full 0..3.3 V range

  Serial.println();
  Serial.println("MAZERAT line follower v2");
  if (USE_SAVED_CALIBRATION && loadCalibration()) {
    Serial.println("Using saved calibration.");
  } else {
    setDefaultCalibration();
    Serial.println("Using fixed threshold (~3000).");
  }

  delay(500);

  // Where are we? Count how often everything reads black.
  uint8_t boxVotes = 0;
  for (uint8_t k = 0; k < 20; k++) {
    readSensors();
    if (blackCount >= 7) boxVotes++;
    delay(5);
  }

  if (boxVotes >= 15) {
    Serial.println("Start box detected.");
    delay(START_DELAY_MS);
    startRun(true);
  }
  else if (AUTO_CALIBRATE_ON_BOOT) {
    Serial.println("Not in start box -> auto calibration.");
    delay(1000);
    calibrateSensors();
    delay(300);

    // Centre on the line again after the wiggle
    readSensors();
    if (findLine()) {
      if (fabsf(linePos) > 0.15f) pivotSearch(linePos < 0 ? -1 : 1, 0, TURN_TIMEOUT_MS);
    } else {
      searchLine(lastSide, 0);
    }
    stopMotors();
    delay(1000);
    startRun(false);
  }
  else {
    delay(START_DELAY_MS);
    startRun(false);
  }

  lastLoopUs = micros();
}

// ============================================================
// 15. LOOP
// ============================================================

void loop() {
  handleSerial();

  uint32_t now = micros();
  if (now - lastLoopUs < LOOP_US) return;
  float dt = (now - lastLoopUs) / 1e6f;
  lastLoopUs = now;
  if (dt > 0.01f) dt = 0.01f;            // after a blocking turn

  switch (state) {
    case ST_START_BOX:
      startBoxStep();
      break;

    case ST_FOLLOW:
      followStep(dt);
      break;

    case ST_SENSOR_VIEW:
      if (millis() - lastPrintMs > 150) {
        lastPrintMs = millis();
        printSensorView();
      }
      break;

    case ST_IDLE:
    case ST_FINISHED:
    case ST_LOST:
    default:
      break;
  }
}
