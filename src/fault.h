#ifndef fault_h
#define fault_h

#include <Arduino.h>

/*
 * Serious-failure park (sensor not reading, TTN not joining, ...):
 * shut radios + sensor rail + extras down, park the CPU in Stop and WAIT
 * FOR THE WATCHDOG - never spins, never retries by itself. The IWDG
 * (IWDG_TIME_S, intentionally long) then resets the MCU into ONE clean
 * retry per watchdog period, so retries cost IWDG-period-sized slices of
 * Stop-floor current instead of mA-class busy loops.
 *
 * Safe to call from anywhere (never returns). Thresholds are build
 * flags: FAULT_JOIN_MAX (default 3).
 */

[[noreturn]] void enter_fault_hold(const __FlashStringHelper* reason);

/* LMIC/session observations -> may end in enter_fault_hold() */
void           fault_lorawan_is_ready();   // called once os_init() succeeded
void fault_note_joined();
void fault_note_join_failed();                       // EV_JOIN_FAILED / EV_REJOIN_FAILED
void fault_note_tx_without_session(bool has_session); // uplink sent but still no DevAddr

#endif /* fault_h */
