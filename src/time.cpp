#include <NTPClient.h>
#include <ESP32Time.h>

#include "homeplate.h"
#define NTP_TASK_PRIORITY 3

#define JAN_1_2000 946684800

bool ntpSynced = false;
bool rtcSet = false;

ESP32Time rtc;

long tzOffset(time_t epoch) {
    struct tm utc;
    gmtime_r(&epoch, &utc);
    utc.tm_isdst = -1; // let mktime auto-detect DST from the active TZ rule
    // mktime interprets its argument as local time, so the difference
    // between epoch (UTC) and mktime(utc_components) gives the TZ offset
    return (long)difftime(epoch, mktime(&utc));
}

bool getNTPSynced()
{
    return ntpSynced;
}

// Set for as long as an ntpSync task exists. waitForWiFi() inside the retry
// loop blocks indefinitely while WiFi is down, so the task can outlive its
// nominal 5 attempts by any amount — and the always-on resync loop must not
// stack up a fresh 8k task on top of one that is still parked.
static volatile bool ntpSyncRunning = false;

void ntpSync(void *parameter)
{
    ntpSyncRunning = true;
    if (strlen(plateCfg.ntpServer) == 0)
    {
        Serial.println("[TIME] NTP server not configured, skipping sync");
        ntpSyncRunning = false;
        vTaskDelete(NULL);
        return;
    }

    WiFiUDP ntpUDP;
    NTPClient timeClient(ntpUDP, plateCfg.ntpServer);
    const int MAX_NTP_RETRIES = 5;
    int retryCount = 0;
    while (retryCount < MAX_NTP_RETRIES)
    {
        printDebug("[TIME] loop...");
        waitForWiFi();
        Serial.printf("[TIME] Syncing RTC to NTP (attempt %d/%d)\n", retryCount + 1, MAX_NTP_RETRIES);
        timeClient.begin();
        bool updated;
        if (retryCount == 0 && !plateCfg.alwaysOn)
        {
            // Hold the wake for the first attempt (DNS + forceUpdate()): a
            // timer wake's sleep floor can be only a few seconds, and sleeping
            // mid-sync skips the drift correction until the next resync boot.
            // Taken after waitForWiFi() so the hold time stays bounded.
            WakeLock lock("ntp", 15);
            updated = timeClient.forceUpdate();
        }
        else
        {
            updated = timeClient.forceUpdate();
        }
        if (!updated)
        {
            retryCount++;
            Serial.printf("[TIME] NTP Sync failed\n");
            if (retryCount >= MAX_NTP_RETRIES)
            {
                Serial.printf("[TIME] NTP Sync failed after %d attempts, giving up\n", MAX_NTP_RETRIES);
                break;
            }
            vTaskDelay((30 * SECOND) / portTICK_PERIOD_MS);
            continue;
        }
        timeClient.end();

        // get current times for comparison after sync
        unsigned long localTime = rtc.getLocalEpoch();

        /* RTC */
        i2cStart();
        uint32_t rtcEpoch = display.rtc.getEpoch();
        time_t ntp_et = timeClient.getEpochTime();
        display.rtc.setEpoch(ntp_et);
        rtc.setTime(ntp_et);
        i2cEnd();

        // print how far the clocks are off
        long delta_s = (ntp_et - localTime);
        Serial.printf("[TIME] Internal clock was adjusted by %ld seconds\n", delta_s);
        Serial.printf("[TIME] Internal RTC was adjusted by %lld seconds\n", (long long)(ntp_et - rtcEpoch));

        ntpSynced = true;
        // TZ env (set in config_manager via setenv/tzset) drives localtime
        // conversion inside ESP32Time; rtc.offset must stay 0 to avoid
        // double-applying the offset. tzOffset() is computed only for the
        // informational log line below.
        long offset = tzOffset(ntp_et);
        localTime = rtc.getLocalEpoch();
        Serial.printf("[TIME] NTP UNIX time Epoch(%lld)\n", (long long)ntp_et);
        Serial.printf("[TIME] Timezone offset: (%ld) %ld hours\n", offset, (offset/60/60));
        Serial.printf("[TIME] synced local UNIX time Epoch(%ld) %s \n", localTime, fullDateString().c_str());

        i2cStart();
        rtcSet = display.rtc.isSet();
        i2cEnd();
        if (!rtcSet) {
            Serial.printf("[TIME] ERROR: Failed to set RTC!\n");
        }

        break;
    }
    printDebugStackSpace();
    ntpSyncRunning = false;
    vTaskDelete(NULL); // end self task
}

