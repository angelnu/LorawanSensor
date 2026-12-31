#ifndef phase_timing_h
#define phase_timing_h

/* Phase instrumentation for one measurement cycle (bench use only).
   Enabled with -D PHASE_TIMING (PLATFORMIO_BUILD_FLAGS=...), compiled
   out entirely otherwise. All values are micros() timestamps. */

#ifdef PHASE_TIMING

#include <Arduino.h>

extern uint32_t ph_t0;      // loop_work entry (just woke from Stop)
extern uint32_t ph_res;     // after lorawan_resume()
extern uint32_t ph_setupo;  // after Sensors::setup() (all init())
extern uint32_t ph_li0;     // lidar init start (power on)
extern uint32_t ph_li1;     // lidar init end (startRanging issued)
extern uint32_t ph_lp0;     // before data-ready poll
extern uint32_t ph_lp1;     // after data-ready poll
extern uint32_t ph_lr1;     // after result reads
extern uint32_t ph_c0;      // battery/temp sensor start
extern uint32_t ph_c1;      // battery/temp sensor end
extern uint32_t ph_sl0;     // Sensors::sleep() start
extern uint32_t ph_sl1;     // Sensors::sleep() end
extern uint32_t ph_tx0;     // before lorawan_send (0 = no TX)
extern uint32_t ph_tx1;     // after lorawan_send
extern uint32_t ph_end;     // after lorawan_suspend()
extern uint16_t ph_vit;     // Vref stabilisation loop iterations

void ph_report();

#define PH_SET(var) (var = micros())
#define PH_INC(var) (++(var))

#else

#define PH_SET(var) ((void)0)
#define PH_INC(var) ((void)0)

#endif /* PHASE_TIMING */

#endif /* phase_timing_h */
