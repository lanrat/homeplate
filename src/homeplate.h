#pragma once

#include <Inkplate.h>
#include <map>
// Font includes are per-device tier (below)
#include "sleep_duration.h"

// Config: include user's config.h if it exists, then defaults
#if __has_include("config.h")
#include "config.h"
#endif
#include "config_defaults.h"
#include "config_manager.h"

extern void vApplicationStackOverflowHook(xTaskHandle *pxTask,
                                          signed char *pcTaskName);

extern Inkplate display;
extern bool sleepBoot;
extern bool portalSaveReboot;
extern uint bootCount, activityCount, timeToSleep;

#define max(x, y) (((x) >= (y)) ? (x) : (y))

// Reference resolution (Inkplate 10) for proportional scaling
#define REF_WIDTH 1200
#define REF_HEIGHT 825

// Rotation-aware display dimensions. Some drivers rotate the panel in
// begin() — the Inkplate 13 Spectra's portrait-native panel is rotated to
// landscape, transposing the library's compile-time E_INK_WIDTH/E_INK_HEIGHT
// constants relative to the drawing coordinate space. display.width()/height()
// track rotation, so layout code must use these instead of the E_INK_*
// constants. Only valid after display.begin(); not usable in #if directives.
#define HP_WIDTH ((int32_t)display.width())
#define HP_HEIGHT ((int32_t)display.height())

// Proportional scaling macros
#define scaleX(px) ((int32_t)(px) * HP_WIDTH / REF_WIDTH)
#define scaleY(px) ((int32_t)(px) * HP_HEIGHT / REF_HEIGHT)

// Font roles and tier-specific font includes
#if defined(ARDUINO_INKPLATE10) || defined(ARDUINO_INKPLATE10V2) \
 || defined(ARDUINO_INKPLATE6PLUS) || defined(ARDUINO_INKPLATE6PLUSV2) \
 || defined(ARDUINO_INKPLATE6FLICK) || defined(ARDUINO_INKPLATE5V2) \
 || defined(ARDUINO_INKPLATE13SPECTRA)
  // Large tier: 720-1200px height
  #include "fonts/Roboto_12.h"
  #include "fonts/Roboto_16.h"
  #include "fonts/Roboto_32.h"
  #include "fonts/Roboto_48.h"
  #include "fonts/Roboto_64.h"
  #define FONT_SPLASH  Roboto_64
  #define FONT_TITLE   Roboto_48
  #define FONT_HEADING Roboto_32
  #define FONT_BODY    Roboto_16
  #define FONT_SMALL   Roboto_12
#elif defined(ARDUINO_INKPLATE5) || defined(ARDUINO_INKPLATE6) || defined(ARDUINO_INKPLATE6V2)
  // Medium tier: 540-600px height
  #include "fonts/Roboto_8.h"
  #include "fonts/Roboto_12.h"
  #include "fonts/Roboto_16.h"
  #include "fonts/Roboto_24.h"
  #include "fonts/Roboto_48.h"
  #include "fonts/Roboto_64.h"
  #define FONT_SPLASH  Roboto_64
  #define FONT_TITLE   Roboto_48
  #define FONT_HEADING Roboto_24
  #define FONT_BODY    Roboto_12
  #define FONT_SMALL   Roboto_8
#else
  // Small tier: IP6Color (448px) and fallback
  #include "fonts/Roboto_8.h"
  #include "fonts/Roboto_12.h"
  #include "fonts/Roboto_16.h"
  #include "fonts/Roboto_32.h"
  #include "fonts/Roboto_64.h"
  #define FONT_SPLASH  Roboto_64
  #define FONT_TITLE   Roboto_32
  #define FONT_HEADING Roboto_16
  #define FONT_BODY    Roboto_12
  #define FONT_SMALL   Roboto_8
#endif

