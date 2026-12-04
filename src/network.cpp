#include <WiFi.h>
#include <ESPmDNS.h>
#include <HTTPClient.h>
#include <esp_wifi.h>
#include "homeplate.h"
#include "bufferstream.h"

#define WIFI_TASK_PRIORITY 2

// static addresses
IPAddress ip, gateway, subnet, dns;
bool wifiFailed = false;

xTaskHandle wifiTaskHandle;

bool getWifIFailed()
{
    return wifiFailed;
}

void waitForWiFi()
{
    while (!WiFi.isConnected())
    {
        vTaskDelay(250 / portTICK_PERIOD_MS);
    }
}

void WiFiStationConnected(WiFiEvent_t event, WiFiEventInfo_t info)
{
    Serial.println("[WIFI] Connected to AP successfully!");
}

// Owns the mDNS responder for the whole device. Started once on first
// WiFi connect and never stopped — components that want to advertise a
// service just call MDNS.addService(...) / MDNS.removeService(...) on
// top of this. Centralized so OpenDisplay and ArduinoOTA don't fight
// over MDNS.begin() (which resets the responder and wipes all services).
static bool s_mdnsStarted = false;

void mdnsStart()
{
    if (s_mdnsStarted) return;
    if (MDNS.begin(plateCfg.hostname)) {
        s_mdnsStarted = true;
        Serial.printf("[MDNS] responder up as %s.local\n", plateCfg.hostname);
    } else {
        Serial.println("[MDNS] responder failed to start");
    }
}

// Tear down the mDNS responder. Used by the OpenDisplay activity when BLE
// is enabled: BLE+WiFi share internal DRAM, and an mDNS UDP packet burst
// while BLE is active starves lwip pbufs, which both spams the log AND
// disrupts BLE scan-response broadcasts. Callers should mdnsStart() again
// when they no longer need to suppress it.
void mdnsStop()
{
    if (!s_mdnsStarted) return;
    MDNS.end();
    s_mdnsStarted = false;
    Serial.println("[MDNS] responder stopped");
}

void WiFiGotIP(WiFiEvent_t event, WiFiEventInfo_t info)
{
    wifiFailed = false;
    char ip_str[16];
    WiFi.localIP().toString().toCharArray(ip_str, sizeof(ip_str));
    Serial.printf("[WIFI] IP address: %s\n", ip_str);
    mdnsStart();
    displayStatusMessage("WiFi connected");
}

// wifiReasonName: human readable name for a WIFI_REASON_* code. The core's
// table has no entries for the IDF 5.x NO_AP_FOUND_* variants and returns ""
// for them -- and those are exactly the codes that explain why an AP that is
// in range was still rejected, so name them here.
static const char *wifiReasonName(uint8_t reason)
{
    switch (reason)
    {
    case WIFI_REASON_NO_AP_FOUND_W_COMPATIBLE_SECURITY:
        return "NO_AP_FOUND_W_COMPATIBLE_SECURITY";
    case WIFI_REASON_NO_AP_FOUND_IN_AUTHMODE_THRESHOLD:
        return "NO_AP_FOUND_IN_AUTHMODE_THRESHOLD";
    case WIFI_REASON_NO_AP_FOUND_IN_RSSI_THRESHOLD:
        return "NO_AP_FOUND_IN_RSSI_THRESHOLD";
    default:
    {
        // the core returns "" for codes it does not know
        const char *name = WiFi.disconnectReasonName((wifi_err_reason_t)reason);
        return (name != NULL && name[0] != '\0') ? name : "UNKNOWN";
    }
    }
}

