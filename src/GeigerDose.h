#pragma once

/**
 * @file GeigerDose.h
 * @brief Accumulated dose in day, month, year and lifetime buckets, with the
 *        time it was measured over.
 *
 * A separate header: GeigerMeasurement.h does not include it, and a sketch that
 * wants only rates pays nothing for it.
 *
 * @section counts Fed from counts, not from a dose rate
 * add() takes the pulses of a disjoint interval, not a GeigerReading. Every
 * reading covers a sliding window that overlaps its neighbours, so summing
 * readings counts each pulse many times over; and an adaptive window can be
 * invalid for seconds at a time. Counts have neither problem: the dose of one
 * count is a constant of the tube, 1 / (sensitivity × 60) µSv, however long it
 * took to arrive.
 *
 * @section deadtime Dead time
 * add() applies the instrument's dead-time compensation to each interval's
 * count, at that interval's rate — as RadPro does for its cumulative dose since
 * 3.2. With compensation off (the default) the factor is 1. addCounts() takes
 * counts that are already compensated, or deliberately not.
 *
 * @section double double, not float
 * At background one second adds ~3e-5 µSv while a year totals ~900. A float
 * holds seven significant digits, so increments that small would vanish into
 * rounding and the yearly figure would quietly stop growing.
 *
 * @section persistence Persistence is the application's
 * Nothing here touches flash. The state is a plain struct: state() hands out a
 * copy, restore() takes one back at boot, and saveDue() says when a copy is
 * worth writing — after GEIGER_DOSE_WRITE_USV of dose or GEIGER_DOSE_WRITE_MS of
 * time, whichever comes first. Where it goes (Preferences, FRAM, RTC memory, a
 * retained MQTT message) and how a torn write is survived depend on the
 * storage, and are decided where the storage is known. The GeigerDosePersist
 * example shows a periodic Preferences save.
 *
 * @section rollover Rollover needs a trustworthy clock
 * rollover() is given the local time and ignores 0. A device starting at 1970
 * would otherwise roll day, month and year over at once and zero the buckets —
 * the very thing the dose exists to keep.
 *
 * @section threads Threads
 * On ESP32 one task may add counts while another reads, saves or resets: every
 * public member takes one lock. ESP8266 has no tasks, and the lock is empty.
 */

#include <Arduino.h>
#include <time.h>
#include <math.h>
#include "GeigerMeasurement.h"
#if defined(ARDUINO_ARCH_ESP32)
#  include <mutex>
#endif

/// Save once this much dose has accumulated since the last save, in µSv.
#ifndef GEIGER_DOSE_WRITE_USV
#  define GEIGER_DOSE_WRITE_USV 1.0
#endif

/// …or after this long, if anything has accumulated at all, in ms. Bounds the
/// loss on a power cut: about 0.1 µSv at background with the default hour.
#ifndef GEIGER_DOSE_WRITE_MS
#  define GEIGER_DOSE_WRITE_MS (60UL * 60UL * 1000UL)
#endif

class GeigerDose {
public:
    /**
     * @brief Everything that has to survive a reboot.
     *
     * Plain data with a fixed layout, so it can be stored whole. If it is,
     * store a version alongside: a later field added here changes the size, and
     * an old record should then be recognised, not misread.
     */
    struct State {
        double total = 0.0;   ///< since totalStart, µSv
        double year  = 0.0;   ///< current calendar year, µSv
        double month = 0.0;   ///< current calendar month, µSv
        double day   = 0.0;   ///< current calendar day, µSv

        /**
         * Seconds spent measuring, accumulated with the dose. A dose alone
         * cannot be compared with anything, because it does not say how long it
         * took: a device that was off for an hour reports a smaller figure that
         * looks like a lower field. total / totalSeconds is an average rate, and
         * that can be held against a reference instrument.
         */
        uint32_t totalSeconds = 0;

        time_t totalStart = 0;   ///< when the total was last reset, 0 if unknown
        time_t yearStart  = 0;
        time_t monthStart = 0;
        time_t dayStart   = 0;

        /// Calendar position of the open buckets, for detecting a rollover;
        /// 0 until rollover() has seen a trustworthy time.
        int16_t curYear  = 0;   ///< full year, e.g. 2026
        int8_t  curMonth = 0;   ///< 1-12
        int8_t  curDay   = 0;   ///< 1-31
    };

