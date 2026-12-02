#include "homeplate.h"
#include "sleep_floor.h"

#define uS_TO_S_FACTOR 1000000ULL // Conversion factor for micro seconds to seconds
#define SLEEP_TASK_PRIORITY 1
#define TOUCHPAD_WAKE_MASK (int64_t(1) << GPIO_NUM_34)

static volatile unsigned long sleepTime;

// Sleep deadline state shared by the sleep task, delaySleep() (input task,
// MQTT client task, activity callers) and sleepOnMQTTSubscribed() (MQTT client
// task). Every read-modify-write of sleepTime and of the fields below happens
// under sleepMux, so a tap's delaySleep() cannot be overwritten by a lower
// timer-wake deadline computed just before it.
static portMUX_TYPE sleepMux = portMUX_INITIALIZER_UNLOCKED;
static bool timerFloorArmed = false; // timer wake, waiting for the MQTT subscriptions
static bool subscribedSeen = false;  // MQTT subscriptions acknowledged this wake
static unsigned long subscribedAt;   // millis() of that acknowledgement
static bool sleepRequested = false;  // delaySleep() called this wake
static unsigned long requestedUntil; // latest delaySleep() target

// Lower the timer-wake floor if it is armed and the subscriptions are in.
// Call with sleepMux held. Returns true when sleepTime was lowered.
static bool applyTimerFloorLocked()
{
    if (!timerFloorArmed || !subscribedSeen)
        return false;
    timerFloorArmed = false;
    uint32_t target;
    if (!sleepFloorShortenedDeadline(sleepTime, subscribedAt, SLEEP_TIMER_WAKE_GRACE_SEC,
                                     sleepRequested, requestedUntil, &target))
        return false;
    sleepTime = target;
    return true;
}
uint32_t sleepDuration = 0; // set from plateCfg at boot
uint32_t sleepRefresh = 0;

void setSleepDuration(uint32_t sec)
{
    if (sec > 0 && sec < MAX_REFRESH_SEC)
      {
        sleepDuration = sec;
      }
      else
      {
        Serial.printf("[SLEEP][ERROR] refresh value is out of range: %d\n", sec);
      }
}

uint32_t getSleepDuration()
{
    return sleepDuration;
}

void gotoSleepNow()
{
    Serial.println("[SLEEP] prepping for sleep");
    if (sleepRefresh > 0)
    {
        Serial.printf("[SLEEP] overriding sleep %d with %d\n", sleepDuration, sleepRefresh);
        sleepDuration = sleepRefresh;
        sleepRefresh = 0;
    }

    i2cStart();
    // disconnect WiFi as it's no longer needed
    mqttStopTask(); // prevent i2c lock in main thread
    wifiStopTask(); // prevent i2c lock in main thread
    i2cEnd();

    // Prevent integer overflow by checking max sleep duration (ESP32 limit is ~71 minutes)
    const uint32_t MAX_SLEEP_SECONDS = 4200; // ~70 minutes to stay well under ESP32 limit
    uint32_t safeSleepDuration = (sleepDuration > MAX_SLEEP_SECONDS) ? MAX_SLEEP_SECONDS : sleepDuration;
    
    uint64_t sleepMicroseconds = (uint64_t)safeSleepDuration * uS_TO_S_FACTOR;
    if (esp_sleep_enable_timer_wakeup(sleepMicroseconds) != ESP_OK) {
        Serial.printf("[SLEEP] ERROR esp_sleep_enable_timer_wakeup(%llu) invalid value\n", sleepMicroseconds);
    }

    #ifdef WAKE_BUTTON
        // Enable wakeup from deep sleep on WAKE BUTTON
        esp_sleep_enable_ext0_wakeup(WAKE_BUTTON, LOW);
    #endif

    #if defined(ARDUINO_INKPLATE10) || defined(ARDUINO_INKPLATE10V2) || defined(ARDUINO_INKPLATE6) || defined(ARDUINO_INKPLATE6V2)
        // enable wake from MCP port expander
        if (TOUCHPAD_ENABLE)
            esp_sleep_enable_ext1_wakeup(TOUCHPAD_WAKE_MASK, ESP_EXT1_WAKEUP_ANY_HIGH);
    #endif

    #if TOUCHPAD_ENABLE && defined(HAS_TOUCHPADS)
        // Clear any latched MCP interrupt before sleeping. INTF can be set
        // by transient capacitive noise, by the act of enabling GPINTEN
        // while a pin happens to be HIGH, or by a real touch during sleep
        // prep. If left latched the MCP's INT line stays asserted, GPIO 34
        // stays HIGH, and the ESP32's ext1 wakeup fires immediately upon
        // esp_deep_sleep_start() — manifesting as a spurious "touchpad"
        // wake with no actual pad pressed. Reading INTCAP releases the
        // latch and de-asserts INT; a genuine subsequent press will then
        // properly re-trigger the wake.
        i2cStart();
        readMCPRegister(MCP23017_INTCAPA);
        readMCPRegister(MCP23017_INTCAPB);
        i2cEnd();
    #endif

    Serial.printf("[SLEEP] entering sleep for %u seconds (%u min), awake %lu ms\n\n\n", safeSleepDuration, safeSleepDuration / 60, millis());
    vTaskDelay(50 / portTICK_PERIOD_MS);
    esp_deep_sleep_start(); // Put ESP32 into deep sleep. Program stops here.
}