// authModeName: name for a scanned AP's security. The core has an equivalent
// table but it is static and compiled out below ARDUHAL_LOG_LEVEL_VERBOSE.
static const char *authModeName(wifi_auth_mode_t mode)
{
    switch (mode)
    {
    case WIFI_AUTH_OPEN:
        return "OPEN";
    case WIFI_AUTH_WEP:
        return "WEP";
    case WIFI_AUTH_WPA_PSK:
        return "WPA_PSK";
    case WIFI_AUTH_WPA2_PSK:
        return "WPA2_PSK";
    case WIFI_AUTH_WPA_WPA2_PSK:
        return "WPA_WPA2_PSK";
    case WIFI_AUTH_ENTERPRISE:
        return "ENTERPRISE";
    case WIFI_AUTH_WPA3_PSK:
        return "WPA3_PSK";
    case WIFI_AUTH_WPA2_WPA3_PSK:
        return "WPA2_WPA3_PSK";
    case WIFI_AUTH_WAPI_PSK:
        return "WAPI_PSK";
    default:
        return "UNKNOWN";
    }
}

void WiFiStationDisconnected(WiFiEvent_t event, WiFiEventInfo_t info)
{
    uint8_t reason = info.wifi_sta_disconnected.reason;
    Serial.printf("[WIFI] Disconnected from WiFi access point. Reason: %u %s (status: %d)\n",
                  reason, wifiReasonName(reason), (int)WiFi.status());
}

// logScanResultsForSSID: log every scanned AP matching ssid, with BSSID, signal,
// channel and security. A disconnect reason alone cannot tell "SSID not in
// range" from "in range but too weak", and cannot show that several APs share
// the SSID (which matters because the ESP32 default fast scan takes the first
// match, not the strongest). Uses the cached scan when there is one -- during
// portal setup that is WiFiManager's own scan, so this costs nothing. Pass
// rescan=true to scan when no cache is available.
void logScanResultsForSSID(const char *ssid, bool rescan)
{
    if (ssid == NULL || strlen(ssid) == 0)
    {
        Serial.println("[WIFI] no target SSID to look for in scan results");
        return;
    }

    bool ownScan = false;
    int16_t n = WiFi.scanComplete();
    if (n < 0 && rescan)
    {
        Serial.println("[WIFI] scanning for networks...");
        n = WiFi.scanNetworks();
        ownScan = true;
    }
    if (n < 0)
    {
        Serial.printf("[WIFI] no scan results available for '%s' (scanComplete: %d)\n", ssid, (int)n);
        return;
    }

    uint16_t matches = 0;
    for (int16_t i = 0; i < n; i++)
    {
        if (WiFi.SSID(i) != ssid)
            continue;
        matches++;
        Serial.printf("[WIFI] scan match '%s': BSSID %s, RSSI %d, channel %d, auth %s\n",
                      ssid, WiFi.BSSIDstr(i).c_str(), (int)WiFi.RSSI(i), (int)WiFi.channel(i),
                      authModeName(WiFi.encryptionType(i)));
    }
    Serial.printf("[WIFI] '%s' matched %u of %d scanned networks\n", ssid, (unsigned)matches, (int)n);

    // only free results we created, WiFiManager still needs its own scan
    if (ownScan)
        WiFi.scanDelete();
}

// registerWiFiLogEvents: install the log-only WiFi event handlers, so the very
// first connection attempt reports why it failed instead of failing silently.
// Safe to call during setup because neither handler touches the display or I2C.
// Idempotent -- onEvent() appends, so registering twice would double every line.
void registerWiFiLogEvents()
{
    static bool registered = false;
    if (registered)
        return;
    registered = true;

    WiFi.onEvent(WiFiStationConnected, ARDUINO_EVENT_WIFI_STA_CONNECTED);
    WiFi.onEvent(WiFiStationDisconnected, ARDUINO_EVENT_WIFI_STA_DISCONNECTED);
}

// registerWiFiEvents: add the handler that draws on the display. Deliberately
// kept out of the setup path: WiFiGotIP paints a status message, and on boards
// with partial update that holds the display + I2C mutexes for a full e-ink
// pass, from the event task (priority 19, above lwIP). During setup that stalls
// everything else waiting on I2C -- the RTC read stretched from 3ms to ~970ms --
// and reshuffles the boot sequence around the first download's TLS handshake.
void registerWiFiEvents()
{
    registerWiFiLogEvents();

    static bool registered = false;
    if (registered)
        return;
    registered = true;

    WiFi.onEvent(WiFiGotIP, ARDUINO_EVENT_WIFI_STA_GOT_IP);
}