    // ─── Accumulation ─────────────────────────────────────────────────────

    /**
     * @brief Adds the pulses of one interval, dead-time compensated.
     *
     * @param g         The instrument: its sensitivity and dead-time settings.
     * @param pulses    Pulses counted in the interval — e.g. the difference of
     *                  two totalPulses() readings. Intervals must not overlap.
     * @param elapsedMs How long the interval was. It sets the rate the dead-time
     *                  correction is evaluated at, and adds to the measuring
     *                  time; the dose of a count does not depend on it. A late
     *                  call simply covers a longer interval.
     */
    void add(const GeigerMeasurement& g, uint32_t pulses, uint32_t elapsedMs) {
        float factor = 1.0f;
        if (pulses && elapsedMs)
            factor = g.deadTimeFactor((float)pulses * 1000.0f / (float)elapsedMs);
        addCounts((float)pulses * factor, g.getSensitivity(), elapsedMs);
    }

    /**
     * @brief Adds counts as given, with no dead-time correction.
     *
     * @param counts      Counts of one interval, compensated or not as the
     *                      caller decides.
     * @param sensitivity CPM per µSv/h; a non-positive value adds time only.
     * @param elapsedMs   Length of the interval. Whole seconds go to the
     *                    measuring time and the remainder is carried, so calls
     *                    every 1003 ms do not undercount it.
     */
    void addCounts(float counts, float sensitivity, uint32_t elapsedMs) {
        Guard lk(_lock);
        _msCarry += elapsedMs;
        uint32_t secs = _msCarry / 1000;
        _msCarry -= secs * 1000;
        // Before the early return: a second with no counts is still a second
        // spent measuring, and at background most of them are.
        if (secs) { _s.totalSeconds += secs; _dirty = true; }

        if (!(counts > 0.0f) || !(sensitivity > 0.0f)) return;
        double uSv = (double)counts / ((double)sensitivity * 60.0);
        _s.total += uSv;
        _s.year  += uSv;
        _s.month += uSv;
        _s.day   += uSv;
        _sinceSave += uSv;
        _dirty = true;
    }

    /**
     * @brief Rolls the buckets over when the calendar has moved on.
     *
     * @param now Local time that is known to be right — NTP has synced, or the
     *            RTC kept its time. 0 when it is not: nothing happens, and dose
     *            keeps going into the open buckets until time is reliable.
     *
     * The first trustworthy time is adopted, not treated as a rollover, or the
     * very first sync would zero everything. A new year is also a new month and
     * a new day, and they are evaluated in that order.
     */
    void rollover(time_t now) {
        if (now <= 0) return;
        struct tm t;
        if (!localtime_r(&now, &t)) return;
        int16_t y = (int16_t)(t.tm_year + 1900);
        int8_t  m = (int8_t)(t.tm_mon + 1);
        int8_t  d = (int8_t)t.tm_mday;

        Guard lk(_lock);
        if (_s.curYear == 0) {
            _s.curYear = y; _s.curMonth = m; _s.curDay = d;
            if (_s.totalStart == 0) _s.totalStart = now;
            _s.yearStart = _s.monthStart = _s.dayStart = now;
            _dirty = true;
            return;
        }
        if (y != _s.curYear) {
            _s.year = 0.0;  _s.yearStart = now;  _s.curYear = y;
            _s.month = 0.0; _s.monthStart = now; _s.curMonth = m;
            _s.day = 0.0;   _s.dayStart = now;   _s.curDay = d;
            _dirty = true;
            return;
        }
        if (m != _s.curMonth) {
            _s.month = 0.0; _s.monthStart = now; _s.curMonth = m;
            _s.day = 0.0;   _s.dayStart = now;   _s.curDay = d;
            _dirty = true;
            return;
        }
        if (d != _s.curDay) {
            _s.day = 0.0; _s.dayStart = now; _s.curDay = d;
            _dirty = true;
        }
    }

