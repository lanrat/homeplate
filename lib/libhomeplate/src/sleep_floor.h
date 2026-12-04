#ifndef UTIL_SLEEP_FLOOR_H
#define UTIL_SLEEP_FLOOR_H
#include <stdint.h>

// How long a wake stays up before the sleep task may deep-sleep (the "floor"),
// before wake locks and delaySleep() requests are taken into account.
struct SleepFloorPlan {
    uint32_t initialSec; // deadline, counted from when the sleep task starts
    bool waitForMqtt;    // lower it once the MQTT subscriptions are acknowledged
};

// Timer wakes have nobody in front of the screen: with MQTT, keep the regular
// floor until the subscriptions are acknowledged and then lower it (see
// sleepFloorShortenedDeadline); without MQTT there is nothing to wait for.
// Cold boots and button/touch wakes keep the regular floor. Always-on devices
// never deep-sleep, so their first deadline is one refresh period out.
SleepFloorPlan sleepFloorPlan(bool alwaysOn, uint32_t alwaysOnPeriodSec, bool timerWake,
                              bool mqttConfigured, uint32_t regularSec, uint32_t timerWakeSec);

// Deadline once the floor is lowered to graceSec after anchorMs, never earlier
// than the latest delaySleep() target (requestedUntilMs, when hasRequest).
// Returns true and sets *out only when that is earlier than currentMs.
// All values are millis() timestamps; comparisons survive wraparound.
bool sleepFloorShortenedDeadline(uint32_t currentMs, uint32_t anchorMs, uint32_t graceSec,
                                 bool hasRequest, uint32_t requestedUntilMs, uint32_t *out);

#endif