// configureWiFi: apply STA mode, hostname, and (optional) static IP from
// plateCfg. Idempotent. Call BEFORE WiFi.begin() / wm.autoConnect() so the
// initial DHCP request announces our hostname instead of the default
// `esp32-<MAC>`. Order matters: WIFI_STA must be set before setHostname()
// so the STA netif exists when the hostname is applied.
void configureWiFi()
{
    WiFi.mode(WIFI_STA);
    WiFi.setHostname(plateCfg.hostname);
    // Full connects with explicit credentials (portal save): scan every
    // channel and join the strongest AP instead of the first match.
    WiFi.setScanMethod(WIFI_ALL_CHANNEL_SCAN);
    WiFi.setSortMethod(WIFI_CONNECT_AP_BY_SIGNAL);
    if (strlen(plateCfg.staticIp) > 0)
    {
        if (ip.fromString(plateCfg.staticIp) && gateway.fromString(plateCfg.staticGateway) &&
            subnet.fromString(plateCfg.staticSubnet) && dns.fromString(plateCfg.staticDns))
        {
            WiFi.config(ip, gateway, subnet, dns);
        }
        else
        {
            Serial.printf("[WIFI] Failed to parse static IP information %s/%s %s %s\n",
                          plateCfg.staticIp, plateCfg.staticSubnet, plateCfg.staticGateway, plateCfg.staticDns);
        }
    }
}

// ---- Fast reconnect after deep sleep ----
//
// A battery device wakes every few minutes and joins WiFi from scratch: a
// scan, association, then DHCP. Remembering the AP that worked last time
// (BSSID + channel) in RTC memory lets the next wake skip the scan and go
// straight to that AP. Combined with a static IP it also skips DHCP, which is
// the slow and fragile part at the edge of coverage.
//
// The cached AP is re-evaluated so a weak one never sticks:
//  - if the cached AP does not answer within WIFI_FAST_CONNECT_TIMEOUT_MS the
//    cache is dropped and the normal WiFiManager path runs on the same wake;
//  - if it answers below WIFI_FAST_CONNECT_MIN_RSSI the wake carries on, but
//    the cache is dropped so the next wake does a full connect;
//  - after WIFI_FULL_CONNECT_INTERVAL_MIN of fast wakes a full connect is
//    forced anyway, to pick up a better AP that appeared meanwhile.
// Full connects scan every channel and join the strongest AP (see
// wifiPrepareFullConnect), so the AP that gets cached is the best one in range.
#define WIFI_AP_CACHE_MAGIC 0x48504150 // "HPAP"
typedef struct
{
    uint32_t magic;
    uint8_t bssid[6];
    int32_t channel;
    uint32_t fastWakes; // fast connects since the last full connect
} WiFiAPCache;
RTC_DATA_ATTR static WiFiAPCache apCache = {0, {0}, 0, 0};

// wifiRememberAP: cache the AP we are connected to. Call after a full connect.
void wifiRememberAP()
{
    uint8_t *bssid = WiFi.BSSID();
    int32_t channel = WiFi.channel();
    if (bssid == NULL || channel <= 0)
        return;
    memcpy(apCache.bssid, bssid, sizeof(apCache.bssid));
    apCache.channel = channel;
    apCache.fastWakes = 0;
    apCache.magic = WIFI_AP_CACHE_MAGIC;
    Serial.printf("[WIFI] cached AP %s channel %d, RSSI %d\n", WiFi.BSSIDstr().c_str(), (int)channel, (int)WiFi.RSSI());
}

void wifiForgetAP()
{
    apCache.magic = 0;
}

