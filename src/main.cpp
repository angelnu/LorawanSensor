#include "config.h"
#include "phase_timing.h"
#include "sleep.h"
#include "lorawan.h"
#include "sensor.h"
//#include "STM32LowPower.h"
#ifdef IWDG_TIME_S
#include "IWatchdog.h"
#endif

#ifdef FLOOR_TEST
void lidar_floor_test_prep();  // see lidar_VL53L1X_sparkfunk.cpp
#endif

void setup() {

    #ifdef DEBUG_DURING_SLEEP
        HAL_DBGMCU_EnableDBGStopMode();
    #elif defined(NO_DEBUG_DURING_SLEEP)
        HAL_DBGMCU_DisableDBGStopMode();
    #endif

    sleep_setup();
    Serial.begin(serialPortSpeed);
    
    #ifdef IWDG_TIME_S
      if (IWatchdog.isReset(/* clear */ true)) {
        log_info_ln(F("Reset from watchdog -> sleeping"));
        #ifdef PIN_STATUS_LED
          //Blink error
          pinMode(PIN_STATUS_LED, OUTPUT);
          for (size_t i=0;i<5;i++) {
            digitalWrite(PIN_STATUS_LED, HIGH);
            delay(200);
            digitalWrite(PIN_STATUS_LED, LOW);
            delay(200);
          }
        #endif
        log_flush();
        do_sleep(PAUSE_SECONDS_AFTER_WATCHDOG * 1000);
      }

      //Enable watchdog
      IWatchdog.begin(IWDG_TIME_S*1000*1000);
      
    #endif

    //Give a few seconds to connect programmer
    delay(5*1000);
    
    init_device_config();
    print_buildinfo();
    
    Sensors::setup();
        #ifdef FLOOR_TEST
        lidar_floor_test_prep();   // autonomous: 33ms TB, 60s IMP
        #endif
    #ifdef PIN_STATUS_LED
      pinMode(PIN_STATUS_LED, OUTPUT);
      digitalWrite(PIN_STATUS_LED, HIGH);
    #endif
  
    lorawan_setup();
    
    log_info_ln(F("Starting"));
    log_flush();

    #ifdef PIN_STATUS_LED
      pinMode(PIN_STATUS_LED, OUTPUT);
      digitalWrite(PIN_STATUS_LED, LOW);
    #endif
}

CayenneLPP lpp(51);
void loop_work() {

    PH_SET(ph_t0);
    #ifdef IWDG_TIME_S
      IWatchdog.reload();
    #endif
    
    lorawan_resume();
    PH_SET(ph_res);
    
    //Measure
    bool mustSend = Sensors::measure(lpp);

    // Start job (sending automatically starts OTAA too)
    if (mustSend) {
      PH_SET(ph_tx0);
      lorawan_send(lpp.getBuffer(), lpp.getSize());
      PH_SET(ph_tx1);
    }

    lorawan_suspend();
    PH_SET(ph_end);
    #ifdef PHASE_TIMING
      ph_report();
    #endif

}

void loop() {
  #ifdef FLOOR_TEST
    // FLOOR TEST: MCU silent in Stop (arch-B rail), IWDG chunks only
    #ifdef IWDG_TIME_S
      IWatchdog.reload();
    #endif
    do_sleep(250000);
  #else
  loop_periodically(device_config.measure_interval_s*1000, loop_work); 
  #endif
  //log_info(F("WAIT"));
  //while(1){IWatchdog.reload();delay(5*1000);};
}
