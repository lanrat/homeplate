#include <WiFiManager.h>
#include <Preferences.h>
#include <esp_mac.h>
#include <qrcode.h>
#include "homeplate.h"

// Last 2 bytes of the WiFi STA MAC as lowercase hex, e.g. "a1b2".
// Used to make per-device defaults unique on networks with multiple HomePlates.
static void macSuffix(char *out, size_t outSize)
{
    uint8_t mac[6] = {0};
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    snprintf(out, outSize, "%02x%02x", mac[4], mac[5]);
}

void renderQR(QRCode qrcode, uint32_t x, uint32_t y, uint32_t size);

HomePlateConfig plateCfg;

static Preferences preferences;
static const char *NVS_NAMESPACE = "homeplate";

// ---- NVS helpers ----

static void loadString(const char *key, char *dest, size_t destSize, const char *defaultVal)
{
    String val = preferences.getString(key, defaultVal);
    strlcpy(dest, val.c_str(), destSize);
}

static void saveString(const char *key, const char *value)
{
    preferences.putString(key, value);
}

// ---- Config logging ----

static const char *maskValue(const char *value)
{
    static char masked[8];
    if (strlen(value) == 0)
        return "(empty)";
    snprintf(masked, sizeof(masked), "***(%d)", (int)strlen(value));
    return masked;
}

void logConfig()
{
    Serial.println("[CONFIG] === Current Configuration ===");

    // Network
    Serial.printf("[CONFIG]   hostname          = %s\n", plateCfg.hostname);
    Serial.printf("[CONFIG]   staticIp          = %s\n", plateCfg.staticIp);
    Serial.printf("[CONFIG]   staticSubnet      = %s\n", plateCfg.staticSubnet);
    Serial.printf("[CONFIG]   staticGateway     = %s\n", plateCfg.staticGateway);
    Serial.printf("[CONFIG]   staticDns         = %s\n", plateCfg.staticDns);

    // NTP & Time
    Serial.printf("[CONFIG]   ntpServer         = %s\n", plateCfg.ntpServer);
    Serial.printf("[CONFIG]   timezone          = %s\n", plateCfg.timezone);

    // Sleep
    Serial.printf("[CONFIG]   sleepMinutes      = %d\n", plateCfg.sleepMinutes);
    Serial.printf("[CONFIG]   quickSleepSec     = %d\n", plateCfg.quickSleepSec);
    Serial.printf("[CONFIG]   alwaysOn          = %s\n", plateCfg.alwaysOn ? "true" : "false");

    // Content
    Serial.printf("[CONFIG]   imageUrl          = %s\n", plateCfg.imageUrl);
    Serial.printf("[CONFIG]   defaultActivity   = %s\n", plateCfg.defaultActivityStr);

    // TRMNL
    Serial.printf("[CONFIG]   trmnlUrl          = %s\n", plateCfg.trmnlUrl);
    Serial.printf("[CONFIG]   trmnlId           = %s\n", plateCfg.trmnlId);
    Serial.printf("[CONFIG]   trmnlToken        = %s\n", maskValue(plateCfg.trmnlToken));
    Serial.printf("[CONFIG]   trmnlEnableLog    = %s\n", plateCfg.trmnlEnableLog ? "true" : "false");
    Serial.printf("[CONFIG]   odListenPort      = %u\n", plateCfg.odListenPort);
    Serial.printf("[CONFIG]   odListenSec       = %u\n", plateCfg.odListenSec);
    Serial.printf("[CONFIG]   odEnableBle       = %s\n", plateCfg.odEnableBle ? "true" : "false");

    // Guest WiFi QR
    Serial.printf("[CONFIG]   qrWifiName        = %s\n", plateCfg.qrWifiName);
    Serial.printf("[CONFIG]   qrWifiPassword    = %s\n", maskValue(plateCfg.qrWifiPassword));

    // MQTT
    Serial.printf("[CONFIG]   mqttHost          = %s\n", plateCfg.mqttHost);
    Serial.printf("[CONFIG]   mqttPort          = %d\n", plateCfg.mqttPort);
    Serial.printf("[CONFIG]   mqttUser          = %s\n", plateCfg.mqttUser);
    Serial.printf("[CONFIG]   mqttPassword      = %s\n", maskValue(plateCfg.mqttPassword));
    Serial.printf("[CONFIG]   mqttNodeId        = %s\n", plateCfg.mqttNodeId);
    Serial.printf("[CONFIG]   mqttDeviceName    = %s\n", plateCfg.mqttDeviceName);
    Serial.printf("[CONFIG]   mqttExpireAfterSec= %u\n", plateCfg.mqttExpireAfterSec);

    // Display & OTA
    Serial.printf("[CONFIG]   displayLastUpdate = %s\n", plateCfg.displayLastUpdateTime ? "true" : "false");
    Serial.printf("[CONFIG]   ditherKernel      = %d\n", plateCfg.ditherKernel);
    Serial.printf("[CONFIG]   enableOta         = %s\n", plateCfg.enableOta ? "true" : "false");

    // Internal
    Serial.printf("[CONFIG]   configured        = %s\n", plateCfg.configured ? "true" : "false");
    Serial.println("[CONFIG] === End Configuration ===");
}

// ---- Config load/save ----