// Semantic color tokens. Use these in draw code instead of raw BLACK / WHITE
// / C_BLACK so the same source compiles for B&W and color panels.
//   HP_FG     primary foreground (text, borders)
//   HP_BG     primary background
//   HP_ACCENT secondary accent (charts, dividers)
//   HP_WARN   warnings (low battery, errors)
//   HP_OK     success indicator
#if defined(ARDUINO_INKPLATE13SPECTRA)
// The Spectra driver's drawPixel() takes logical palette indices 0-5 and
// silently drops anything above 5, but the library's INKPLATE_BLUE (5) and
// INKPLATE_GREEN (6) defines hold raw Spectra-6 panel codes, not indices —
// passing them draws green and nothing, respectively. Use the logical
// indices directly for blue and green.
#define HP_FG     INKPLATE_BLACK
#define HP_BG     INKPLATE_WHITE
#define HP_ACCENT 4 // blue
#define HP_WARN   INKPLATE_RED
#define HP_OK     5 // green
#elif defined(INKPLATE_IS_COLOR)
#define HP_FG     INKPLATE_BLACK
#define HP_BG     INKPLATE_WHITE
#define HP_ACCENT INKPLATE_BLUE
#define HP_WARN   INKPLATE_RED
#define HP_OK     INKPLATE_GREEN
#else
#define HP_FG     BLACK
#define HP_BG     WHITE
#define HP_ACCENT BLACK
#define HP_WARN   BLACK
#define HP_OK     BLACK
#endif

#ifndef VERSION
#define VERSION "dev"
#endif

// Image "colors" (3bit mode)
#define C_BLACK 0
#define C_GREY_1 1
#define C_GREY_2 2
#define C_GREY_3 3
#define C_GREY_4 4
#define C_GREY_5 5
#define C_GREY_6 6
#define C_WHITE 7

// Display mode used for image rendering on boards that can switch modes.
#ifdef INKPLATE_HAS_DISPLAY_MODES
#define DISPLAY_MODE INKPLATE_3BIT
#endif

// Foreground/background for draw calls made while the panel is still in
// DISPLAY_MODE — i.e. anything drawn over a rendered image, before the mode is
// switched back. HP_FG/HP_BG are the library's 1-bit constants on B&W boards
// (BLACK 1 / WHITE 0), and writePixelInternal() stores the value straight into
// the 3-bit framebuffer as a grey level, so HP_FG lands on grey 1 instead of
// black and HP_BG on grey 0 — which is black, not white. Use these instead.
// Color boards have a single palette and no mode switching, so they alias
// HP_FG/HP_BG.
#if defined(INKPLATE_HAS_DISPLAY_MODES) && DISPLAY_MODE == INKPLATE_3BIT
#define HP_FG_3BIT C_BLACK
#define HP_BG_3BIT C_WHITE
#else
#define HP_FG_3BIT HP_FG
#define HP_BG_3BIT HP_BG
#endif

// for second to ms conversions
#define SECOND 1000

// WiFi
void configureWiFi();
void registerWiFiLogEvents();
void registerWiFiEvents();
void logScanResultsForSSID(const char *ssid, bool rescan);
bool wifiFastConnect();
void wifiRememberAP();
void wifiForgetAP();
void wifiPrepareFullConnect();
void wifiConnectTask();
void wifiStopTask();
void waitForWiFi();
bool getWifIFailed();

// Start the shared mDNS responder. Owns the responder for the whole
// device — other components just call MDNS.addService() on top.
// Idempotent; called automatically from WiFiGotIP() once per boot.
void mdnsStart();
void mdnsStop();

// QR
void displayWiFiQR();
void displayTextQR(const char *text);

// info
void displayInfoScreen();

// Image
bool drawImageFromURL(const char *url);
// Returns true if it painted anything at all — including the error banner it
// draws when the decode fails. Pass renderOk to learn whether the *image*
// actually rendered, which is a stricter condition than the return value.
bool drawImageFromBuffer(uint8_t *buff, size_t size, bool center = true, int8_t ditherOverride = -1, bool *renderOk = nullptr);
// Stash a per-request dither override for the next drawImageFromURL() call.
// Consumed (cleared to -1) on use. Use sentinel -1 = "no override".
void setPendingDitherOverride(int8_t v);
// Drop the cached ETag / Last-Modified for the image on the panel, so the next
// drawImageFromURL() issues an unconditional GET and repaints. Call from any
// code path that puts something else on the glass.
void invalidateImageCache();
// True when this wake may end in a skipped render (we hold validators for an
// image believed to still be on the panel). Progress text painted before that
// is known would be stranded on the glass by the skip, so callers of
// displayStatusMessage that run early in a wake should gate on this.
bool imageCacheArmed();

