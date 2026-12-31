#include "config.h"
#ifdef SENSOR_LIDAR_VL53L1X_SPARFUNK

#include "sensor.h"
#include <Wire.h>
//#include <ComponentObject.h>
//#include <RangeSensor.h>
#include <SparkFun_VL53L1X.h>
#include "phase_timing.h"
#include "fault.h"
//#include <vl53l1x_class.h>
//#include <vl53l1_error_codes.h>
class Sensor_lidar: Sensor{
    public:
        Sensor_lidar() : Sensor(__FILE__) {}
        #ifdef FLOOR_TEST
        static void floor_test_prep();
        #endif
    private:
        void set_config(device_config_device_t& specific_device_config) override;
        void init (bool firstTime) override;
        bool measure_intern() override;
        void send(CayenneLPP& lpp) override;
        void stop () override;

        SFEVL53L1X ivLidar;

        float distance_dm;
        float old_distance_dm = 0;
        float peak_signal_mcps;
        float old_peak_signal_mcps=0;
        float ambient_light_mcps;
        float old_ambient_light_mcps=0;
};
static Sensor_lidar sensor;

#define DEFAULT_MIN_PERCENTAGE_DISTANCE_2_SEND 5;
#ifndef LIDAR_MAX_DISTANCE_DM
#define LIDAR_MAX_DISTANCE_DM 40.00f   // overridable: -DLIDAR_MAX_DISTANCE_DM=10
#endif
#define DEFAULT_DISTANCE_OFFSET 0
#define MAX_INIT_MS 20

void Sensor_lidar::set_config(device_config_device_t& specific_device_config) {
  specific_device_config.min_percentage_distance_2_send = DEFAULT_MIN_PERCENTAGE_DISTANCE_2_SEND;
  specific_device_config.distance_offset = DEFAULT_DISTANCE_OFFSET;
}





void Sensor_lidar::init(bool firstTime){

  PH_SET(ph_li0);
  pinMode(PIN_LIDAR_POWER, OUTPUT);
  digitalWrite(PIN_LIDAR_POWER, HIGH);

  uint8_t wait_left=MAX_INIT_MS;
  while (ivLidar.begin() != 0)
  {    
    delay(1);
    if (!wait_left--) {
      log_error_ln("Failed to init lidar VL53L1X!");
      // grave: sensor no inicializa -> radio+rail apagados, park hasta el watchdog
      enter_fault_hold(F("LIDAR: init failed"));   // (antes: while(1) a CPU activa)
    }
  }

  if (firstTime) {
    log_debug("Found lidar VL53L1X after (ms) ");
    log_debug_ln(MAX_INIT_MS-wait_left);
  }

  #if defined(SENSOR_LIDAR_VL53L1X_SHORT)
    ivLidar.setDistanceModeShort();
  #elif defined(SENSOR_LIDAR_VL53L1X_MEDIUM)
    ivLidar.setDistanceModeLong();
  #else //Default = long range mode
    ivLidar.setDistanceModeLong();
  #endif
  ivLidar.setOffset(device_config.device.distance_offset);
  #ifdef LIDAR_TIMING_BUDGET_MS
    // build-flag driven: e.g. 20 ms legal ONLY in Short mode (datasheet)
    ivLidar.setTimingBudgetInMs(LIDAR_TIMING_BUDGET_MS);
  #endif
  ivLidar.startRanging();
  PH_SET(ph_li1);

}
void Sensor_lidar::stop(){

  pinMode(PIN_LIDAR_POWER, INPUT_PULLDOWN);
}



bool Sensor_lidar::measure_intern() {
  
  PH_SET(ph_lp0);
  uint16_t poll_guard = 0;
  while (!ivLidar.checkForDataReady())
  {
    if (++poll_guard > 800)   // > any legal timing budget (max 500 ms)
      enter_fault_hold(F("LIDAR: data-ready timeout"));
    delay(1);
  }
  PH_SET(ph_lp1);
  uint16_t distance_raw_mm = ivLidar.getDistance(); //Get the result of the measurement from the sensor
  peak_signal_mcps = ivLidar.getSignalRate();
  ambient_light_mcps = ivLidar.getAmbientRate();
  ivLidar.clearInterrupt();
  PH_SET(ph_lr1);

  ivLidar.stopRanging();

  //Adjust distances
  distance_dm = 0.01f * distance_raw_mm; //Use dm to use at best the 2 decimals in Cayene analog
  log_debug(F("Range status: "));
  log_debug_ln(ivLidar.getRangeStatus());
  if (distance_dm > LIDAR_MAX_DISTANCE_DM)
    distance_dm = LIDAR_MAX_DISTANCE_DM;
  switch(ivLidar.getRangeStatus()){
    case 0:
      break;
    default:
     distance_dm = -ivLidar.getRangeStatus();
  }

  //Debug output
  log_debug(F("DISTANCE RAW (mm): "));
  log_debug_ln(distance_raw_mm);
  log_debug(F("DISTANCE (dm): "));
  log_debug_ln(distance_dm, 2);
  log_debug(F("PEAK SIGNAL (MCPS): "));
  log_debug_ln(peak_signal_mcps, 1);
  log_debug(F("AMBIENT LIGHT (MCPS): "));
  log_debug_ln(ambient_light_mcps, 1);

  //Find if it a value has changed enough
  return (
       (100.0f*(abs(distance_dm - old_distance_dm) / LIDAR_MAX_DISTANCE_DM) >= device_config.device.min_percentage_distance_2_send)
     );
}

void Sensor_lidar::send(CayenneLPP& lpp) { 
  //Add measurements and remember last transmit
  lpp.addAnalogInput(SENSOR_DISTANCE_CHANNEL, distance_dm);
  old_distance_dm = distance_dm;
  lpp.addAnalogInput(SENSOR_PEAK_SIGNAL_CHANNEL, peak_signal_mcps);
  old_peak_signal_mcps = peak_signal_mcps;
  lpp.addLuminosity(SENSOR_LUMINOSITY_CHANNEL, ambient_light_mcps);
  old_ambient_light_mcps = ambient_light_mcps;
}

#ifdef FLOOR_TEST
void Sensor_lidar::floor_test_prep() {
    sensor.ivLidar.stopRanging();
    sensor.ivLidar.setTimingBudgetInMs(33);
    sensor.ivLidar.setIntermeasurementPeriod(60000);
    sensor.ivLidar.startRanging();
}
void lidar_floor_test_prep() { Sensor_lidar::floor_test_prep(); }
#endif

#endif