// Wraparound-safe "has the deadline passed?". millis() rolls over every ~49
// days; before always-on the device rebooted every sleep cycle so it could
// never get there, but an externally-powered device now can. Casting the
// unsigned difference to int32_t treats it as a signed delta — positive means
// the deadline is behind us. Same approach as the wake lock expiry check.
static bool deadlinePassed(unsigned long deadline)
{
    return (int32_t)(millis() - deadline) >= 0;
}

void delaySleep(uint seconds)
{
    int32_t ms = (int32_t)(seconds * SECOND);
    bool delayed = false;
    taskENTER_CRITICAL(&sleepMux);
    unsigned long now = millis();
    unsigned long until = now + ms;
    // Remember the request so a later timer-wake floor never cuts it short.
    if (!sleepRequested || (int32_t)(until - requestedUntil) > 0)
        requestedUntil = until;
    sleepRequested = true;
    // if the bumped time is farther in the future than our current sleep time
    int32_t timeLeft = (int32_t)(sleepTime - now);
    if (ms > timeLeft)
    {
        sleepTime = until;
        delayed = true;
    }
    taskEXIT_CRITICAL(&sleepMux);
    if (delayed)
        Serial.printf("[SLEEP] delaying sleep for %u seconds\n", seconds);
}

void checkSleep(void *parameter)
{
    while (true)
    {
        printDebug("[SLEEP] sleep loop..");
        // check the sleep time
        while (!deadlinePassed(sleepTime))
        {
            vTaskDelay(SECOND / portTICK_PERIOD_MS);
        }

        // wait for any wake locks to release
        if (anyWakeLocksHeld())
        {
            vTaskDelay(SECOND / portTICK_PERIOD_MS);
            continue;
        }

        if (plateCfg.alwaysOn)
        {
            // Never deep-sleep. Re-run the default activity on the cadence the
            // sleep duration would have used, and leave WiFi and MQTT up so
            // commands from Home Assistant apply immediately instead of at the
            // next wake — which is the whole point of the mode.
            waitForOTA();
            uint32_t period = getSleepDuration();
            if (period == 0)
            {
                period = (uint32_t)plateCfg.sleepMinutes * 60;
            }
            // Floor the cadence. A zero period would re-arm the deadline to
            // "now" and spin this task, and anything under
            // MIN_ACTIVITY_RESTART_SECS is silently swallowed by the debounce
            // in runActivities — so a short MQTT `refresh` would look like it
            // did nothing at all. Deep sleep never needed this: the ESP32
            // timer takes any value and every wake is a fresh boot.
            if (period < ALWAYS_ON_MIN_PERIOD_SEC)
            {
                period = ALWAYS_ON_MIN_PERIOD_SEC;
            }
            taskENTER_CRITICAL(&sleepMux);
            sleepTime = millis() + ((unsigned long)period * SECOND);
            taskEXIT_CRITICAL(&sleepMux);
            // Heap numbers because this is the one build that runs for weeks:
            // every render ps_malloc()s a full-frame buffer, and fragmentation
            // that a nightly reboot used to paper over now has to be watched.
            Serial.printf("[SLEEP] always-on: refreshing now, next in %u seconds (%u min), up %lus, heap %u free / %u largest\n",
                          period, period / 60, millis() / SECOND,
                          ESP.getFreeHeap(), ESP.getMaxAllocHeap());
            // force: startActivity()'s 60-second debounce assumes the default
            // activity is only re-queued by a button or an MQTT command. Here
            // the timer is authoritative, and at sleepMinutes=1 the debounce
            // would swallow the refresh outright. A deep-sleep wake dodges it
            // only because the statics it tests reset across the reboot.
            startActivity(activityFromString(plateCfg.defaultActivityStr), true);
            continue;
        }

        // wait for mqtt messages to send
        // only check if both wifi and mqtt did not fail
        if (!getWifIFailed() && !getMQTTFailed() && mqttRunning())
        {
            Serial.printf("[SLEEP] waiting on MQTT..\n");
            vTaskDelay(2 * SECOND / portTICK_PERIOD_MS);
            continue; // reset waiting
        }

        startActivity(NONE);
        waitForOTA(); // dont sleep if there is an OTA being performed
        printDebugStackSpace();
        // i2cStart();
        // displayStart();
        // display.einkOff();
        // displayEnd();
        // i2cEnd();
        gotoSleepNow();
    }
}