// Dither
// Parse a user-supplied dither name (HTTP header or MQTT field).
// Returns: -1 = unset / unknown (caller falls back to plateCfg.ditherKernel),
//           0 = explicit "none" (no dithering),
//         1-N = library DitherKernel + 1 (matches plateCfg.ditherKernel encoding).
int8_t parseDitherName(const char *name);
// Fills out with a JSON array of canonical supported dither names (including "off").
// Returns bytes written (excluding NUL), or 0 on overflow.
size_t buildDitherOptionsJson(char *out, size_t outSize);
// Returns the human-readable name for a ditherKernel config value.
// 0 → "off" ("none" rendered as Unknown by HA's mqtt.select);
// 1..DITHER_KERNEL_COUNT → the corresponding library kernel name;
// anything out of range → "(unknown)".
const char *ditherKernelName(uint8_t value);
uint16_t centerTextX(const char *t, int16_t x1, int16_t x2, int16_t y, bool lock = true);
void displayStatusMessage(const char *format, ...);
void displayCriticalMessage(const char *format, ...);
void splashScreen();
void displayRefresh();

// Trmnl
bool trmnlDisplay(const char *url);
void trmnlLogAdd(const char *message);
void trmnlLogSend();

// Input
void startMonitoringButtonsTask();
void checkBootPads();
void setupWakePins();
// Defined only on boards with HAS_TOUCHPADS (Inkplate 10 / 6 originals).
// Reads a single byte from the internal MCP23017 expander register.
unsigned int readMCPRegister(const byte reg);

// Sleep
void startSleep();
void setSleepDuration(uint32_t sec);
uint32_t getSleepDuration();
void gotoSleepNow();

// time
void setupTimeAndSyncTask();
bool getNTPSynced();
String timeString();
String shortDateTimeString();
String fullDateString();
int getDayOfWeek(bool weekStartsOnMonday = false);
int getHour();
int getMinute();

// MQTT
void startMQTTTask();
bool getMQTTFailed();
bool mqttConnected();
void mqttStopTask();
void waitForMQTT();
void sendMQTTStatus();
bool mqttRunning();
void sendMQTTStatus();
void startMQTTStatusTask();
void mqttSendLowBatteryAlert(double voltage);

// OTA
void startOTATask();
void waitForOTA();

// util
const char *bootReason();
uint getBatteryPercent(double voltage);
void printChipInfo();
void lowBatteryCheck();
void printDebugStackSpace();
// Print internal-DRAM free + largest contiguous block + PSRAM free, tagged
// with the supplied label. Used to chase BLE/WiFi/mDNS DRAM leaks per wake
// cycle — see opendisplay-ble-handoff.md "DRAM watch".
void printDramHeap(const char *tag);
void displayBatteryWarning();
void printDebug(const char *s);

// network
// httpCodeOut (optional) receives the HTTP status of the final attempt. It is
// the only way to tell a successful-but-bodyless response (304 Not Modified)
// from a failure: both return nullptr.
uint8_t* httpGet(const char* url, std::map<String, String> *headers, int32_t* defaultLen, uint32_t timeout_sec = 5, std::map<String, String> *responseHeadersOut = nullptr, int *httpCodeOut = nullptr);
uint8_t* httpGetRetry(uint32_t trys, const char* url, std::map<String, String> *headers, int32_t* defaultLen, uint32_t timeout_sec, std::map<String, String> *responseHeadersOut = nullptr, int *httpCodeOut = nullptr);
int httpPost(const char* url, std::map<String, String> *headers, const char* body);

// message
// Font array for findFontSizeFit() — defined in main.cpp (largest to smallest)
extern const GFXfont *fonts[];
extern const size_t fontsCount;
struct FontSizing
{
    const GFXfont *font;
    uint16_t height;
    uint16_t width;
    uint8_t lineHeight;
    uint8_t yAdvance;
};
FontSizing findFontSizeFit(const char *m, uint16_t max_width, uint16_t max_height);
void setMessage(const char *m);
void displayMessage(const char * = NULL);
const char* getMessage();

// activity
enum Activity
{
    NONE,
    HomeAssistant,
    Trmnl,
    OpenDisplay,
    GuestWifi,
    Info,
    Message,
    IMG,
    QRText,
};

// OpenDisplay activity entry point. See opendisplay.md.
bool openDisplayActivity();

Activity activityFromString(const char *s);
const char *activityToString(Activity a);
// Most recently rendered activity (NONE if nothing yet). Persisted in RTC
// memory so it survives deep sleep, matching e-ink panel persistence.
Activity getLastDisplayedActivity();

// force bypasses the 60-second debounce that suppresses re-queuing the default
// activity while it is already running. Used by the always-on refresh timer,
// which is authoritative about when a refresh is due.
void startActivity(Activity activity, bool force = false);
void startActivitiesTask();
bool stopActivity();
void sleepTask();
void delaySleep(uint seconds);
void sleepOnMQTTSubscribed();

/*
 * Wake locks
 */
typedef int8_t WakeLockHandle;
static constexpr WakeLockHandle WAKELOCK_INVALID = -1;

