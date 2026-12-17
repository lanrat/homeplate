#pragma once

#include <cstdint>

struct HomePlateConfig {
    // Network
    char hostname[33];
    char staticIp[16];
    char staticSubnet[16];
    char staticGateway[16];
    char staticDns[16];

    // NTP & Time
    char ntpServer[65];
    char timezone[65]; // POSIX TZ string

    // Sleep
    uint16_t sleepMinutes;
    uint16_t quickSleepSec;
    // Never deep-sleep: stay awake and connected so MQTT commands take effect
    // immediately, re-running the default activity every sleepMinutes instead
    // of sleeping between renders. Intended for externally-powered devices —
    // on battery it will flatten the pack in well under a day.
    bool alwaysOn;

    // Content
    char imageUrl[257];
    char defaultActivityStr[20]; // "HomeAssistant", "Trmnl", etc.

    // TRMNL
    char trmnlUrl[257];
    char trmnlId[65];
    char trmnlToken[65];
    bool trmnlEnableLog;

    // Guest WiFi QR
    char qrWifiName[65];
    char qrWifiPassword[65];

    // MQTT
    char mqttHost[65];
    uint16_t mqttPort;
    char mqttUser[65];
    char mqttPassword[65];
    // Derived from WiFi MAC at boot; not user-configurable. Format: "homeplate_<last2bytesMAC>".
    // Stable across renames so HA entity history survives hostname / device-name edits.
    char mqttNodeId[33];
    char mqttDeviceName[33]; // HA device display name; defaults to hostname when blank
    uint32_t mqttExpireAfterSec; // 0 = auto-compute from sleep time

    // Display
    bool displayLastUpdateTime;
    // Image dithering kernel. 0 = None (no dithering, default). 1-7 map to
    // Image::DitherKernel enum values shifted by +1 (so 0 can mean "off"):
    //   1=FloydSteinberg, 2=JarvisJudiceNinke, 3=Atkinson, 4=Burkes,
    //   5=Stucki, 6=SierraLite, 7=ReducedDiffusion
    uint8_t ditherKernel;

    // OTA
    bool enableOta;

    // Internal state (not user-editable)
    bool configured; // true if config has been saved to NVS at least once
};

extern HomePlateConfig plateCfg;

// Load config from NVS (with compile-time defaults as fallback)
void loadConfig();

// Save current config to NVS
void saveConfig();

// Check if config has been saved to NVS at least once
bool isConfigured();

// Log all config values to Serial (sensitive fields are masked)
void logConfig();

// Run WiFiManager for initial connection and config portal
// If forcePortal is true, always opens the config portal (even if WiFi connects)
// Returns true if WiFi connected, false on timeout
bool startWiFiManager(bool forcePortal = false);

// Display the config mode screen (AP SSID + QR code)
void displayConfigModeScreen(const char *apSsid);

// Display unconfigured/sleeping message
void displayUnconfiguredScreen();

// Get MQTT expire after sec (auto-computes if 0)
uint32_t getMqttExpireAfterSec();

// Get NTP sync interval (computed from sleep minutes)
uint16_t getNtpSyncInterval();

// Apply the current plateCfg.timezone via setenv("TZ", ...) + tzset()
void applyTimezone();

// One-shot "enter setup mode on next boot" NVS flag, set by the MQTT
// setup_mode button. Consumed (cleared) at boot.
void setForcePortalFlag(bool v);
bool consumeForcePortalFlag();

// One-shot "this boot follows a config-portal save" NVS flag, set just before
// the portal reboots. Consumed (cleared) at boot into the portalSaveReboot
// global. Lets the MQTT handler clear stale retained /set only after a portal
// save, not on every cold boot.
void setPortalSavedFlag(bool v);
bool consumePortalSavedFlag();

// One-shot "this restart was requested by an MQTT Reboot / Enter Setup Mode
// button" NVS flag, set just before that restart. Consumed (cleared) on the
// first MQTT connect afterwards, which then ignores and clears any retained
// button press instead of acting on it, so a press whose retained clear did
// not stick can never restart the device in a loop.
void setButtonRestartFlag(bool v);
bool consumeButtonRestartFlag();

// True when the firmware VERSION differs from the one recorded in NVS by the
// previous call (or none was recorded, as on an upgrade from firmware that
// predates this), and records the current one. Called once, on the first MQTT
// connect, so a retained button press left by other firmware is not acted on.
bool consumeFirmwareChanged();