    /**
     * @brief Zeroes every bucket and the measuring time — for a tube change.
     *
     * @param now Trustworthy local time to start the periods from, or 0; the
     *            next rollover() with a real time then adopts it.
     *
     * Leaves a save due at once, so the zeroes are stored before the old
     * values can come back from storage on a reboot.
     */
    void reset(time_t now) {
        Guard lk(_lock);
        _s = State();
        _msCarry = 0;
        if (now > 0) {
            struct tm t;
            if (localtime_r(&now, &t)) {
                _s.totalStart = _s.yearStart = _s.monthStart = _s.dayStart = now;
                _s.curYear  = (int16_t)(t.tm_year + 1900);
                _s.curMonth = (int8_t)(t.tm_mon + 1);
                _s.curDay   = (int8_t)t.tm_mday;
            }
        }
        _sinceSave = 0.0;
        _dirty     = true;
        _forceSave = true;
    }

    // ─── Readings ─────────────────────────────────────────────────────────

    double   totalUSv()        const { Guard lk(_lock); return _s.total; }
    double   yearUSv()         const { Guard lk(_lock); return _s.year;  }
    double   monthUSv()        const { Guard lk(_lock); return _s.month; }
    double   dayUSv()          const { Guard lk(_lock); return _s.day;   }
    uint32_t measuredSeconds() const { Guard lk(_lock); return _s.totalSeconds; }

    /**
     * @brief Mean dose rate over the whole measuring time, µSv/h; NAN before
     *        the first second.
     *
     * The figure to compare against a reference instrument: unlike a dose it
     * does not depend on how long each device ran.
     */
    double averageUSvH() const {
        Guard lk(_lock);
        return _s.totalSeconds ? (_s.total * 3600.0 / _s.totalSeconds) : NAN;
    }

    // ─── Persistence (the application's) ──────────────────────────────────

    /// A copy of everything to store; a reference would be read without the lock.
    State state() const { Guard lk(_lock); return _s; }

    /**
     * @brief Takes a stored state back, at boot.
     *
     * @return false, changing nothing, for a state that cannot be real: a
     *         bucket that is negative or not a number, or a calendar position
     *         out of range. What is plausible beyond that — a total from
     *         another tube, say — is the application's to judge.
     */
    bool restore(const State& s) {
        if (!_finite(s.total) || !_finite(s.year) ||
            !_finite(s.month) || !_finite(s.day)) return false;
        if (s.curYear != 0 &&
            (s.curMonth < 1 || s.curMonth > 12 || s.curDay < 1 || s.curDay > 31))
            return false;
        Guard lk(_lock);
        _s         = s;
        _msCarry   = 0;
        _sinceSave = 0.0;
        _dirty     = false;
        _forceSave = false;
        return true;
    }

    /**
     * @brief Whether a save is worth doing now: something has changed, and
     *        GEIGER_DOSE_WRITE_USV of dose or GEIGER_DOSE_WRITE_MS of time has
     *        accumulated since the last one — or reset() asked for it.
     *
     * Cheap; call it once a second. Saves before a planned restart or an OTA
     * need no permission: store state() then, whatever this says.
     */
    bool saveDue(uint32_t nowMs) const {
        Guard lk(_lock);
        if (_forceSave) return true;
        if (!_dirty) return false;
        return _sinceSave >= GEIGER_DOSE_WRITE_USV ||
               (nowMs - _lastSaveMs) >= GEIGER_DOSE_WRITE_MS;
    }

    /**
     * @brief Records that state() has been stored.
     *
     * Call after the write succeeded, not before. Counts added between the
     * state() and this call are in neither the stored copy nor the next
     * policy's tally; at one second of dose, the next save carries them.
     */
    void markSaved(uint32_t nowMs) {
        Guard lk(_lock);
        _sinceSave  = 0.0;
        _lastSaveMs = nowMs;
        _dirty      = false;
        _forceSave  = false;
    }

private:
#if defined(ARDUINO_ARCH_ESP32)
    using Lock  = std::mutex;
    using Guard = std::lock_guard<std::mutex>;
#else
    struct Lock {};
    struct Guard { explicit Guard(Lock&) {} };
#endif
    mutable Lock _lock;

    static bool _finite(double v) { return !isnan(v) && !isinf(v) && v >= 0.0; }

    State    _s;
    uint32_t _msCarry    = 0;
    double   _sinceSave  = 0.0;
    uint32_t _lastSaveMs = 0;
    bool     _dirty      = false;
    bool     _forceSave  = false;
};