// wifiPrepareFullConnect: make the driver's running STA config suitable for an
// argument-less WiFi.begin() (WiFiManager's saved-AP connect, keepWiFiAlive):
// drop the BSSID/channel lock a fast connect may have left, and scan every
// channel then join the strongest AP. With the core's default fast scan the
// first matching AP wins, which on a mesh is often not the closest node.
// Call while disconnected.
void wifiPrepareFullConnect()
{
    wifi_config_t conf;
    esp_err_t err = esp_wifi_get_config(WIFI_IF_STA, &conf);
    if (err != ESP_OK)
    {
        Serial.printf("[WIFI][ERROR] reading STA config failed: %s\n", esp_err_to_name(err));
        return;
    }
    if (!conf.sta.bssid_set && conf.sta.channel == 0 &&
        conf.sta.scan_method == WIFI_ALL_CHANNEL_SCAN && conf.sta.sort_method == WIFI_CONNECT_AP_BY_SIGNAL)
        return; // already set, avoid a needless config (and NVS) write
    conf.sta.bssid_set = false;
    conf.sta.channel = 0;
    conf.sta.scan_method = WIFI_ALL_CHANNEL_SCAN;
    conf.sta.sort_method = WIFI_CONNECT_AP_BY_SIGNAL;
    err = esp_wifi_set_config(WIFI_IF_STA, &conf);
    if (err != ESP_OK)
        Serial.printf("[WIFI][ERROR] clearing the cached-AP lock failed: %s (the next connect may keep looking for the cached AP)\n",
                      esp_err_to_name(err));
}

// wifiFastConnect: on a deep sleep wake, join the cached AP directly using the
// credentials WiFiManager saved. Returns true when connected (with an IP).
bool wifiFastConnect()
{
    if (!sleepBoot || apCache.magic != WIFI_AP_CACHE_MAGIC)
        return false;

    uint16_t sleepMin = plateCfg.sleepMinutes > 0 ? plateCfg.sleepMinutes : 1;
    if (apCache.fastWakes >= WIFI_FULL_CONNECT_INTERVAL_MIN / sleepMin)
    {
        Serial.printf("[WIFI] %u fast connects since the last full connect, doing a full connect\n",
                      (unsigned)apCache.fastWakes);
        wifiForgetAP();
        return false;
    }

    // WiFi.SSID()/psk() only report the *connected* AP on arduino-esp32 3.x,
    // so read the credentials WiFiManager saved straight from the driver.
    wifi_config_t conf;
    if (esp_wifi_get_config(WIFI_IF_STA, &conf) != ESP_OK || conf.sta.ssid[0] == 0)
    {
        Serial.println("[WIFI] fast connect skipped: no stored credentials");
        wifiForgetAP();
        return false;
    }
    char ssid[sizeof(conf.sta.ssid) + 1] = {0};
    char psk[sizeof(conf.sta.password) + 1] = {0};
    memcpy(ssid, conf.sta.ssid, sizeof(conf.sta.ssid));
    memcpy(psk, conf.sta.password, sizeof(conf.sta.password));

    Serial.printf("[WIFI] fast connect to '%s' BSSID %02x:%02x:%02x:%02x:%02x:%02x channel %d\n",
                  ssid, apCache.bssid[0], apCache.bssid[1], apCache.bssid[2],
                  apCache.bssid[3], apCache.bssid[4], apCache.bssid[5], (int)apCache.channel);
    unsigned long start = millis();

    // Keep the BSSID lock out of NVS for the rest of this wake: the core's
    // auto-reconnect re-applies the running config with esp_wifi_set_config()
    // after a failed attempt or a mid-session drop, so wrapping only begin()
    // is not enough. Storage goes back to flash only on the fallback path,
    // after the lock is cleared. (WiFi.persistent() only applies when the
    // driver starts, which has already happened here.)
    esp_wifi_set_storage(WIFI_STORAGE_RAM);
    // Only the cached channel needs scanning; configureWiFi() selected an
    // all-channel scan for full connects.
    WiFi.setScanMethod(WIFI_FAST_SCAN);
    WiFi.begin(ssid, psk, apCache.channel, apCache.bssid, true);
    WiFi.setScanMethod(WIFI_ALL_CHANNEL_SCAN);
    while (WiFi.status() != WL_CONNECTED && millis() - start < WIFI_FAST_CONNECT_TIMEOUT_MS)
        vTaskDelay(20 / portTICK_PERIOD_MS);

    if (WiFi.status() == WL_CONNECTED)
    {
        int8_t rssi = WiFi.RSSI();
        Serial.printf("[WIFI] fast connect OK in %lu ms, IP %s, RSSI %d\n",
                      millis() - start, WiFi.localIP().toString().c_str(), (int)rssi);
        apCache.fastWakes++;
        if (rssi < WIFI_FAST_CONNECT_MIN_RSSI)
        {
            Serial.printf("[WIFI] cached AP is weak (%d < %d dBm), next wake will do a full connect\n",
                          (int)rssi, WIFI_FAST_CONNECT_MIN_RSSI);
            wifiForgetAP();
        }
        return true;
    }

    Serial.printf("[WIFI] fast connect failed after %lu ms, falling back to full connect\n", millis() - start);
    wifiForgetAP();
    WiFi.disconnect();
    wifiPrepareFullConnect();
    esp_wifi_set_storage(WIFI_STORAGE_FLASH);
    return false;
}