void loadConfig()
{
    char macSfx[5];
    macSuffix(macSfx, sizeof(macSfx));

    // Initialize with compile-time defaults
    strlcpy(plateCfg.hostname, HOSTNAME, sizeof(plateCfg.hostname));
    // Auto-suffix the project default so multiple stock-flashed devices don't
    // collide on hostname / MQTT client_id. A user-overridden HOSTNAME wins.
    if (strcmp(plateCfg.hostname, "homeplate") == 0)
        snprintf(plateCfg.hostname, sizeof(plateCfg.hostname), "homeplate-%s", macSfx);
    strlcpy(plateCfg.staticIp, STATIC_IP, sizeof(plateCfg.staticIp));
    strlcpy(plateCfg.staticSubnet, STATIC_SUBNET, sizeof(plateCfg.staticSubnet));
    strlcpy(plateCfg.staticGateway, STATIC_GATEWAY, sizeof(plateCfg.staticGateway));
    strlcpy(plateCfg.staticDns, STATIC_DNS, sizeof(plateCfg.staticDns));
    strlcpy(plateCfg.ntpServer, NTP_SERVER, sizeof(plateCfg.ntpServer));
    strlcpy(plateCfg.timezone, TIMEZONE, sizeof(plateCfg.timezone));
    plateCfg.sleepMinutes = TIME_TO_SLEEP_MIN;
    plateCfg.quickSleepSec = TIME_TO_QUICK_SLEEP_SEC;
    plateCfg.alwaysOn = ALWAYS_ON;
    strlcpy(plateCfg.imageUrl, IMAGE_URL, sizeof(plateCfg.imageUrl));
    strlcpy(plateCfg.defaultActivityStr, DEFAULT_ACTIVITY_STR, sizeof(plateCfg.defaultActivityStr));
    strlcpy(plateCfg.trmnlUrl, TRMNL_URL, sizeof(plateCfg.trmnlUrl));
    strlcpy(plateCfg.trmnlId, TRMNL_ID, sizeof(plateCfg.trmnlId));
    strlcpy(plateCfg.trmnlToken, TRMNL_TOKEN, sizeof(plateCfg.trmnlToken));
    plateCfg.trmnlEnableLog = TRMNL_ENABLE_LOG_DEFAULT;
    plateCfg.odListenPort = OD_LISTEN_PORT;
    plateCfg.odListenSec = OD_LISTEN_SEC;
    plateCfg.odEnableBle = OD_ENABLE_BLE;
    strlcpy(plateCfg.qrWifiName, QR_WIFI_NAME, sizeof(plateCfg.qrWifiName));
    strlcpy(plateCfg.qrWifiPassword, QR_WIFI_PASSWORD, sizeof(plateCfg.qrWifiPassword));
    strlcpy(plateCfg.mqttHost, MQTT_HOST, sizeof(plateCfg.mqttHost));
    plateCfg.mqttPort = MQTT_PORT;
    strlcpy(plateCfg.mqttUser, MQTT_USER, sizeof(plateCfg.mqttUser));
    strlcpy(plateCfg.mqttPassword, MQTT_PASSWORD, sizeof(plateCfg.mqttPassword));
    // mqttNodeId is locked to the MAC — never loaded from NVS, never user-editable.
    // This makes HA entity_ids stable across hostname/devicename renames.
    snprintf(plateCfg.mqttNodeId, sizeof(plateCfg.mqttNodeId), "homeplate_%s", macSfx);
    strlcpy(plateCfg.mqttDeviceName, MQTT_DEVICE_NAME, sizeof(plateCfg.mqttDeviceName));
    plateCfg.mqttExpireAfterSec = MQTT_EXPIRE_AFTER_SEC;
    plateCfg.displayLastUpdateTime = DISPLAY_LAST_UPDATE_TIME;
    plateCfg.ditherKernel = DITHER_KERNEL;
    plateCfg.enableOta = ENABLE_OTA;

    // Load from NVS (overrides compile-time defaults)
    preferences.begin(NVS_NAMESPACE, true); // read-only

    loadString("hostname", plateCfg.hostname, sizeof(plateCfg.hostname), plateCfg.hostname);
    loadString("static_ip", plateCfg.staticIp, sizeof(plateCfg.staticIp), plateCfg.staticIp);
    loadString("static_sub", plateCfg.staticSubnet, sizeof(plateCfg.staticSubnet), plateCfg.staticSubnet);
    loadString("static_gw", plateCfg.staticGateway, sizeof(plateCfg.staticGateway), plateCfg.staticGateway);
    loadString("static_dns", plateCfg.staticDns, sizeof(plateCfg.staticDns), plateCfg.staticDns);
    loadString("ntp_server", plateCfg.ntpServer, sizeof(plateCfg.ntpServer), plateCfg.ntpServer);
    loadString("timezone", plateCfg.timezone, sizeof(plateCfg.timezone), plateCfg.timezone);
    plateCfg.sleepMinutes = preferences.getUShort("sleep_min", plateCfg.sleepMinutes);
    plateCfg.alwaysOn = preferences.getBool("always_on", plateCfg.alwaysOn);
    plateCfg.quickSleepSec = preferences.getUShort("quick_sleep", plateCfg.quickSleepSec);
    loadString("image_url", plateCfg.imageUrl, sizeof(plateCfg.imageUrl), plateCfg.imageUrl);
    loadString("def_activity", plateCfg.defaultActivityStr, sizeof(plateCfg.defaultActivityStr), plateCfg.defaultActivityStr);
    loadString("trmnl_url", plateCfg.trmnlUrl, sizeof(plateCfg.trmnlUrl), plateCfg.trmnlUrl);
    loadString("trmnl_id", plateCfg.trmnlId, sizeof(plateCfg.trmnlId), plateCfg.trmnlId);
    loadString("trmnl_token", plateCfg.trmnlToken, sizeof(plateCfg.trmnlToken), plateCfg.trmnlToken);
    plateCfg.trmnlEnableLog = preferences.getBool("trmnl_log", plateCfg.trmnlEnableLog);
    plateCfg.odListenPort = preferences.getUShort("od_port", plateCfg.odListenPort);
    plateCfg.odListenSec = preferences.getUShort("od_listen_s", plateCfg.odListenSec);
    plateCfg.odEnableBle = preferences.getBool("od_ble", plateCfg.odEnableBle);
    loadString("qr_name", plateCfg.qrWifiName, sizeof(plateCfg.qrWifiName), plateCfg.qrWifiName);
    loadString("qr_pass", plateCfg.qrWifiPassword, sizeof(plateCfg.qrWifiPassword), plateCfg.qrWifiPassword);
    loadString("mqtt_host", plateCfg.mqttHost, sizeof(plateCfg.mqttHost), plateCfg.mqttHost);
    plateCfg.mqttPort = preferences.getUShort("mqtt_port", plateCfg.mqttPort);
    loadString("mqtt_user", plateCfg.mqttUser, sizeof(plateCfg.mqttUser), plateCfg.mqttUser);
    loadString("mqtt_pass", plateCfg.mqttPassword, sizeof(plateCfg.mqttPassword), plateCfg.mqttPassword);
    loadString("mqtt_devname", plateCfg.mqttDeviceName, sizeof(plateCfg.mqttDeviceName), plateCfg.mqttDeviceName);
    plateCfg.mqttExpireAfterSec = preferences.getUInt("mqtt_expire", plateCfg.mqttExpireAfterSec);
    plateCfg.displayLastUpdateTime = preferences.getBool("disp_time", plateCfg.displayLastUpdateTime);
    plateCfg.ditherKernel = preferences.getUChar("dither_kern", plateCfg.ditherKernel);
    plateCfg.enableOta = preferences.getBool("enable_ota", plateCfg.enableOta);

    plateCfg.configured = preferences.getBool("configured", false);

    preferences.end();

    // Compute derived defaults
    if (strlen(plateCfg.mqttDeviceName) == 0)
    {
        strlcpy(plateCfg.mqttDeviceName, plateCfg.hostname, sizeof(plateCfg.mqttDeviceName));
    }
    if (plateCfg.sleepMinutes < 1)
    {
        plateCfg.sleepMinutes = 1;
    }
    if (plateCfg.mqttPort == 0)
    {
        plateCfg.mqttPort = 1883;
    }

    // Apply timezone
    applyTimezone();

    Serial.printf("[CONFIG] Loaded config: hostname=%s, tz=%s, sleep=%dmin\n",
                  plateCfg.hostname, plateCfg.timezone, plateCfg.sleepMinutes);

    if (!sleepBoot)
    {
        Serial.println("[CONFIG] Fresh boot detected, logging full config:");
        logConfig();
    }
}

