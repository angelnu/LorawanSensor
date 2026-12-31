#include "fault.h"
#include "config.h"
#include "sleep.h"
#include "sensor.h"
#include "lorawan.h"

#ifndef FAULT_JOIN_MAX
#define FAULT_JOIN_MAX 3       // consecutive failures before parking (-D to override)
#endif
#define FAULT_PARK_SLICE_MS 60000UL

static uint8_t s_evt_fails = 0;
static uint8_t s_tx_no_session = 0;
static bool s_lorawan_ready = false;   // set by lorawan_setup() once LMIC is live

void fault_lorawan_is_ready() { s_lorawan_ready = true; }

[[noreturn]] void enter_fault_hold(const __FlashStringHelper* reason) {
    log_error(F("FAULT: "));
    log_error_ln(reason);
    log_flush();

    // radios off first (only if LMIC was initialised - safe from early faults)
    if (s_lorawan_ready)
        lorawan_suspend();

    // sensors: generic path (stops the ones that were ready) ...
    Sensors::sleep();
    // ... plus explicit lidar rail kill (its stop() only runs when init()
    // completed, and init() failures land here)
    #ifdef PIN_LIDAR_POWER
        pinMode(PIN_LIDAR_POWER, INPUT_PULLDOWN);
    #endif

    #ifdef PIN_STATUS_LED
        pinMode(PIN_STATUS_LED, OUTPUT);
        digitalWrite(PIN_STATUS_LED, LOW);
    #endif

    // park: Stop in 60 s slices, IWDG left running on purpose.
    // With IWDG_TIME_S the next watchdog reset is the clean retry;
    // without IWDG (AVR builds) this becomes an ultra-low-power park.
    for (;;) {
        do_sleep(FAULT_PARK_SLICE_MS);
    }
}

void fault_note_joined() {
    s_evt_fails = 0;
    s_tx_no_session = 0;
}

void fault_note_join_failed() {
    if (++s_evt_fails >= FAULT_JOIN_MAX)
        enter_fault_hold(F("TTN: repeated join failures"));
}

void fault_note_tx_without_session(bool has_session) {
    if (has_session) {
        s_tx_no_session = 0;
        return;
    }
    if (++s_tx_no_session >= FAULT_JOIN_MAX)
        enter_fault_hold(F("TTN: uplink attempted without session"));
}
