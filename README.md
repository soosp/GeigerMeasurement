# GeigerMeasurement

An Arduino library for Geiger-Müller counters on ESP32 and ESP8266, implementing the core measurement algorithms of the **[RadPro](https://github.com/Gissio/radpro)** project by Gissio, adapted for the Arduino platform.

The library is split into two independent components that can be used together:

|File|Purpose|
|---|---|
|`GeigerTubes.h`|Tube sensitivity and radiation source correction data|
|`GeigerMeasurement.h`|Pulse buffering, rate calculation, dead-time compensation|

---

## Features

### GeigerMeasurement

- Five averaging modes: Adaptive Fast, Adaptive Precision, 10s, 30s, 60s sliding window
- Dead-time compensation (non-paralyzable / Type I model) with integer carry for long-term accuracy
- 95% confidence interval (Poisson statistics with first-order correction, RadPro formula)
- In-situ dead-time measurement from pulse buffer minimum interval
- Live calibration against a known dose-rate source
- Fault detection: tube alive, dead-time saturation, pulse counter overflow
- ESP32 / ESP8266 platform abstraction (FreeRTOS spinlock vs. noInterrupts)
- Configurable pulse buffer size via `GEIGER_PULSE_BUFFER_SIZE` preprocessor define

### GeigerDose

- Accumulated dose in day, month, year and lifetime buckets, with the time it was measured over
- Fed from pulse counts, dead-time compensated per interval
- Persistence left to the application: a plain state struct, and a save policy that says when

### GeigerTubes

- Sensitivity database for 6 common GM tubes (J305, M4011/J321, HH614, SBM-20, SI-3BG, LND7317)
- 14 radiation source presets (Cs-137, Co-60, Am-241, background, and more)
- Data from **[Rad Lab](https://github.com/Gissio/radlab)** numerical simulations via RadPro v3.1.1
- Compact uint8_t encoding (logarithmic scale) — 84 bytes vs. 336 bytes for raw floats

---

## Requirements

|Platform|Tested|
|---|---|
|ESP8266 (NodeMCU, Wemos D1)|✓|
|ESP32|✓|
|Other Arduino (AVR, SAMD)|Not tested — may require platform adaptation|

Arduino IDE 1.8+ or PlatformIO.

---

## Installation

### Arduino IDE

**Install via Library Manager:**

Search for **GeigerMeasurement** in the Library Manager (Sketch → Include Library → Manage Libraries).

**Install manually:**

1. Download this repository as a ZIP file
2. In Arduino IDE: **Sketch → Include Library → Add .ZIP Library**
3. Optionally install **[RunningStatistics](https://github.com/soosp/RunningStatistics)** the same way for long-term averaging support

### PlatformIO

**Install from PlatformIO registry:**

Add to your `platformio.ini`:

```ini
lib_deps =
    soosp/GeigerMeasurement
    soosp/RunningStatistics ; optional, for long-term data processing
```

**Install directly from GitHub:**

```ini
lib_deps =
    https://github.com/soosp/GeigerMeasurement
    https://github.com/soosp/RunningStatistics
```

### Manual

Copy `src/GeigerMeasurement.h` and `src/GeigerTubes.h` into your sketch folder,
and `src/GeigerDose.h` if you want the accumulated dose.
For long-term data processing, also copy `RollingStats.h`, `CumulativeStats.h` and `ExponentialAverage.h` from the [RunningStatistics](https://github.com/soosp/RunningStatistics) library.

---

## Quick Start

```cpp
#include <GeigerMeasurement.h>
#include <RollingStats.h>

// SBM-20 tube, background radiation, 60-second sliding window
GeigerMeasurement geiger(TUBE_SBM20, SOURCE_BACKGROUND);

// 128 bins × 60s = up to 2 hours of history
RollingStats<128, 60> stats;

void IRAM_ATTR geigerISR() { geiger.onPulse(); }

void setup() {
    Serial.begin(115200);
    pinMode(D7, INPUT);
    attachInterrupt(digitalPinToInterrupt(D7), geigerISR, FALLING);
}

void loop() {
    static uint32_t last = 0;
    if (millis() - last < 1000) return;
    last = millis();

    GeigerReading r = geiger.getReading();
    if (!r.valid) return;

    Serial.printf("CPM: %.1f  µSv/h: %.4f  ±%.0f%%\n",
                  r.cpm, r.uSvH, r.confidenceHalf);

    stats.addSample(r.cpm, r.timestampMs);

    if (stats.hasWindow(3600))
        Serial.printf("1h avg: %.1f CPM\n", stats.average(3600));
}
```

---

## Wiring

The example above expects an active-low pulse signal on the GPIO pin (the tube module pulls the line low on each detected particle).

The wiring depends largely on the specific circuit design. Check the schematic diagram for details.

For example, the `INT` output of the popular educational GM circuit from China, named [RadiationD-v1.1 CAJOE](https://github.com/SensorsIot/Geiger-Counter-RadiationD-v1.1-CAJOE-) can be connected directly to a digital input of a NodeMCU, since it already includes the necessary pull-up and protective resistors.

> **NodeMCU note:** `INPUT_PULLUP` is not working with this circuit solution. Use `INPUT` as shown in the example above.

---

## API Reference

### GeigerTubes.h

Provides tube sensitivity constants and source correction data derived from RadPro v3.1.1 (Rad Lab simulations).

#### `GeigerTube` enum

Selects the GM tube type. Determines the Rad Lab baseline sensitivity used for dose-rate calculation and the field factor baseline.

```cpp
enum GeigerTube {
    TUBE_J305,      // J305 107 mm — cylindrical glass, common in budget modules
    TUBE_M4011,     // M4011 / J321 — widely used in cheap commercial counters
    TUBE_HH614,     // HH614 — cylindrical glass, also common in budget modules
    TUBE_SBM20,     // SBM-20 — Soviet-era surplus, popular in the DIY community
    TUBE_SI3BG,     // SI-3BG — low sensitivity, suited for high-radiation detection
    TUBE_LND7317,   // LND 7317 — cylindrical, halogen-quenched
    TUBE_CUSTOM,    // Custom tube — no Rad Lab data; use setSensitivity() directly
    TUBE_J321 = TUBE_M4011  // Alias — J321 shares identical Rad Lab data with M4011
};
```

|Enum|Tube|Cs-137 sensitivity (Rad Lab)|BG sensitivity (Rad Lab)|Empirical fieldFactor for BG|
|---|---|---|---|---|
|`TUBE_J305`|J305 107 mm|135.2 CPM/(µSv/h)|180.5 CPM/(µSv/h)|1.024|
|`TUBE_M4011` / `TUBE_J321`|M4011 / J321|108.3 CPM/(µSv/h)|144.6 CPM/(µSv/h)|1.243|
|`TUBE_HH614`|HH614|30.2 CPM/(µSv/h)|40.2 CPM/(µSv/h)|— (not measured)|
|`TUBE_SBM20`|SBM-20|106.1 CPM/(µSv/h)|106.1 CPM/(µSv/h)|1.435|
|`TUBE_SI3BG`|SI-3BG|3.3 CPM/(µSv/h)|3.6 CPM/(µSv/h)|— (not measured)|
|`TUBE_LND7317`|LND 7317|252.6 CPM/(µSv/h)|289.0 CPM/(µSv/h)|— (not measured)|
|`TUBE_CUSTOM`|any|—|—|use `setSensitivity()`|

Cs-137 and background (BG) sensitivities are Rad Lab simulation values. Empirical field factors are measured, with the tubes in enclosures — see [Empirical Field Factors](#empirical-field-factors) for details, and for the open-board values.

`TUBE_CUSTOM` has no Rad Lab baseline: `tubeSourceSensitivity()` returns NaN, and `setFieldFactor()` has no effect. Use `setSensitivity()` to set the sensitivity directly.

---

#### `GeigerSource` enum

Selects the radiation source preset, which applies a correction factor to the base tube sensitivity. Use `SOURCE_BACKGROUND` for ambient monitoring.

```cpp
enum GeigerSource {
    SOURCE_CS137,            // Cs-137          — 661 keV γ, standard calibration source
    SOURCE_CO60,             // Co-60           — 1.17 + 1.33 MeV γ
    SOURCE_TC99M,            // Tc-99m          — 140 keV γ, nuclear medicine
    SOURCE_I131,             // I-131           — 364 keV γ, medicine / fallout
    SOURCE_LU177,            // Lu-177          — 113 + 208 keV γ, nuclear medicine
    SOURCE_AM241,            // Am-241          — 59 keV γ, ionization smoke detectors
    SOURCE_RADIUM,           // Radium          — Ra-226 decay chain (mixed energies)
    SOURCE_URANIUM_ORE,      // Uranium ore     — U-238 decay chain
    SOURCE_URANIUM_GLASS,    // Uranium glass   — low-activity U-238
    SOURCE_DEPLETED_URANIUM, // Depleted uranium — U-238 dominant
    SOURCE_THORIUM_ORE,      // Thorium ore     — Th-232 decay chain
    SOURCE_XRAYS,            // X-rays at ~60 kV — diagnostic imaging
    SOURCE_K40,              // K-40            — 1.46 MeV γ, potassium in food/soil
    SOURCE_BACKGROUND        // Natural background — recommended default
};
```

The source correction factor is dimensionless and relative to the Cs-137 baseline (factor = 1.0 for `SOURCE_CS137`). It accounts for the tube's energy-dependent efficiency. Factors are from Rad Lab simulations.

---

#### `tubeSourceSensitivity()`

```cpp
float tubeSourceSensitivity(GeigerTube tube, GeigerSource source);
```

Returns the sensitivity in CPM/(µSv/h) for a tube/source combination. This is the value used internally by `GeigerMeasurement` and can be passed to `setSensitivity()`. Returns NaN for `TUBE_CUSTOM` or out-of-range input.

---

#### `tubeSensitivity()`

```cpp
float tubeSensitivity(GeigerTube tube);
```

Returns the base Cs-137 sensitivity. Equivalent to `tubeSourceSensitivity(tube, SOURCE_CS137)`. Returns NaN for `TUBE_CUSTOM`.

---

#### `tubeSourceFactor()`

```cpp
float tubeSourceFactor(GeigerTube tube, GeigerSource source);
```

Returns the dimensionless source correction factor only, not multiplied by base sensitivity. `1.0` = Cs-137 baseline. Useful for diagnostics.

---

#### `tubeLabel()`

```cpp
const char* tubeLabel(GeigerTube tube);
```

Returns a short human-readable name for a tube type. Suitable for Serial output, display labels, and CSV headers. Returns `"Custom"` for `TUBE_CUSTOM` or any out-of-range value.

```cpp
Serial.printf("Tube: %s\n", tubeLabel(TUBE_SBM20));   // "SBM-20"
Serial.printf("Tube: %s\n", tubeLabel(TUBE_M4011));   // "M4011/J321"
Serial.printf("Tube: %s\n", tubeLabel(TUBE_J321));    // "M4011/J321"
Serial.printf("Tube: %s\n", tubeLabel(TUBE_CUSTOM));  // "Custom"
```

---

### GeigerMeasurement.h

#### `GEIGER_PULSE_BUFFER_SIZE`

Preprocessor define to set the pulse ring buffer size. Must be a power of 2. Default: `256` (1 KB RAM).

```cpp
#define GEIGER_PULSE_BUFFER_SIZE 512
#include <GeigerMeasurement.h>
```

Or in `platformio.ini`:

```ini
build_flags = -DGEIGER_PULSE_BUFFER_SIZE=512
```

The buffer holds timestamps of recent pulses. Larger buffers allow longer adaptive windows, at the cost of RAM. A fixed window that holds more pulses than the buffer (above 256 per minute in `FIXED_60S` with the default size) is measured over the span the buffer does cover, so the rate does not stop at the buffer size; it gets noisier, because fewer pulses are averaged.

##### Default constants (`GeigerConfig` namespace)

All tunable parameters have named compile-time defaults in the `GeigerConfig` namespace. These are used internally and can be referenced in application code:

|Constant|Default|Description|
|---|---|---|
|`DEFAULT_ADAPTIVE_PULSES`|`19.0`|Target pulse count for adaptive modes|
|`DEFAULT_ADAPTIVE_MAX_WINDOW`|`5.0`|`ADAPTIVE_FAST` window cap [s]|
|`DEFAULT_ADAPTIVE_MIN_WINDOW`|`5.0`|`ADAPTIVE_PRECISION` window floor [s]|
|`DEFAULT_DEAD_TIME_MAX_FACTOR`|`10.0`|Dead-time compensation cap|
|`DEFAULT_DEAD_TIME_WARN_RATIO`|`0.8`|Saturation warning threshold (fraction of cap)|
|`DEFAULT_CALIBRATE_MAX_CONFIDENCE`|`20.0`|Default max CI for `calibrate()` [%]|

---

#### `AveragingMode` enum

Selects how the CPM rate is averaged over time.

```cpp
enum class AveragingMode {
    ADAPTIVE_FAST,       // last 19 pulses, max 5s window — fastest response, good for startup
    ADAPTIVE_PRECISION,  // last 19 pulses, min 5s window — balanced accuracy
    FIXED_10S,           // 10-second sliding window      — responsive monitoring
    FIXED_30S,           // 30-second sliding window      — general use
    FIXED_60S            // 60-second sliding window      — background monitoring
};
```

|Mode|Window|Best for|
|---|---|---|
|`ADAPTIVE_FAST`|Last 19 pulses, max 5s|Fast response, startup|
|`ADAPTIVE_PRECISION`|Last 19 pulses, min 5s|Balanced accuracy|
|`FIXED_10S`|10 seconds|Responsive monitoring|
|`FIXED_30S`|30 seconds|General use|
|`FIXED_60S`|60 seconds|Background monitoring|

A common pattern is to start in `ADAPTIVE_FAST` and switch to `FIXED_60S` after 60 seconds — see `GeigerBackground.ino` for a complete example.

---

#### `GeigerReading` struct

Returned by `getReading()`. Always check `valid` before using numerical fields.

```cpp
struct GeigerReading {
    float    cpm;                   // dead-time compensated rate [CPM]
    float    uSvH;                  // dose rate [µSv/h]
    float    confidenceHalf;        // 95% CI half-width [%]
    uint32_t pulseCount;            // raw pulses in averaging window
    uint32_t compensatedPulseCount; // dead-time compensated pulse count (integer carry)
    float    windowSec;             // actual window duration [s]
    uint32_t timestampMs;           // measurement time [ms] — use for addSample()
    bool     valid;                 // false during startup / insufficient data
    bool     saturated;             // dead-time factor > 80% of cap
    bool     tubeAlive;             // false if no pulse within timeout
    bool     counterSaturated;      // totalPulses reached UINT32_MAX
};
```

**Field notes:**

- `confidenceHalf`: 95% Poisson CI using the RadPro formula. Value of `269.0` means N≤1 (maximum uncertainty). Smaller is better.
- `compensatedPulseCount`: more accurate than `cpm * windowSec / 60` for long-term dose integration because fractional remainders are carried forward across calls.
- `timestampMs`: pass this to `RollingStats::addSample()` — do not use `millis()` directly, which has processing skew.
- `uSvH`: NaN if `TUBE_CUSTOM` and `setSensitivity()` has not been called.
- `tubeAlive`: checked via overflow-safe unsigned subtraction (`millis() - lastPulseMs < timeout`), correct across the ~49-day `millis()` rollover.

---

#### Constructor

```cpp
explicit GeigerMeasurement(
    GeigerTube    tube       = TUBE_SBM20,
    GeigerSource  source     = SOURCE_BACKGROUND,
    AveragingMode mode       = AveragingMode::FIXED_60S,
    float         deadTimeUs = 0.0f
);
```

|Parameter|Default|Description|
|---|---|---|
|`tube`|`TUBE_SBM20`|GM tube type|
|`source`|`SOURCE_BACKGROUND`|Radiation source preset|
|`mode`|`FIXED_60S`|Averaging mode|
|`deadTimeUs`|`0.0`|Dead time [µs]. 0 = disabled.|

---

#### Getters — tube, source, mode

```cpp
GeigerTube    getTube()   const;  // current tube type
GeigerSource  getSource() const;  // current source preset
AveragingMode getMode()   const;  // current averaging mode
```

---

#### `onPulse()`

```cpp
void IRAM_ATTR onPulse();
```

Records a pulse. Must be called from the GPIO interrupt handler:

```cpp
void IRAM_ATTR geigerISR() { geiger.onPulse(); }
attachInterrupt(digitalPinToInterrupt(PIN), geigerISR, FALLING);
```

On ESP32, `onPulse()` acquires the same FreeRTOS spinlock used by `getReading()`, ensuring mutual exclusion across both cores. See [Thread Safety](#thread-safety-and-interrupt-latency) for details.

---

#### `getReading()`

```cpp
GeigerReading getReading();
```

Computes and returns the current measurement. Call from `loop()`, typically once per second. Thread-safe — uses a critical section to snapshot ISR data before computing.

---

#### Pulse counters

```cpp
uint32_t totalPulses();     // pulses since last reset() — saturates at UINT32_MAX
uint32_t lifetimePulses();  // pulses since power-on — never reset, saturates at UINT32_MAX
```

Both are read under a critical section for consistency on ESP32.

**Note on saturation:** For an SBM-20 tube, the saturation time of the `uint32_t` counters is **408 years** under continuous operation with background radiation (20 CPM), but even with continuous extreme high radiation levels (10,000 CPM), it is **298 days**.

---

#### `reset()`

```cpp
void reset();
```

Clears the pulse buffer and `totalPulses`. `lifetimePulses` is preserved.

---

#### Tube and source setters

```cpp
void setTube(GeigerTube tube);
void setSource(GeigerSource source);
void setTubeAndSource(GeigerTube tube, GeigerSource source);
void setSensitivity(float cpmPerUsvH);  // direct override
```

`setTube()`, `setSource()`, and `setTubeAndSource()` recompute sensitivity automatically from `GeigerTubes.h` data and reset `fieldFactor` to 1.0. No `reset()` required.

`setSensitivity()` sets the sensitivity directly — also updates `_fieldFactor` for consistency. For `TUBE_CUSTOM` only this calibration method can be used.

---

#### `setMode()`

```cpp
void setMode(AveragingMode mode);
```

Changes the averaging mode. Clears the pulse buffer. `totalPulses` and `lifetimePulses` are preserved.

---

#### Dead-time setters

```cpp
void  setDeadTime(float us);           // dead time [µs], 0 = disabled
void  setDeadTimeMaxFactor(float f);   // compensation cap (default: 10.0)
void  setDeadTimeWarnRatio(float r);   // saturated threshold (default: 0.8)
```

#### Dead-time getters

```cpp
float getDeadTime()          const;    // current dead time [µs]
float getDeadTimeMaxFactor() const;    // current compensation cap
float getDeadTimeWarnRatio() const;    // current saturation threshold
```

Typical dead time for common GM tubes is 50–200 µs. The compensation cap prevents runaway correction at extreme count rates. `saturated` in `GeigerReading` is set when the compensation factor exceeds `warnRatio × maxFactor`.

As a starting point, here are some commonly used dead-time values found online:

|Tube|Value (µs)|Notes|
|---|--:|---|
|SBM-20|190|according to the datasheet|
|J305|~90|The conventional value is 50-100 µs for both 90 and 107 mm variant.|
|M4011/J321|~90|The conventional value is 50-100us.|
|SI3BG|200|Value recommended by testers on varios online forums.|
|HH614|15|According to the datasheet.|
|LND7317|40|According to the datasheet, but based on measurements elsewhere, up to 270µs is recommended.|

```cpp
// Option 1: set a known value
geiger.setDeadTime(150.0f);

// Option 2: estimate from the pulse buffer (upper bound)
// Collect at least 500 pulses first for a useful estimate
float dt = geiger.measureDeadTime();
if (dt > 0) geiger.setDeadTime(dt);
```

---

#### Adaptive window setters

These clear the pulse buffer when called.

```cpp
void  setAdaptivePulses(float n);        // target pulse count (default: 19)
void  setAdaptiveMaxWindow(float s);     // ADAPTIVE_FAST cap [s] (default: 5)
void  setAdaptiveMinWindow(float s);     // ADAPTIVE_PRECISION floor [s] (default: 5)
```

#### Adaptive window getters

```cpp
float getAdaptivePulses()     const;     // current target pulse count
float getAdaptiveMaxWindow()  const;     // current ADAPTIVE_FAST cap [s]
float getAdaptiveMinWindow()  const;     // current ADAPTIVE_PRECISION floor [s]
```

---

#### Tube-alive timeout

```cpp
void     setTubeTimeoutMs(uint32_t ms);  // 0 = auto (RadPro formula, default)
uint32_t getTubeTimeoutMs() const;       // current override [ms], 0 = auto
```

When set to `0` (default), the timeout is computed from tube sensitivity:

```txt
timeout = 12 000 000 / sensitivity_CPM_per_uSvH [ms] + 1000 ms
```

Less sensitive tubes need a longer timeout because background pulses are rarer. For `TUBE_CUSTOM` before `setSensitivity()` is called, a 2-minute fallback is used.

---

#### Dead-time measurement

Two complementary methods are available. Both return an **upper bound** on τ — the true dead time may be shorter, but no interval shorter than τ was observed.

##### `getMeasuredDeadTime()`

```cpp
float getMeasuredDeadTime() const;
```

Returns the minimum inter-pulse interval observed across **all pulses since the last tube change** in µs — a continuously improving lifetime estimate. The value is updated by every pulse in `onPulse()` and is never reset by `reset()`. It is reset only by `setTube()` and `setTubeAndSource()`, since dead time is a physical property of the tube.

**Prefer this method for normal use.** It never forgets a previously observed minimum and requires no explicit trigger.

```cpp
// Apply the lifetime estimate whenever it improves:
float dt = geiger.getMeasuredDeadTime();
if (dt > 0) geiger.setDeadTime(dt);
```

##### `measureDeadTime()`

```cpp
float measureDeadTime(uint32_t sampleCount = GEIGER_PULSE_BUFFER_SIZE);
```

Scans a recent window of the pulse buffer and returns the minimum interval found. Useful when a **time-limited window** is needed:

- Diagnosing whether tube behaviour has changed recently (ageing, HV drift)
- Measuring dead time only during a high-rate event
- Limiting the scan to a specific number of recent pulses via `sampleCount`

|Parameter|Description|
|---|---|
|`sampleCount`|How many recent pulses to scan (default: full buffer)|
|**returns**|Estimated dead time [µs], or `0.0` if fewer than 2 pulses in window|

For an SBM-20 at background levels (~20 CPM), 500 pulses take ~25 minutes. A check source speeds this up considerably.

```cpp
// Snapshot the current window after enough pulses:
if (!measured && geiger.lifetimePulses() >= 500) {
    float dt = geiger.measureDeadTime();
    if (dt > 0) geiger.setDeadTime(dt);
    measured = true;
}
```

---

#### Calibration and field factor

The field factor corrects for the difference between Rad Lab simulation values and measured real-world tube sensitivity. It is **tube- and source-specific**: automatically reset to 1.0 by `setTube()`, `setSource()`, and `setTubeAndSource()`.

```cpp
bool  calibrate(float knownUsvH, float maxConfidencePct = 20.0f);
void  setFieldFactor(float factor);   // direct: sensitivity = radlab × factor
float getFieldFactor() const;         // read back current factor
float getRadlabSensitivity() const;   // Rad Lab baseline (before correction)
void  resetFieldFactor();             // restore to 1.0 (Rad Lab default)
```

`calibrate()` sets `_sensitivity = cpm / knownUsvH`, and where the tube has a Rad Lab baseline also `_fieldFactor = sensitivity / radlabSensitivity`, both atomically.

For `TUBE_CUSTOM` there is no baseline and so no field factor — and none is wanted, because there the sensitivity *is* the setting. Calibration writes it and leaves the field factor at 1.0. Save and restore `getSensitivity()` / `setSensitivity()` for a custom tube, where a named tube saves the field factor.

Returns `false` if the reading is not yet valid, `knownUsvH ≤ 0`, or confidence exceeds `maxConfidencePct`.

```cpp
// Live calibration against a known reference:
while (!geiger.calibrate(0.116f, 15.0f)) { delay(1000); }
float ff = geiger.getFieldFactor();  // e.g. 1.243 — save to EEPROM/flash

// Restore on next boot without re-calibrating:
geiger.setFieldFactor(1.243f);

// Empirical values from parallel background measurements (Pannonhalma, 2026),
// tubes in enclosures, mid-plateau, dead-time compensation off:
// TUBE_M4011:  setFieldFactor(1.243f)
// TUBE_SBM20:  setFieldFactor(1.435f)
// TUBE_J305:   setFieldFactor(1.024f)  // 107 mm variant
// See Empirical Field Factors section for measurement details.

// Custom tube (no Rad Lab baseline):
GeigerMeasurement geiger(TUBE_CUSTOM, SOURCE_BACKGROUND);
geiger.setSensitivity(112.1f);  // J305 80 mm, enclosed: empirical, 203 h
```

---

## Thread Safety and Interrupt Latency

### How shared state is protected

`onPulse()` runs in interrupt context and writes to several shared variables
(`_timestamps`, `_head`, `_count`, `_totalPulses`, `_lifetimePulses`).
`getReading()` reads all of them from the main loop. Without synchronisation,
a pulse arriving mid-read could produce an inconsistent snapshot — for example,
`_head` already incremented but the corresponding timestamp not yet written.

The library uses two complementary critical-section macro pairs:

|Macro|Used in|ESP32|ESP8266|
|---|---|---|---|
|`GEIGER_ENTER/EXIT_CRITICAL()`|task context (`getReading`, `reset`, …)|`taskENTER/EXIT_CRITICAL(&mux)`|`noInterrupts()` / `interrupts()`|
|`GEIGER_ENTER/EXIT_CRITICAL_ISR()`|ISR (`onPulse`)|`taskENTER/EXIT_CRITICAL_ISR(&mux)`|no-op|

Both pairs share the same `portMUX` spinlock on ESP32, so they mutually exclude
each other across both cores. On ESP8266, the single-core architecture means an
executing ISR already excludes the main loop — no additional locking is needed
inside `onPulse()`.

### Can a pulse be lost during the critical section?

Yes — but the probability is negligible at background levels.

`getReading()` acquires several short critical sections in sequence: the main
buffer snapshot (256 × `uint32_t`), plus smaller snapshots in
`_windowDurationUs()`, `_applyDeadTime()`, `_applyDeadTimeCarry()` and
`_tubeAliveCheck()`. Each individual section is brief
(~0.2–1.3 µs), and their combined ISR-blocking time per `getReading()` call is
approximately **2 µs**.

At background radiation levels, pulses arrive on average every **3 seconds**
for an SBM-20. The probability of a pulse coinciding with any critical section
is:

```txt
2 µs / 3 000 000 µs ≈ 0.00007%
```

At background levels this corresponds to roughly one missed pulse every
**55 years** of continuous operation. Even at 10 000 CPM (extreme radiation),
the overlap probability is only ~3% — comparable in magnitude to the tube's
own dead-time loss, which the dead-time compensation already corrects for.

A pulse lost during the critical section is simply absent from the ring buffer,
causing a slight underestimate of CPM — identical in character to dead-time loss.
The simpler and safer design (full buffer copy under lock) is therefore preferred
over a lock-free ring buffer, which would be significantly more complex for no
meaningful practical gain.

---

## Empirical Field Factors

The Rad Lab simulation values are theoretical (Cs-137 reference geometry). In practice, the tested real GM tubes measuring background radiation show deviations — typically 1.0–1.6× — due to wall material, energy response, and geometry differences vs. the simulation model.

Use `setFieldFactor()` to apply these corrections, or `calibrate()` to determine the value for your specific tube and location.

### Operating data

```cpp
struct GeigerTubeOperating {
    uint16_t plateauMinV, plateauMaxV, recommendedV, absoluteMaxV, deadTimeUs;
};
GeigerTubeOperating tubeOperating(GeigerTube tube);
bool                tubeHasPlateau(GeigerTube tube);
```

Datasheet figures for driving and checking a tube — the plateau it counts correctly over, the voltage above which it is damaged, and the dead time where one is specified. Tube properties like the sensitivities, true in any circuit.

**Zero means no data, not zero volts.** Only sourced figures are included; where a datasheet gives no value the field is left empty rather than estimated, because a plateau set too narrow reports a healthy supply as faulty and nothing downstream can tell the number was invented. `tubeHasPlateau()` is the guard for the common case.

Note the spread: the plateau runs 350–475 V for an SBM-20 and 475–675 V for an LND7317. A board built around one will not drive the other.

`recommendedV` is the manufacturer's figure, carried as given — the library neither uses it nor endorses it. Read it with care: it is not always mid-plateau and the sheets disagree with each other, the J305's naming 420 V in a 380–480 V plateau against the M4011's 380 V at the very bottom of 380–450. Mid-plateau is where a supply is least sensitive to drift, and at the knee a few volts move the counting efficiency far more than the plateau slope suggests.

`plateauMaxV` and `absoluteMaxV` differ and are easy to conflate: above the plateau the counts are wrong, above the absolute maximum the tube is being damaged. An unregulated supply needs the first; a regulated one should respect both.

### Measured values

![Measurement setup: four custom boards built under the principles of CAJOE module, with NodeMCU, equipped with different GM tubes, running in parallel — BOSEAN FS-5000 as reference](assets/measurement_setup.jpg)

Seven runs in 2026, the same four tubes side by side.
The figures below are from the fifth, the first with the boards in enclosures;
the runs after it repeated them.

**Conditions:**

- Location: Pannonhalma, Hungary — indoor, ~1 m above floor
- Hardware: four custom boards built under the principles of CAJOE module, with NodeMCU, equipped with different GM tubes, running in parallel
- Enclosure: each board in an IP65 ABS box, about 260 mg/cm² of wall
- Operating point: mid-plateau, 408–413 V (measured at the anode; see below)
- Dead-time compensation: off
- Source setting: `SOURCE_BACKGROUND`
- Duration: 203 hours, undisturbed
- Reference: BOSEAN FS-5000 with J321 tube, RadPro 3.1.1 (factory calibration),
  23.47 µSv over 202:54:20 → 0.1157 µSv/h, consistent with regional OMSZ/HM
  monitoring network data (~0.087–0.115 µSv/h in the Győr–Pápa region)

**Results:**

|Tube|CPM (measured)|fieldFactor|Sensitivity|±95%|
|---|--:|--:|--:|--:|
|J305 107 mm|21.38|**1.024**|184.8 CPM/(µSv/h)|0.38%|
|M4011|20.80|**1.243**|179.8 CPM/(µSv/h)|0.39%|
|SBM-20|17.61|**1.435**|152.3 CPM/(µSv/h)|0.42%|
|J305 80 mm|12.97|—|112.1 CPM/(µSv/h)|0.49%|

The 80 mm J305 uses `setSensitivity(112.1f)` with `TUBE_CUSTOM` (see below).

**Repeated.** Two later runs, 530 and 309 hours, measured each tube's
sensitivity against the same reference again, the second after every operating
point had been reset by up to ten volts:

|Tube|Fifth (set)|Sixth|Seventh|
|---|--:|--:|--:|
|J305 107 mm|184.8|185.6|184.8|
|M4011|179.8|182.3|182.8|
|SBM-20|152.3|154.4|154.6|
|J305 80 mm|112.1|113.3|113.5|

Each tube repeats itself to 0.4% between the sixth and seventh runs. The
1.3–1.7% that three of them moved from the fifth is the season, not the tubes:
see qualifier 4.

**Key ratios vs. Rad Lab predictions:**

|Ratio|Measured|Rad Lab|Deviation|
|---|--:|--:|--:|
|M4011 / SBM-20|1.181|1.363|−13.4%|
|J305 107 mm / SBM-20|1.213|1.701|−28.7%|
|J305 107 mm / M4011|1.028|1.248|−17.7%|

**Five qualifiers, and none of them is the tube.** A field factor absorbs
everything between a count and the displayed number, and these measurements show
how little of it is the glass:

1. **The enclosure.** The same four tubes in the open, a run earlier, needed
   1.030, 1.279 and 1.558, and 122.2 for the 80 mm J305. The box took away what
   arrives as beta, and how much that is depends on the wall:

   |Tube|Loss in the box|Wall|
   |---|--:|---|
   |J305 107 mm|−0.6%|thick glass|
   |M4011|−2.8%|glass|
   |SBM-20|−7.9%|40 mg/cm² steel|
   |J305 80 mm|−8.3%|thinner glass, smaller diameter|

   Calibrate the tube the way it will be used: in its box, or open.
2. **Operating point — at the knee, not on the plateau.** An earlier run had
   three supplies a few volts above the plateau knee; moving them to
   mid-plateau changed those factors by 3%, and one by 10.6%. On the plateau it
   is a different matter: the seventh run moved the operating points by up to
   ten volts, the M4011 by the most, and no sensitivity moved by more than
   0.4%. Set the supply into the plateau first, then calibrate; where on the
   plateau matters far less.
3. **The board.** Two tubes on identical boards tracked each other to 0.4% over
   nine days; the one on an earlier board revision — same resistors, same HV
   section, different topology — did not.
4. **The field.** The sixth and seventh runs fell in the heating season. The
   107 mm J305 stayed on the reference; the other three read 1.3–1.7% high with
   the factors above, consistently over 840 hours. That is the composition of
   the background changing, which tubes of different energy response follow
   differently: a factor set in one season carries about 1.5% into the other.
5. **Dead time off.** At background the compensation is 0.003–0.006%, so it
   changes nothing here, but the figures were taken without it.

**The anode voltages** were first recorded as 420–426 V, read through the
boards' own dividers on an uncalibrated ESP8266 ADC; measured with a meter they
were 3% lower. The datasheet plateau is what matters, and a supply reading
should be checked once against a meter before a plateau is trusted to it.

**Two tubes are marked J305.** One has 107 mm of useful length, the other 80 mm
and a smaller diameter, and the enclosure shows their walls differ too. They are
different products under one name; `TUBE_J305` is the 107 mm one, and the 80 mm
one needs `TUBE_CUSTOM`. (Earlier versions of this page called it the 90 mm
J305.)

> These are single-location measurements on individual tube samples.
> Your values may differ due to tube-to-tube manufacturing tolerances,
> HV supply accuracy, enclosure and local radiation field composition.
> A far better starting point than 1.0, and no substitute for calibrating your
> own tube-and-board pair.

### GeigerDose.h

A separate header; `GeigerMeasurement.h` does not include it.

```cpp
#include <GeigerDose.h>
GeigerDose dose;

// Once a second, with the pulses since the last call and how long that was:
dose.add(geiger, pulses, elapsedMs);     // dead-time compensated if enabled
dose.rollover(trustedTime);              // 0 while the clock cannot be trusted

double   dayUSv()  const;                // also monthUSv(), yearUSv(), totalUSv()
uint32_t measuredSeconds() const;        // time the total was measured over
double   averageUSvH() const;            // total / measured time, NAN at first

void reset(time_t now);                  // zero everything, e.g. for a tube change
```

**Counts, not readings.** Feed it the pulses of disjoint intervals — differences of
`totalPulses()` — never readings: every reading covers a sliding window, and summing
them counts each pulse many times over. The interval length does not enter the dose
(one count is `1 / (sensitivity × 60)` µSv however long it took); it sets the rate the
dead-time correction is evaluated at and adds to the measuring time, with the
millisecond remainder carried.

**Persistence is the application's.** Nothing here writes flash:

```cpp
GeigerDose::State s = dose.state();      // plain struct: store it anywhere
dose.restore(s);                         // at boot; false for an impossible state
if (dose.saveDue(millis())) {            // GEIGER_DOSE_WRITE_USV (1 µSv) or
    store(dose.state());                 //   GEIGER_DOSE_WRITE_MS (1 h) since the last
    dose.markSaved(millis());            //   — after the write succeeded
}
```

Store the state before a planned restart or an OTA as well, whatever `saveDue()` says.
How a power cut during the write is survived depends on the storage — two records
in turn with a sequence number and a checksum is the usual answer on flash. See
`GeigerDosePersist.ino` for a periodic Preferences save.

**The clock.** `rollover()` adopts the first trustworthy time it is given and rolls
the buckets over from then on. A device starting at 1970 would otherwise roll every
bucket at once; pass 0 until NTP or an RTC has the time.

---

## Example Sketches

|Sketch|Description|
|---|---|
|`GeigerMinimal.ino`|Minimal single-file example|
|`GeigerMeasurement.ino`|Basic example displays CPM, µSv/h, EMA values, confidence, and window|
|`GeigerMonitor.ino`|Full-featured monitor with RunningStatistics|
|`GeigerBackground.ino`|Background monitoring with adaptive→fixed mode transition|
|`GeigerCompare.ino`|Parallel tube sensitivity comparison — CSV output, lifetime average, dose since boot (`CumulativeStats`; for a dose that survives a reboot, `GeigerDose`)|
|`GeigerPulseIndicator.ino`|Demonstrates per-pulse LED flash and passive buzzer click indicators|
|`GeigerDosePersist.ino`|Accumulated dose with `GeigerDose`, saved to Preferences and restored at boot|

---

## Optional: RunningStatistics

For long-term averaging (30-minute, 1-hour, 24-hour windows), install the companion library: **[RunningStatistics](https://github.com/soosp/RunningStatistics)**

```cpp
#include <GeigerMeasurement.h>
#include <RollingStats.h>  // from soosp/RunningStatistics

RollingStats<128, 60> stats;  // 128 bins × 60s = 2 hours

// In loop():
stats.addSample(r.cpm, r.timestampMs);

if (stats.hasWindow(3600))
    Serial.printf("1h avg: %.1f CPM\n", stats.average(3600));
```

See `GeigerMonitor.ino` and `GeigerBackground.ino` in `examples` for more complete examples.

---

## Development note

This library was designed and developed by Péter Soós in collaboration with Claude (Anthropic AI assistant). The iterative design process — including algorithm selection, architecture decisions, code review, and documentation — was conducted through an extended conversation with Claude.

---

## Acknowledgements

Core algorithms adapted from **[RadPro v3.1.1](https://github.com/Gissio/radpro)** (MIT License). Sensitivity data originally computed by **[Rad Lab](https://github.com/Gissio/radlab)**, a separate simulation tool by the same author. Special thanks to Gissio for both projects.

---

## License

MIT License — see [LICENSE](LICENSE) for details.