void saveConfig()
{
    Serial.println("[CONFIG] Saving config to NVS:");
    logConfig();

    preferences.begin(NVS_NAMESPACE, false); // read-write

    saveString("hostname", plateCfg.hostname);
    saveString("static_ip", plateCfg.staticIp);
    saveString("static_sub", plateCfg.staticSubnet);
    saveString("static_gw", plateCfg.staticGateway);
    saveString("static_dns", plateCfg.staticDns);
    saveString("ntp_server", plateCfg.ntpServer);
    saveString("timezone", plateCfg.timezone);
    preferences.putUShort("sleep_min", plateCfg.sleepMinutes);
    preferences.putBool("always_on", plateCfg.alwaysOn);
    preferences.putUShort("quick_sleep", plateCfg.quickSleepSec);
    saveString("image_url", plateCfg.imageUrl);
    saveString("def_activity", plateCfg.defaultActivityStr);
    saveString("trmnl_url", plateCfg.trmnlUrl);
    saveString("trmnl_id", plateCfg.trmnlId);
    saveString("trmnl_token", plateCfg.trmnlToken);
    preferences.putBool("trmnl_log", plateCfg.trmnlEnableLog);
    preferences.putUShort("od_port", plateCfg.odListenPort);
    preferences.putUShort("od_listen_s", plateCfg.odListenSec);
    preferences.putBool("od_ble", plateCfg.odEnableBle);
    saveString("qr_name", plateCfg.qrWifiName);
    saveString("qr_pass", plateCfg.qrWifiPassword);
    saveString("mqtt_host", plateCfg.mqttHost);
    preferences.putUShort("mqtt_port", plateCfg.mqttPort);
    saveString("mqtt_user", plateCfg.mqttUser);
    saveString("mqtt_pass", plateCfg.mqttPassword);
    saveString("mqtt_devname", plateCfg.mqttDeviceName);
    preferences.putUInt("mqtt_expire", plateCfg.mqttExpireAfterSec);
    preferences.putBool("disp_time", plateCfg.displayLastUpdateTime);
    preferences.putUChar("dither_kern", plateCfg.ditherKernel);
    preferences.putBool("enable_ota", plateCfg.enableOta);
    preferences.putBool("configured", true);

    preferences.end();
    Serial.println("[CONFIG] Config saved to NVS");
}

uint32_t getMqttExpireAfterSec()
{
    if (plateCfg.mqttExpireAfterSec > 0)
        return plateCfg.mqttExpireAfterSec;
    return plateCfg.sleepMinutes * 60 * 2;
}

uint16_t getNtpSyncInterval()
{
    if (plateCfg.sleepMinutes <= 0)
        return 1;
    return (24 * 60) / plateCfg.sleepMinutes;
}

bool isConfigured()
{
    return plateCfg.configured;
}

void applyTimezone()
{
    setenv("TZ", plateCfg.timezone, 1);
    tzset();
}

void setForcePortalFlag(bool v)
{
    preferences.begin(NVS_NAMESPACE, false);
    preferences.putBool("force_portal", v);
    preferences.end();
}

bool consumeForcePortalFlag()
{
    preferences.begin(NVS_NAMESPACE, false);
    bool v = preferences.getBool("force_portal", false);
    if (v) {
        preferences.remove("force_portal");
    }
    preferences.end();
    return v;
}