void keepWiFiAlive(void *parameter)
{
    printDebug("[WIFI] loop start...");
    while (true)
    {
        printDebug("[WIFI] loop...");
        if (WiFi.status() == WL_CONNECTED)
        {
            vTaskDelay(10000 / portTICK_PERIOD_MS);
            continue;
        }

        Serial.println("[WIFI] Reconnecting...");
        configureWiFi();
        // Use stored credentials from WiFiManager (no args)
        Serial.printf("[WIFI] Connecting to SSID: %s\n", WiFi.SSID().c_str());
        // Disconnect first: if the core's auto-reconnect still has a connect in
        // flight, begin() is rejected by esp_wifi_set_config() with
        // ESP_ERR_WIFI_STATE and silently does nothing for the whole timeout.
        WiFi.disconnect();
        wifiPrepareFullConnect(); // a mid-session drop may mean the cached AP is gone
        if (WiFi.begin() == WL_CONNECT_FAILED)
            Serial.println("[WIFI] begin() failed");

        unsigned long startAttemptTime = millis();

        // Keep looping while we're not connected and haven't reached the timeout
        while (WiFi.status() != WL_CONNECTED &&
               millis() - startAttemptTime < WIFI_TIMEOUT_MS)
        {
            vTaskDelay(100 / portTICK_PERIOD_MS);
        }

        // check for WiFi connection failed (or the timeout expired)
        // sleep for a while and then retry.
        if (WiFi.status() != WL_CONNECTED)
        {
            Serial.println("[WIFI] FAILED");
            displayStatusMessage("WiFi failed!");
            wifiFailed = true;
            // if sleep is enabled, we'll likely sleep before this continues
            vTaskDelay(WIFI_RECOVER_TIME_MS / portTICK_PERIOD_MS);
            continue;
        }

        Serial.printf("[WIFI] Connected: %s BSSID: %s\n", WiFi.localIP().toString().c_str(), WiFi.BSSIDstr().c_str());
        wifiRememberAP();
        printDebugStackSpace();
    }
}

void wifiConnectTask()
{
    if (wifiTaskHandle != NULL)
    {
        Serial.printf("[WIFI] WiFi Task Already running\n");
        return;
    }

    registerWiFiEvents();

    printDebug("[WIFI] starting...");
    xTaskCreatePinnedToCore(
        keepWiFiAlive,
        "WIFI_TASK",        // Task name
        4096,               // Stack size
        NULL,               // Parameter
        WIFI_TASK_PRIORITY, // Task priority
        &wifiTaskHandle,    // Task handle
        CONFIG_ARDUINO_RUNNING_CORE);
}

void wifiStopTask()
{
    Serial.println("[WIFI] Stopping and disconnecting...");
    if (wifiTaskHandle != NULL)
    {
        vTaskDelete(wifiTaskHandle);
        WiFi.disconnect(true);
        WiFi.mode(WIFI_OFF);
        wifiTaskHandle = NULL;
    }
}