// sleepOnMQTTSubscribed: the broker acknowledged the subscriptions made on
// connect, so retained Home Assistant commands are now arriving. On a timer
// wake, bring the floor down to SLEEP_TIMER_WAKE_GRACE_SEC from this moment.
// Only the first acknowledgement of a wake counts. It may come before
// sleepTask() runs (setup() is the lowest-priority task), so the timestamp is
// kept and sleepTask() applies it.
void sleepOnMQTTSubscribed()
{
    taskENTER_CRITICAL(&sleepMux);
    bool lowered = false;
    if (!subscribedSeen)
    {
        subscribedSeen = true;
        subscribedAt = millis();
        lowered = applyTimerFloorLocked();
    }
    taskEXIT_CRITICAL(&sleepMux);
    if (lowered)
        Serial.printf("[SLEEP] timer wake: sleeping %u s after the MQTT subscriptions were acknowledged\n",
                      (unsigned)SLEEP_TIMER_WAKE_GRACE_SEC);
}

void sleepTask()
{
    // A timer wake has nobody in front of the screen. Its work holds wake
    // locks (render, fetch, OTA) and the MQTT ACK wait, so the regular floor
    // only matters for retained HA commands, which arrive once the broker has
    // acknowledged our subscriptions. Keep the regular floor until then (a
    // slow or failed broker still gets its full window); sleepOnMQTTSubscribed()
    // lowers it. Cold boots and button/touch wakes keep the regular floor.
    // Always-on devices never sleep: start their timer a full period out, or
    // it fires right after boot and re-renders what setup() just queued.
    bool timerWake = sleepBoot && esp_sleep_get_wakeup_cause() == ESP_SLEEP_WAKEUP_TIMER;
    SleepFloorPlan plan = sleepFloorPlan(plateCfg.alwaysOn, (uint32_t)plateCfg.sleepMinutes * 60, timerWake,
                                         strlen(plateCfg.mqttHost) > 0, SLEEP_TIMEOUT_SEC, SLEEP_TIMER_WAKE_GRACE_SEC);

    taskENTER_CRITICAL(&sleepMux);
    sleepTime = ((unsigned long)plan.initialSec * SECOND) + millis();
    timerFloorArmed = plan.waitForMqtt;
    bool lowered = applyTimerFloorLocked();
    taskEXIT_CRITICAL(&sleepMux);
    if (lowered)
        Serial.printf("[SLEEP] timer wake: sleeping %u s after the MQTT subscriptions were acknowledged\n",
                      (unsigned)SLEEP_TIMER_WAKE_GRACE_SEC);

    xTaskCreate(
        checkSleep,
        "SLEEP_TASK",        // Task name
        // 4096 under arduino-esp32 v3 — eventually calls WiFi.disconnect()
        // via wifiStopTask() which has fat lwIP/WiFi call chains.
        4096,                // Stack size
        NULL,                // Parameter
        SLEEP_TASK_PRIORITY, // Task priority
        NULL                 // Task handle
    );
}