// A sleeping device re-syncs by boot count (see getNtpSyncInterval), which
// works because every refresh is a fresh boot. An always-on device boots once
// and then never again, so that check can never fire and the clock would drift
// untouched for as long as the device stays up. Re-sync on elapsed time
// instead, on the same roughly-daily cadence.
#define NTP_ALWAYS_ON_RESYNC_SEC (24 * 60 * 60)

static void ntpResyncLoop(void *parameter)
{
    while (true)
    {
        vTaskDelay((NTP_ALWAYS_ON_RESYNC_SEC * SECOND) / portTICK_PERIOD_MS);
        if (ntpSyncRunning)
        {
            // Almost certainly parked in waitForWiFi(). Spawning a second one
            // would not reach the network either, and over a long outage the
            // 8k stacks would accumulate one per day until the heap is gone.
            Serial.println("[TIME] always-on: previous NTP sync still running, skipping this round");
            continue;
        }
        Serial.println("[TIME] always-on: periodic NTP re-sync");
        // ntpSync deletes itself when done, so each round is a fresh task
        // rather than a long-lived one holding an 8k stack between syncs.
        xTaskCreate(ntpSync, "NTP_TASK", 8192, NULL, NTP_TASK_PRIORITY, NULL);
    }
}

void setupTimeAndSyncTask()
{
    unsigned long localTime = rtc.getLocalEpoch();
    uint32_t rtcEpoch = 0;
    i2cStart();
    rtcSet = display.rtc.isSet();
    if (rtcSet) {
        rtcEpoch = display.rtc.getEpoch();
        Serial.printf("[TIME] Internal Clock and RTC differ by %ld seconds. local(%ld) RTC(%ld)\n", (localTime - rtcEpoch), localTime, rtcEpoch);
    }
    i2cEnd();

    // On cold boot the ESP32 system clock starts at 0; ESP-IDF preserves it
    // across deep sleep but not across power-on. If the hardware RTC has a
    // sane value, seed the system clock from it so user-facing time is right
    // before NTP sync completes.
    if (rtcSet && rtcEpoch >= JAN_1_2000 && localTime < JAN_1_2000) {
        rtc.setTime(rtcEpoch);
        localTime = rtc.getLocalEpoch();
        Serial.printf("[TIME] Seeded system clock from hardware RTC: %lu\n", localTime);
    }

    Serial.printf("[TIME] local time (%lu) %s\n", localTime, fullDateString().c_str());

    if (rtcSet && rtcEpoch < JAN_1_2000) {
        Serial.printf("[TIME] ERROR: RTC time is too far in past. RTC likely has wrong value!\n");
        rtcSet = false;
    }

    if (strlen(plateCfg.ntpServer) > 0)
    {
        uint16_t syncInterval = getNtpSyncInterval();
        // Sync RTC if unset or fresh boot
        bool resync = ((bootCount % syncInterval) == 0);
        if (resync) Serial.printf("[TIME] re-syncing NTP: on boot %d, every %d\n", bootCount, syncInterval);
        if (!rtcSet || !sleepBoot || resync)
        {
            xTaskCreate(
                ntpSync,           /* Task function. */
                "NTP_TASK",        /* String with name of task. */
                // 8192 under arduino-esp32 v3 — UDP/WiFi/lwIP call chains
                // overflow at 2048 (which worked under v2.0.17).
                8192,              /* Stack size */
                NULL,              /* Parameter passed as input of the task */
                NTP_TASK_PRIORITY, /* Priority of the task. */
                NULL);             /* Task handle. */
        }

        if (plateCfg.alwaysOn)
        {
            xTaskCreate(ntpResyncLoop, "NTP_RESYNC_TASK", 2048, NULL, NTP_TASK_PRIORITY, NULL);
        }
    }
}

String fullDateString() {
    return rtc.getTimeDate(true);
}

String shortDateTimeString() {
    return rtc.getTime("%Y-%m-%d %H:%M");
}

String timeString() {
    return rtc.getTime("%H:%M");
}

int getDayOfWeek(bool weekStartsOnMonday) {
    if (!rtcSet) {
        return -1;
    }

    int dow = rtc.getDayofWeek();
    if (weekStartsOnMonday) {
        return (dow == 0) ? 7 : dow;
    } else {
        return dow + 1;
    }
}

int getHour() {
    if (!rtcSet) {
        return -1;
    }
    return rtc.getHour(true);
}

int getMinute() {
    if (!rtcSet) {
        return -1;
    }
    return rtc.getMinute();
}