WakeLockHandle acquireWakeLock(const char *name, uint32_t maxHoldSec);
void releaseWakeLock(WakeLockHandle handle);
bool anyWakeLocksHeld();

class WakeLock {
public:
    WakeLock(const char *name, uint32_t maxHoldSec) : handle(acquireWakeLock(name, maxHoldSec)) {}
    ~WakeLock() { releaseWakeLock(handle); }
    WakeLock(const WakeLock &) = delete;
    WakeLock &operator=(const WakeLock &) = delete;
private:
    WakeLockHandle handle;
};

/*
 * Global Settings
 */

// Battery power thresholds
#define BATTERY_VOLTAGE_HIGH 4.2		// for 3.7V nominal battery
#define BATTERY_VOLTAGE_LOW 3.4			// cut-off is ~3.0V
#define BATTERY_VOLTAGE_WARNING_SLEEP 3.2	// prevents deep discharge => longer battery live
#define BATTERY_PERCENT_WARNING 10		// =3.48V

// enable SD card (currently unused)
#define USE_SDCARD false

// debounce time limit for static activities
#define MIN_ACTIVITY_RESTART_SECS 5

// network settings
#define WIFI_TIMEOUT_MS (20 * SECOND) // 20 second WiFi connection timeout
#define WIFI_FAST_CONNECT_TIMEOUT_MS (5 * SECOND) // give up on the cached AP after this and fall back to a full scan
#ifndef WIFI_FAST_CONNECT_MIN_RSSI
#define WIFI_FAST_CONNECT_MIN_RSSI (-75)            // a cached AP weaker than this is dropped after the wake
#endif
#ifndef WIFI_FULL_CONNECT_INTERVAL_MIN
#define WIFI_FULL_CONNECT_INTERVAL_MIN (24 * 60)    // force a full connect at least this often (in minutes of sleep)
#endif
#define WIFI_RECOVER_TIME_MS (30 * SECOND)    // Wait 30 seconds after a failed connection attempt

// input debounce
#define DEBOUNCE_DELAY_MS (SECOND / 2)

// MQTT message sizes
#define MESSAGE_BUFFER_SIZE 2048

// debug settings
#define DEBUG_STACK false
#define DEBUG_PRINT false

// MQTT
#define MQTT_TIMEOUT_MS (20 * SECOND)      // 20 second MQTT connection timeout
#define MQTT_RECOVER_TIME_MS (30 * SECOND) // Wait 30 seconds after a failed connection attempt
#define MQTT_RESEND_CONFIG_EVERY 10
#define MQTT_RETAIN_SENSOR_VALUE true
// How long sendMQTTStatusTask holds off sleep waiting for the broker to ACK the
// sensor-state publishes. Only hit if the broker or link is unusually slow.
#define MQTT_STATUS_ACK_TIMEOUT_MS (20 * SECOND)
// How long mqttStopTask waits for the outbox to drain and the MQTT DISCONNECT
// to reach the wire before giving up and forcing the socket closed.
#define MQTT_DISCONNECT_TIMEOUT_MS (3 * SECOND)
// Priority and core for espMqttClient's internal task (it does all the socket
// I/O and invokes our callbacks). Matches the priority the old connect task ran
// at, so publishes aren't starved by the activity/display tasks.
#define MQTT_CLIENT_TASK_PRIORITY 3
#define MQTT_CLIENT_TASK_CORE 1

// MQTT discovery topic (compile-time constant)
#define MQTT_DISCOVERY_TOPIC "homeassistant"

// Sleep
#define SLEEP_TIMEOUT_SEC 15
// Floor for timer wakes with MQTT: how long to stay up after the broker has
// acknowledged the subscriptions made on connect, for retained Home Assistant
// commands to arrive (brokers may send them just before or after the SUBACK).
// Without MQTT it counts from when sleepTask() runs, after WiFi connects.
// Nobody is in front of the screen on a timer wake, and in-flight work is
// covered by wake locks and the MQTT ACK wait. See sleepTask().
#ifndef SLEEP_TIMER_WAKE_GRACE_SEC
#define SLEEP_TIMER_WAKE_GRACE_SEC 3
#endif
#define MAX_REFRESH_SEC 60*60*24 // 1 day
// Shortest refresh cadence honored in always-on mode. Comfortably above
// MIN_ACTIVITY_RESTART_SECS, whose debounce would otherwise silently drop the
// refresh, and a backstop against a zero period spinning the sleep task.
#define ALWAYS_ON_MIN_PERIOD_SEC 10


