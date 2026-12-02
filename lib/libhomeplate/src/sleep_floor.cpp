#include "sleep_floor.h"

SleepFloorPlan sleepFloorPlan(bool alwaysOn, uint32_t alwaysOnPeriodSec, bool timerWake,
                              bool mqttConfigured, uint32_t regularSec, uint32_t timerWakeSec)
{
    if (alwaysOn)
        return {alwaysOnPeriodSec, false};
    if (!timerWake)
        return {regularSec, false};
    if (!mqttConfigured)
        return {timerWakeSec, false};
    return {regularSec, true};
}

bool sleepFloorShortenedDeadline(uint32_t currentMs, uint32_t anchorMs, uint32_t graceSec,
                                 bool hasRequest, uint32_t requestedUntilMs, uint32_t *out)
{
    uint32_t target = anchorMs + graceSec * 1000UL;
    if (hasRequest && (int32_t)(requestedUntilMs - target) > 0)
        target = requestedUntilMs;
    if ((int32_t)(currentMs - target) <= 0)
        return false; // never extends the deadline
    *out = target;
    return true;
}