// Set just before the config portal reboots the device (see startWiFiManager).
// The next boot consumes this to distinguish a portal save from any other cold
// boot (reflash, reset, power cycle), so only a portal save clears stale
// retained MQTT /set commands. Uses NVS rather than RTC memory because RTC
// persistence across ESP.restart()/reflash is chip- and reset-type-dependent,
// whereas NVS survival is unambiguous.
void setPortalSavedFlag(bool v)
{
    preferences.begin(NVS_NAMESPACE, false);
    preferences.putBool("portal_saved", v);
    preferences.end();
}

bool consumePortalSavedFlag()
{
    preferences.begin(NVS_NAMESPACE, false);
    bool v = preferences.getBool("portal_saved", false);
    if (v) {
        preferences.remove("portal_saved");
    }
    preferences.end();
    return v;
}

// ---- WiFiManager ----

bool startWiFiManager(bool forcePortal)
{
    // Apply mode + hostname + static IP before WiFiManager runs, so the
    // initial DHCP exchange uses our hostname rather than the default
    // `esp32-<MAC>`. In AP/portal mode WiFiManager overrides this; the
    // settings only take effect on the STA connect path.
    configureWiFi();

    // Deep sleep wake: try the AP that worked last time before paying for a
    // full scan. Never when the portal was asked for.
    if (!forcePortal && wifiFastConnect())
        return true;
    // Full connect: no BSSID lock, all-channel scan, strongest AP.
    wifiPrepareFullConnect();

    WiFiManager wm;

    // One long attempt rather than several short ones: WiFiManager re-issues
    // WiFi.begin() per retry without disconnecting first, which arduino-esp32
    // 3.x rejects with ESP_ERR_WIFI_STATE while a connect is still in flight.
    // Retries beyond the first only log confusing errors and burn the timeout;
    // the core's own auto-reconnect keeps trying for the whole window anyway.
    wm.setConnectRetries(1);
    wm.setConnectTimeout(60);
    wm.setConfigPortalTimeout(15 * 60); // 15 minutes

    // Menu layout: include "custom" so setCustomMenuHTML content appears
    // Omit "param" so config fields stay on the wifi page (combined view)
    std::vector<const char *> menu = {"wifi", "info", "custom", "sep", "update", "exit"};
    wm.setMenu(menu);

    // Custom menu: message/qr page links, GitHub link and version
    char menuHtml[512];
    snprintf(menuHtml, sizeof(menuHtml),
        "<form action='/message' method='get'><button>Display Message</button></form><br/>"
        "<form action='/showqr' method='get'><button>Show WiFi QR</button></form><br/>"
        "<form action='/showinfo' method='get'><button>Show Info Screen</button></form><br/>"
        "<div style='text-align:center'>"
        "<a href='https://github.com/lanrat/homeplate' target='_blank' style='color:#1fa3ec'>HomePlate on GitHub</a>"
        "<br/><small>Version: %s | %s (%s)</small>"
        "</div>", VERSION, DEVICE_MODEL, CONFIG_IDF_TARGET);
    wm.setCustomMenuHTML(menuHtml);

    // Show config screen when AP starts
    wm.setAPCallback([](WiFiManager *myWm)
                     { displayConfigModeScreen(myWm->getConfigPortalSSID().c_str()); });

    // Add message display page after web server starts
    wm.setWebServerCallback([&wm]()
    {
        wm.server->on("/message", HTTP_GET, [&wm]()
        {
            String page = FPSTR(HTTP_HEAD_START);
            page.replace("{v}", "HomePlate Message");
            page += FPSTR(HTTP_STYLE);
            page += "<style>textarea{width:100%;height:100px;padding:5px;font-size:1em;margin:5px 0;box-sizing:border-box;border-radius:.3rem}</style>";
            page += FPSTR(HTTP_HEAD_END);
            page += "<h2>Display Message</h2>"
                "<form action='/message' method='POST'>"
                "<label for='msg'>Message to display:</label><br/><br/>"
                "<textarea name='msg' id='msg' maxlength='2047' placeholder='Enter a message...'></textarea><br/>"
                "<br/><button type='submit'>Display Message</button>"
                "</form>";
            page += FPSTR(HTTP_BACKBTN);
            page += FPSTR(HTTP_END);
            wm.server->send(200, "text/html", page);
        });

        wm.server->on("/showqr", HTTP_GET, [&wm]()
        {
            Serial.println("[CONFIG] Showing WiFi QR on display");
            displayWiFiQR();

            String page = FPSTR(HTTP_HEAD_START);
            page.replace("{v}", "HomePlate WiFi QR");
            page += FPSTR(HTTP_STYLE);
            page += FPSTR(HTTP_HEAD_END);
            page += "<div class='msg S'>WiFi QR code sent to display</div>";
            page += FPSTR(HTTP_BACKBTN);
            page += FPSTR(HTTP_END);
            wm.server->send(200, "text/html", page);
        });

        wm.server->on("/showinfo", HTTP_GET, [&wm]()
        {
            Serial.println("[CONFIG] Showing info screen on display");
            displayInfoScreen();

            String page = FPSTR(HTTP_HEAD_START);
            page.replace("{v}", "HomePlate Info");
            page += FPSTR(HTTP_STYLE);
            page += FPSTR(HTTP_HEAD_END);
            page += "<div class='msg S'>Info screen sent to display</div>";
            page += FPSTR(HTTP_BACKBTN);
            page += FPSTR(HTTP_END);
            wm.server->send(200, "text/html", page);
        });

        wm.server->on("/message", HTTP_POST, [&wm]()
        {
            if (wm.server->hasArg("msg") && wm.server->arg("msg").length() > 0)
            {
                String msg = wm.server->arg("msg");
                Serial.printf("[CONFIG] Display message: %s\n", msg.c_str());
                setMessage(msg.c_str());
                displayMessage(NULL);

                String page = FPSTR(HTTP_HEAD_START);
                page.replace("{v}", "HomePlate Message");
                page += FPSTR(HTTP_STYLE);
                page += FPSTR(HTTP_HEAD_END);
                page += "<div class='msg S'>Message sent to display</div>";
                page += "<form action='/message' method='get'><button>Send Another</button></form><br/>";
                page += FPSTR(HTTP_BACKBTN);
                page += FPSTR(HTTP_END);
                wm.server->send(200, "text/html", page);
            }
            else
            {
                wm.server->sendHeader("Location", "/message", true);
                wm.server->send(302, "text/plain", "");
            }
        });
    });

    // ---- Create custom parameters ----

    // Section: Network
    WiFiManagerParameter h_net("<hr><h3>Network</h3>");
    const char *ipPattern = "pattern='((25[0-5]|(2[0-4]|1\\d|[1-9]?)\\d)\\.){3}(25[0-5]|(2[0-4]|1\\d|[1-9]?)\\d)'";
    WiFiManagerParameter p_hostname("hostname", "Hostname", plateCfg.hostname, sizeof(plateCfg.hostname) - 1, "pattern='[a-zA-Z0-9]([a-zA-Z0-9\\-]*[a-zA-Z0-9])?'");
    WiFiManagerParameter p_sip("static_ip", "Static IP (blank=DHCP)", plateCfg.staticIp, sizeof(plateCfg.staticIp) - 1, ipPattern);
    WiFiManagerParameter p_ssub("static_sub", "Static Subnet", plateCfg.staticSubnet, sizeof(plateCfg.staticSubnet) - 1, ipPattern);
    WiFiManagerParameter p_sgw("static_gw", "Static Gateway", plateCfg.staticGateway, sizeof(plateCfg.staticGateway) - 1, ipPattern);
    WiFiManagerParameter p_sdns("static_dns", "Static DNS", plateCfg.staticDns, sizeof(plateCfg.staticDns) - 1, ipPattern);

    // Section: Time
    WiFiManagerParameter h_time("<hr><h3>Time</h3>");
    WiFiManagerParameter p_ntp("ntp_server", "NTP Server", plateCfg.ntpServer, sizeof(plateCfg.ntpServer) - 1);
    WiFiManagerParameter p_tz("timezone", "Timezone (<a href='https://github.com/nayarsystems/posix_tz_db/blob/master/zones.csv' target='_blank'>POSIX TZ list</a>)", plateCfg.timezone, sizeof(plateCfg.timezone) - 1);

    // Section: Sleep
    WiFiManagerParameter h_sleep("<hr><h3>Sleep</h3>");
    char sleepMinStr[8];
    snprintf(sleepMinStr, sizeof(sleepMinStr), "%d", plateCfg.sleepMinutes);
    WiFiManagerParameter p_sleep("sleep_min", "Sleep Minutes", sleepMinStr, 7, "type=\"number\" min=\"1\" max=\"1440\"");
    char quickSleepStr[8];
    snprintf(quickSleepStr, sizeof(quickSleepStr), "%d", plateCfg.quickSleepSec);
    WiFiManagerParameter p_qsleep("quick_sleep", "Quick Sleep Seconds", quickSleepStr, 7, "type=\"number\" min=\"0\" max=\"86400\"");
    WiFiManagerParameter p_alwayson("always_on", "Always On (never sleep)", "T", 2, plateCfg.alwaysOn ? "type=\"checkbox\" style=\"margin-top:0.5em\" checked" : "type=\"checkbox\" style=\"margin-top:0.5em\"", WFM_LABEL_AFTER);
    WiFiManagerParameter h_alwayson_note("<p style='font-size:0.8em;margin-top:0'>Stays connected so Home Assistant commands apply immediately, refreshing every Sleep Minutes. <b>Requires external power</b> &mdash; this will drain a battery in well under a day.</p>");

    // Section: Content
    WiFiManagerParameter h_content("<hr><h3>Content</h3>");
    WiFiManagerParameter p_imgurl("image_url", "Image URL", plateCfg.imageUrl, sizeof(plateCfg.imageUrl) - 1);

    // Activity dropdown (custom HTML injection since WiFiManager only supports <input> natively)
    char activityHtml[512];
    snprintf(activityHtml, sizeof(activityHtml),
        "<br/><label for='def_activity'>Default Activity</label>"
        "<select name='def_activity' id='def_activity' class='button'>"
        "<option value='HomeAssistant'%s>HomeAssistant</option>"
        "<option value='Trmnl'%s>Trmnl</option>"
        "<option value='OpenDisplay'%s>OpenDisplay</option>"
        "<option value='Info'%s>Info</option>"
        "<option value='GuestWifi'%s>GuestWifi</option>"
        "</select>",
        strcmp(plateCfg.defaultActivityStr, "HomeAssistant") == 0 ? " selected" : "",
        strcmp(plateCfg.defaultActivityStr, "Trmnl") == 0 ? " selected" : "",
        strcmp(plateCfg.defaultActivityStr, "OpenDisplay") == 0 ? " selected" : "",
        strcmp(plateCfg.defaultActivityStr, "Info") == 0 ? " selected" : "",
        strcmp(plateCfg.defaultActivityStr, "GuestWifi") == 0 ? " selected" : ""
    );
    WiFiManagerParameter p_activity(activityHtml);

    // Section: TRMNL
    WiFiManagerParameter h_trmnl("<hr><h3>TRMNL</h3>");
    WiFiManagerParameter p_turl("trmnl_url", "TRMNL URL", plateCfg.trmnlUrl, sizeof(plateCfg.trmnlUrl) - 1);
    WiFiManagerParameter p_tid("trmnl_id", "TRMNL ID", plateCfg.trmnlId, sizeof(plateCfg.trmnlId) - 1);
    WiFiManagerParameter p_ttoken("trmnl_token", "TRMNL Token", plateCfg.trmnlToken, sizeof(plateCfg.trmnlToken) - 1);
    WiFiManagerParameter p_tlog("trmnl_log", "TRMNL Logging", "T", 2, plateCfg.trmnlEnableLog ? "type=\"checkbox\" style=\"margin-top:0.5em\" checked" : "type=\"checkbox\" style=\"margin-top:0.5em\"", WFM_LABEL_AFTER);

    // Section: OpenDisplay
    WiFiManagerParameter h_od("<hr><h3>OpenDisplay</h3>");
    char odPortStr[8];
    snprintf(odPortStr, sizeof(odPortStr), "%u", plateCfg.odListenPort);
    WiFiManagerParameter p_odport("od_port", "OpenDisplay Port", odPortStr, 7, "type=\"number\" min=\"1\" max=\"65535\"");
    char odListenStr[8];
    snprintf(odListenStr, sizeof(odListenStr), "%u", plateCfg.odListenSec);
    WiFiManagerParameter p_odlisten("od_listen_s", "OpenDisplay Listen Seconds", odListenStr, 7, "type=\"number\" min=\"1\" max=\"3600\"");
    WiFiManagerParameter p_odble("od_ble", "Enable BLE Transport", "T", 2, plateCfg.odEnableBle ? "type=\"checkbox\" style=\"margin-top:0.5em\" checked" : "type=\"checkbox\" style=\"margin-top:0.5em\"", WFM_LABEL_AFTER);

    // Section: QR WiFi
    WiFiManagerParameter h_qr("<hr><h3>Guest WiFi QR Code</h3>");
    WiFiManagerParameter p_qrname("qr_name", "QR WiFi SSID", plateCfg.qrWifiName, sizeof(plateCfg.qrWifiName) - 1);
    WiFiManagerParameter p_qrpass("qr_pass", "QR WiFi Password", plateCfg.qrWifiPassword, sizeof(plateCfg.qrWifiPassword) - 1);

    // Section: MQTT
    WiFiManagerParameter h_mqtt("<hr><h3>MQTT</h3>");
    WiFiManagerParameter p_mqhost("mqtt_host", "MQTT Host (blank=disabled)", plateCfg.mqttHost, sizeof(plateCfg.mqttHost) - 1);
    char mqttPortStr[8];
    snprintf(mqttPortStr, sizeof(mqttPortStr), "%d", plateCfg.mqttPort);
    WiFiManagerParameter p_mqport("mqtt_port", "MQTT Port", mqttPortStr, 7, "type=\"number\" min=\"1\" max=\"65535\"");
    WiFiManagerParameter p_mquser("mqtt_user", "MQTT User", plateCfg.mqttUser, sizeof(plateCfg.mqttUser) - 1);
    WiFiManagerParameter p_mqpass("mqtt_pass", "MQTT Password", plateCfg.mqttPassword, sizeof(plateCfg.mqttPassword) - 1);
    WiFiManagerParameter p_mqdn("mqtt_devname", "MQTT Device Name (blank=hostname)", plateCfg.mqttDeviceName, sizeof(plateCfg.mqttDeviceName) - 1);
    char mqttExpStr[12];
    snprintf(mqttExpStr, sizeof(mqttExpStr), "%u", plateCfg.mqttExpireAfterSec);
    WiFiManagerParameter p_mqexp("mqtt_expire", "MQTT Expire After Sec (0=auto)", mqttExpStr, 11, "type=\"number\" min=\"0\"");

    // Section: Display & OTA
    WiFiManagerParameter h_disp("<hr><h3>Display &amp; OTA</h3>");
    WiFiManagerParameter p_dtime("disp_time", "Show Update Time", "T", 2, plateCfg.displayLastUpdateTime ? "type=\"checkbox\" style=\"margin-top:0.5em\" checked" : "type=\"checkbox\" style=\"margin-top:0.5em\"", WFM_LABEL_AFTER);

    // Dither kernel dropdown. ditherKernel == 0 means no dithering;
    // values 1..DITHER_KERNEL_COUNT map to Image::DitherKernel + 1. Both the
    // labels and the "off" entry come from ditherKernelName(), so adding or
    // renaming a kernel only requires updating DITHER_KERNEL_NAMES.
    char ditherKernelHtml[768];
    char *dp = ditherKernelHtml;
    size_t dremaining = sizeof(ditherKernelHtml);
    auto advance = [&](int n) {
        if (n < 0 || (size_t)n >= dremaining) {
            // truncate at the boundary; subsequent snprintfs become no-ops with dremaining==1
            dp += dremaining ? dremaining - 1 : 0;
            dremaining = dremaining ? 1 : 0;
        } else {
            dp += n;
            dremaining -= n;
        }
    };
    int dn = snprintf(dp, dremaining,
        "<br/><label for='dither_kern'>Dither Kernel</label>"
        "<select name='dither_kern' id='dither_kern' class='button'>");
    advance(dn);
    for (uint8_t i = 0; i <= DITHER_KERNEL_COUNT; i++)
    {
        dn = snprintf(dp, dremaining,
            "<option value='%u'%s>%s</option>",
            i,
            plateCfg.ditherKernel == i ? " selected" : "",
            ditherKernelName(i));
        advance(dn);
    }
    snprintf(dp, dremaining, "</select>");
    WiFiManagerParameter p_dkern(ditherKernelHtml);

    WiFiManagerParameter p_ota("enable_ota", "Enable OTA", "T", 2, plateCfg.enableOta ? "type=\"checkbox\" style=\"margin-top:0.5em\" checked" : "type=\"checkbox\" style=\"margin-top:0.5em\"", WFM_LABEL_AFTER);

    // ---- Add all parameters ----
    wm.addParameter(&h_net);
    wm.addParameter(&p_hostname);
    wm.addParameter(&p_sip);
    wm.addParameter(&p_ssub);
    wm.addParameter(&p_sgw);
    wm.addParameter(&p_sdns);

    wm.addParameter(&h_time);
    wm.addParameter(&p_ntp);
    wm.addParameter(&p_tz);

    wm.addParameter(&h_sleep);
    wm.addParameter(&p_sleep);
    wm.addParameter(&p_qsleep);
    wm.addParameter(&p_alwayson);
    wm.addParameter(&h_alwayson_note);

    wm.addParameter(&h_content);
    wm.addParameter(&p_imgurl);
    wm.addParameter(&p_activity);

    wm.addParameter(&h_trmnl);
    wm.addParameter(&p_turl);
    wm.addParameter(&p_tid);
    wm.addParameter(&p_ttoken);
    wm.addParameter(&p_tlog);

    wm.addParameter(&h_od);
    wm.addParameter(&p_odport);
    wm.addParameter(&p_odlisten);
    wm.addParameter(&p_odble);

    wm.addParameter(&h_qr);
    wm.addParameter(&p_qrname);
    wm.addParameter(&p_qrpass);

    wm.addParameter(&h_mqtt);
    wm.addParameter(&p_mqhost);
    wm.addParameter(&p_mqport);
    wm.addParameter(&p_mquser);
    wm.addParameter(&p_mqpass);
    wm.addParameter(&p_mqdn);
    wm.addParameter(&p_mqexp);

    wm.addParameter(&h_disp);
    wm.addParameter(&p_dtime);
    wm.addParameter(&p_dkern);
    wm.addParameter(&p_ota);

    // Log what the portal's scan knows about the SSID the user picked, before
    // the connect is attempted. This callback runs while WiFiManager's own scan
    // results are still cached, so it needs no extra scan, and it gives a
    // failure afterwards something to be interpreted against: signal, channel,
    // security, and whether several APs share the SSID.
    wm.setPreSaveConfigCallback([&wm]()
                                { logScanResultsForSSID(wm.server->arg("s").c_str(), false); });

    // ---- Save callback ----
    bool configSaved = false;
    wm.setSaveParamsCallback([&]()
                             {
        configSaved = true;
        strlcpy(plateCfg.hostname, p_hostname.getValue(), sizeof(plateCfg.hostname));
        strlcpy(plateCfg.staticIp, p_sip.getValue(), sizeof(plateCfg.staticIp));
        strlcpy(plateCfg.staticSubnet, p_ssub.getValue(), sizeof(plateCfg.staticSubnet));
        strlcpy(plateCfg.staticGateway, p_sgw.getValue(), sizeof(plateCfg.staticGateway));
        strlcpy(plateCfg.staticDns, p_sdns.getValue(), sizeof(plateCfg.staticDns));
        strlcpy(plateCfg.ntpServer, p_ntp.getValue(), sizeof(plateCfg.ntpServer));
        strlcpy(plateCfg.timezone, p_tz.getValue(), sizeof(plateCfg.timezone));

        int sm = atoi(p_sleep.getValue());
        plateCfg.sleepMinutes = (sm > 0) ? sm : 1;
        plateCfg.quickSleepSec = atoi(p_qsleep.getValue());
        plateCfg.alwaysOn = (strncmp(p_alwayson.getValue(), "T", 1) == 0);

        strlcpy(plateCfg.imageUrl, p_imgurl.getValue(), sizeof(plateCfg.imageUrl));
        strlcpy(plateCfg.defaultActivityStr, wm.server->arg("def_activity").c_str(), sizeof(plateCfg.defaultActivityStr));
        strlcpy(plateCfg.trmnlUrl, p_turl.getValue(), sizeof(plateCfg.trmnlUrl));
        strlcpy(plateCfg.trmnlId, p_tid.getValue(), sizeof(plateCfg.trmnlId));
        strlcpy(plateCfg.trmnlToken, p_ttoken.getValue(), sizeof(plateCfg.trmnlToken));
        plateCfg.trmnlEnableLog = (strncmp(p_tlog.getValue(), "T", 1) == 0);
        {
            int op = atoi(p_odport.getValue());
            plateCfg.odListenPort = (op > 0 && op <= 65535) ? (uint16_t)op : OD_LISTEN_PORT;
            int ol = atoi(p_odlisten.getValue());
            plateCfg.odListenSec = (ol > 0 && ol <= 3600) ? (uint16_t)ol : OD_LISTEN_SEC;
            plateCfg.odEnableBle = (strncmp(p_odble.getValue(), "T", 1) == 0);
        }
        strlcpy(plateCfg.qrWifiName, p_qrname.getValue(), sizeof(plateCfg.qrWifiName));
        strlcpy(plateCfg.qrWifiPassword, p_qrpass.getValue(), sizeof(plateCfg.qrWifiPassword));
        strlcpy(plateCfg.mqttHost, p_mqhost.getValue(), sizeof(plateCfg.mqttHost));
        int mp = atoi(p_mqport.getValue());
        plateCfg.mqttPort = (mp > 0) ? mp : 1883;
        strlcpy(plateCfg.mqttUser, p_mquser.getValue(), sizeof(plateCfg.mqttUser));
        strlcpy(plateCfg.mqttPassword, p_mqpass.getValue(), sizeof(plateCfg.mqttPassword));
        strlcpy(plateCfg.mqttDeviceName, p_mqdn.getValue(), sizeof(plateCfg.mqttDeviceName));
        plateCfg.mqttExpireAfterSec = atoi(p_mqexp.getValue());
        plateCfg.displayLastUpdateTime = (strncmp(p_dtime.getValue(), "T", 1) == 0);
        int dk = atoi(wm.server->arg("dither_kern").c_str());
        plateCfg.ditherKernel = (dk >= 0 && dk <= DITHER_KERNEL_COUNT) ? (uint8_t)dk : 0;
        plateCfg.enableOta = (strncmp(p_ota.getValue(), "T", 1) == 0);

        // Compute derived
        if (strlen(plateCfg.mqttDeviceName) == 0)
            strlcpy(plateCfg.mqttDeviceName, plateCfg.hostname, sizeof(plateCfg.mqttDeviceName));

        // Apply timezone
        applyTimezone();

        saveConfig();
        Serial.println("[CONFIG] Configuration saved via WiFiManager"); });

    // ---- Try to connect ----
    bool connected;
    if (forcePortal)
    {
        Serial.println("[CONFIG] Forcing config portal...");
        connected = wm.startConfigPortal("HomePlate-Setup");
    }
    else
    {
        Serial.println("[CONFIG] Starting WiFiManager...");
        connected = wm.autoConnect("HomePlate-Setup");
    }

    if (connected)
    {
        Serial.printf("[CONFIG] WiFi connected via WiFiManager, SSID: %s\n", WiFi.SSID().c_str());
        wifiRememberAP();
    }
    else
    {
        Serial.println("[CONFIG] WiFiManager timeout - no connection");
        // Nothing connected: show what a scan sees for the configured SSID so
        // the serial log identifies the cause (out of range, weak signal,
        // security we refuse, or several APs sharing the SSID).
        logScanResultsForSSID(WiFi.SSID().c_str(), true);
    }
    Serial.printf("[CONFIG] WiFi saved: %s\n", wm.getWiFiIsSaved() ? "yes" : "no");

    // Reboot if config was saved so settings take effect cleanly.
    // This must happen after WiFiManager returns, not in the save callback,
    // because WiFiManager persists WiFi credentials after the callback runs.
    if (configSaved)
    {
        // Mark this as a portal-save reboot so the next boot clears any stale
        // retained MQTT /set commands (which would otherwise revert the values
        // just saved here). Other cold boots leave retained commands intact so
        // pending HA changes still apply on the next wake.
        setPortalSavedFlag(true);
        Serial.println("[CONFIG] Rebooting to apply new settings...");
        vTaskDelay(500 / portTICK_PERIOD_MS); // let serial flush
        ESP.restart();
    }

    return connected;
}

