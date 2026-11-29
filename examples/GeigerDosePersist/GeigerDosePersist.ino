/**
 * GeigerDosePersist.ino
 *
 * Accumulated dose that survives a reboot: GeigerDose kept in memory, its state
 * saved to Preferences whenever saveDue() says so, and restored at boot.
 *
 * Output (Serial, 115200 baud): once a minute, the day, month and total dose
 * and the mean rate over the measuring time.
 *
 * Preferences is built in on ESP32. On ESP8266 add vshymanskyy/Preferences to
 * lib_deps; it stores to LittleFS, so the flash layout needs a filesystem.
 *
 * Kept short on purpose: one record, written in place. A power cut in the
 * middle of the write can leave it half old and half new, and the version and
 * size checks below will then discard it, losing the dose since the last good
 * save. Where that matters, write two records in turn with a sequence number
 * and a checksum, and load the newer one that verifies.
 *
 * The day and month buckets roll over only with a trustworthy clock. This
 * example takes the time from NTP; until it has synced, rollover() is given 0
 * and the dose keeps going into the open buckets.
 */
#include <GeigerMeasurement.h>
#include <GeigerDose.h>
#include <Preferences.h>
#if defined(ARDUINO_ARCH_ESP8266)
#  include <ESP8266WiFi.h>
#else
#  include <WiFi.h>
#endif

constexpr int      GEIGER_PIN   = 13;
constexpr char     WIFI_SSID[]  = "your-ssid";
constexpr char     WIFI_PASS[]  = "your-password";
constexpr char     TZ_INFO[]    = "CET-1CEST,M3.5.0,M10.5.0/3";   // local time zone
constexpr char     NS[]         = "dose";      // Preferences namespace
constexpr uint32_t STATE_VER    = 1;           // bump when GeigerDose::State changes

GeigerMeasurement geiger(TUBE_SBM20, SOURCE_BACKGROUND);
GeigerDose        dose;

void IRAM_ATTR geigerISR() { geiger.onPulse(); }

/// The clock is trusted once it is past 2020 — before NTP it starts at 1970.
static time_t trustedNow() {
    time_t now = time(nullptr);
    return now > 1577836800 ? now : 0;
}

static void loadDose() {
    Preferences p;
    if (!p.begin(NS, true)) return;
    GeigerDose::State s;
    bool ok = p.getULong("ver", 0) == STATE_VER &&
              p.getBytesLength("state") == sizeof(s) &&
              p.getBytes("state", &s, sizeof(s)) == sizeof(s);
    p.end();
    if (ok && dose.restore(s))
        Serial.printf("dose restored: %.4f µSv total\n", dose.totalUSv());
    else
        Serial.println("no stored dose, starting from zero");
}

static void saveDose(uint32_t nowMs) {
    GeigerDose::State s = dose.state();
    Preferences p;
    if (!p.begin(NS, false)) return;
    bool ok = p.putBytes("state", &s, sizeof(s)) == sizeof(s) &&
              p.putULong("ver", STATE_VER);
    p.end();
    if (ok) dose.markSaved(nowMs);       // only after the write succeeded
}

void setup() {
    Serial.begin(115200);
    pinMode(GEIGER_PIN, INPUT);
    attachInterrupt(digitalPinToInterrupt(GEIGER_PIN), geigerISR, FALLING);
    geiger.setFieldFactor(1.435f);       // enclosed SBM-20, see the README

    loadDose();

    WiFi.begin(WIFI_SSID, WIFI_PASS);
    configTzTime(TZ_INFO, "pool.ntp.org");
}

void loop() {
    static uint32_t lastMs = millis(), lastPulses = 0, lastPrintMs = 0;
    uint32_t now = millis();
    if (now - lastMs < 1000) return;

    // The pulses of this interval: a difference of totals, so no pulse is
    // counted twice. reset() would zero the total; start again from there.
    uint32_t total  = geiger.totalPulses();
    uint32_t pulses = total >= lastPulses ? total - lastPulses : total;
    dose.add(geiger, pulses, now - lastMs);   // the real interval, late or not
    lastPulses = total;
    lastMs     = now;

    dose.rollover(trustedNow());
    if (dose.saveDue(now)) saveDose(now);

    if (now - lastPrintMs >= 60000) {
        lastPrintMs = now;
        Serial.printf("day %.4f  month %.4f  total %.4f µSv  "
                      "mean %.3f µSv/h over %lu s\n",
                      dose.dayUSv(), dose.monthUSv(), dose.totalUSv(),
                      dose.averageUSvH(), (unsigned long)dose.measuredSeconds());
    }
}