uint8_t* httpGetRetry(uint32_t trys, const char* url, std::map<String, String> *headers, int32_t* defaultLen, uint32_t timeout_sec, std::map<String, String> *responseHeadersOut, int *httpCodeOut) {
    uint8_t* ret = 0;
    for (uint32_t i = 0; i < trys; i++) {
        Serial.printf("[NET] download attempt: %d\n", i);
        int code = 0;
        ret = httpGet(url, headers, defaultLen, timeout_sec, responseHeadersOut, &code);
        if (httpCodeOut) {
            *httpCodeOut = code;
        }
        if (ret != nullptr) {
            return ret;
        }
        // 304 is a complete answer, not a failure — the server is telling us the
        // resource we already have is still current. Retrying just asks the same
        // question two more times and delays the (skipped) render by 2 seconds.
        if (code == HTTP_CODE_NOT_MODIFIED) {
            return nullptr;
        }
        // wait before trying again
        vTaskDelay(1 * SECOND/portTICK_PERIOD_MS);
    }
    return ret;
}


int httpPost(const char* url, std::map<String, String> *headers, const char* body) {
    if (!url || strlen(url) == 0) {
        Serial.println("[NET] httpPost: Invalid URL");
        return -1;
    }
    if (strncmp(url, "http://", 7) != 0 && strncmp(url, "https://", 8) != 0) {
        Serial.printf("[NET] httpPost: Invalid URL protocol: %s\n", url);
        return -1;
    }

    Serial.printf("[NET] POST %s\n", url);

    WakeLock lock("http-post", 30);
    bool sleep = WiFi.getSleep();
    WiFi.setSleep(false);

    HTTPClient http;
    http.begin(url);

    if (headers) {
        for (const auto& header : *headers) {
            http.addHeader(header.first, header.second);
        }
    }

    int httpCode = http.POST(body ? body : "");

    Serial.printf("[NET] POST response: %d\n", httpCode);

    http.end();
    WiFi.setSleep(sleep);

    return httpCode;
}