// ---- Config mode display ----

void displayConfigModeScreen(const char *apSsid)
{
    Serial.printf("[CONFIG] Config portal started, AP SSID: %s\n", apSsid);

    // Generate QR code for the open AP WiFi network
    char qrBuf[256];
    snprintf(qrBuf, sizeof(qrBuf), "WIFI:S:%s;T:nopass;;", apSsid);

    static uint8_t version = 5;
    QRCode qrcode;
    uint8_t qrcodeData[qrcode_getBufferSize(version)];
    qrcode_initText(&qrcode, qrcodeData, version, ECC_MEDIUM, qrBuf);
    uint32_t qrSize = max(scaleY(12), 6);
    uint32_t qrPadRight = scaleX(100);
    uint32_t qrTextGap = scaleX(50);

    uint32_t qrY = (HP_HEIGHT - (qrcode.size * qrSize)) / 2;
    uint32_t qrX = HP_WIDTH - (qrcode.size * qrSize) - qrPadRight;

    i2cStart();
    displayStart();
#ifdef INKPLATE_HAS_DISPLAY_MODES
    display.selectDisplayMode(INKPLATE_1BIT);
#endif
    display.setTextColor(HP_FG, HP_BG);
    display.clearDisplay();

    // Title
    display.setFont(&FONT_TITLE);
    display.setTextSize(1);
    centerTextX("HomePlate Setup", 0, HP_WIDTH, scaleY(100), false);

    // Instructions
    display.setFont(&FONT_HEADING);
    centerTextX("Connect to WiFi network:", 0, qrX - qrTextGap, scaleY(250), false);

    // AP SSID
    display.setFont(&FONT_HEADING);
    centerTextX(apSsid, 0, qrX - qrTextGap, scaleY(350), false);

    // Additional instructions
    display.setFont(&FONT_BODY);
    centerTextX("Then open the configuration page", 0, qrX - qrTextGap, scaleY(450), false);
    centerTextX("to set up your HomePlate.", 0, qrX - qrTextGap, scaleY(480), false);
    centerTextX("Will sleep after 15 minutes", 0, qrX - qrTextGap, scaleY(540), false);
    centerTextX("if not configured.", 0, qrX - qrTextGap, scaleY(570), false);

    displayEnd();

    // Render QR code (renderQR takes/releases displayStart)
    renderQR(qrcode, qrX, qrY, qrSize);

    // Push to display (i2c already held from above)
    displayStart();
    displayRefresh();
    displayEnd();
    i2cEnd();
}

void displayUnconfiguredScreen()
{
    i2cStart();
    displayStart();
#ifdef INKPLATE_HAS_DISPLAY_MODES
    display.selectDisplayMode(INKPLATE_1BIT);
#endif
    display.setTextColor(HP_FG, HP_BG);
    display.clearDisplay();

    display.setFont(&FONT_TITLE);
    display.setTextSize(1);
    centerTextX("HomePlate", 0, HP_WIDTH, scaleY(300), false);

    display.setFont(&FONT_HEADING);
    centerTextX("Unconfigured - Sleeping", 0, HP_WIDTH, scaleY(420), false);

    display.setFont(&FONT_BODY);
    centerTextX("Will retry on next wake cycle.", 0, HP_WIDTH, scaleY(500), false);

    displayRefresh();
    displayEnd();
    i2cEnd();
}