uint8_t* httpGet(const char* url, std::map<String, String> *headers, int32_t* defaultLen, uint32_t timeout_sec, std::map<String, String> *responseHeadersOut, int *httpCodeOut) {
    if (httpCodeOut) {
        *httpCodeOut = 0;
    }
    // Input validation
    if (!url || strlen(url) == 0) {
        Serial.println("[NET] Invalid URL: null or empty");
        return nullptr;
    }

    // Basic URL format validation
    if (strncmp(url, "http://", 7) != 0 && strncmp(url, "https://", 8) != 0) {
        Serial.printf("[NET] Invalid URL protocol: %s\n", url);
        return nullptr;
    }

    Serial.printf("[NET] downloading file at URL %s\n", url);

    bool sleep = WiFi.getSleep();
    WiFi.setSleep(false);

    // The wake lock covers HTTPClient's default 5s connect timeout plus the
    // read timeout set below, which is the worst case for a request that fails
    // by timing out rather than by being refused.
    WakeLock lock("http-get", timeout_sec + 5);
    HTTPClient http;

    // Connect with HTTP
    http.begin(url);

    // Without this the request runs on HTTPCLIENT_DEFAULT_TCP_TIMEOUT (5s), not
    // timeout_sec, and servers that render the image on demand (TRMNL HA and
    // other headless-browser screenshotters routinely need >5s) get cut off
    // mid-request. setTimeout() takes a uint16_t of milliseconds, so clamp.
    uint32_t timeout_ms = timeout_sec * 1000;
    http.setTimeout(timeout_ms > UINT16_MAX ? UINT16_MAX : (uint16_t)timeout_ms);

    if (headers) {
        for (const auto& header : *headers) {
            http.addHeader(header.first, header.second);
        }
    }

    // ETag / Last-Modified are collected so callers can cache them and issue a
    // conditional GET on the next fetch (see drawImageFromURL).
    static const char* watchedHeaders[] = { "X-Dither", "ETag", "Last-Modified" };
    if (responseHeadersOut) {
        http.collectHeaders(watchedHeaders, sizeof(watchedHeaders) / sizeof(watchedHeaders[0]));
    }

    int httpCode = http.GET();
    if (httpCodeOut) {
        *httpCodeOut = httpCode;
    }

    // A negative code is an HTTPC_ERROR_*, not a status: there is no response to
    // read. Falling through would allocate a buffer and call writeToStream() on
    // a dead socket, which reports a misleading HTTPC_ERROR_NOT_CONNECTED (-4)
    // in place of the real failure (e.g. -11 read timeout, -1 refused).
    if (httpCode < 0) {
        // errorToString() calls -1 "connection refused", but HTTPClient returns
        // it for every failure to establish a connection: DNS, TCP, and a failed
        // TLS handshake (including the out-of-memory kind a boot-time heap
        // squeeze produces). Don't claim a refusal we can't distinguish — point
        // at the driver lines that carry the real reason.
        String reason = (httpCode == HTTPC_ERROR_CONNECTION_REFUSED)
            ? String("could not connect (DNS/TCP/TLS; see any ssl_client or lwip errors above)")
            : HTTPClient::errorToString(httpCode);
        Serial.printf("[NET] GET failed: %d (%s) for URL %s\n", httpCode, reason.c_str(), url);
        http.end();
        WiFi.setSleep(sleep);
        return nullptr;
    }

    if (responseHeadersOut) {
        // Start clean: httpGetRetry reuses one map across attempts, and a
        // header from an earlier attempt (or from a 304 preceding a re-fetch)
        // must not be mistaken for one the response we actually use sent.
        responseHeadersOut->clear();
        // collectHeaders() reserves a slot per watched header even when the
        // server didn't send it; http.header(i) then returns "". Skip empties
        // so callers can use find() as "header was actually present".
        for (int i = 0; i < http.headers(); i++) {
            String val = http.header(i);
            if (val.length() == 0) continue;
            (*responseHeadersOut)[http.headerName(i)] = val;
        }
    }

    // 304 has no body by definition, so getSize() reports 0 or -1 and the size
    // validation below would reject it as "invalid buffer size". Return before
    // that: nullptr with *httpCodeOut == 304 means "nothing changed", which is
    // a success the caller acts on, not an error.
    // Deliberately leaves *defaultLen alone: callers keep it as a persistent
    // buffer-size hint across calls, and a bodyless response has no size to
    // report. The 304 status is what tells the caller there is nothing to read.
    if (httpCode == HTTP_CODE_NOT_MODIFIED) {
        Serial.printf("[NET] 304 Not Modified: %s\n", url);
        http.end();
        WiFi.setSleep(sleep);
        return nullptr;
    }

    int32_t size = http.getSize();
    if (size == -1)
        size = *defaultLen;
    else
        *defaultLen = size;

    // Validate size to prevent buffer overflow attacks
    const int32_t MAX_HTTP_BUFFER_SIZE = 1024 * 1024; // 1MB limit
    if (size <= 0 || size > MAX_HTTP_BUFFER_SIZE) {
        Serial.printf("[NET] Invalid or excessive buffer size: %d bytes\n", size);
        http.end();
        WiFi.setSleep(sleep);
        return nullptr;
    }

    uint8_t* buffer = (uint8_t *)ps_malloc(size);
    if (buffer == nullptr) {
        Serial.printf("[NET] Failed to allocate %d bytes\n", size);
        http.end();
        WiFi.setSleep(sleep);
        return nullptr;
    }
    BufferStream bs(buffer, size);
    int written = http.writeToStream(&bs);

    if (written < 0) {
        Serial.printf("[NET] writeToStream error: %d\n", written);
        free(buffer);
        http.end();
        WiFi.setSleep(sleep);
        return nullptr;
    }
    *defaultLen = (int32_t)bs.bytesWritten();

    if (httpCode != HTTP_CODE_OK) {
        Serial.printf("[NET] Non-200 response: %d from URL %s\n", httpCode, url);
        if (*defaultLen > 0) {
            Serial.printf("[NET] HTTP response buffer: \n\n%s\n\n", buffer);
        }
        free(buffer);
        buffer = 0;
    }

    http.end();
    WiFi.setSleep(sleep);

    return buffer;
}
