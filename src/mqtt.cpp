#include <espMqttClient.h>
#include <ArduinoJson.h>
#include "homeplate.h"

#define MQTT_TASK_PRIORITY 3
#define MQTT_SEND_TASK_PRIORITY 5

// Runtime MQTT topic buffers
static char mqttActionTopic[128];
static char topicBuf[128]; // shared buffer for topic construction
static char uidBuf[64];    // shared buffer for unique ID construction

static const char *mqttBaseSensor(const char *topic)
{
  snprintf(topicBuf, sizeof(topicBuf), "%s/sensor/%s/%s",
           MQTT_DISCOVERY_TOPIC, plateCfg.mqttNodeId, topic);
  return topicBuf;
}

static const char *mqttUniqueId(const char *id)
{
  snprintf(uidBuf, sizeof(uidBuf), "%s_%s", plateCfg.mqttNodeId, id);
  return uidBuf;
}

// espMqttClient spawns its own task to drive the socket; all callbacks below
// run on it. Constructing it here starts that task at static-init time, but it
// immediately suspends itself in the disconnected state and is only resumed by
// connect(), so there's no cost when MQTT is unconfigured.
espMqttClient mqttClient(MQTT_CLIENT_TASK_PRIORITY, MQTT_CLIENT_TASK_CORE);
xTaskHandle mqttTaskHandle;
bool mqttFailed = false;
JsonDocument mqtt_filter;

static bool mqttWaiting; // is MQTT waiting for status to be delivered
static bool mqttRun;     // should another MQTT status update be sent
static bool mqttKill;    // should the status task stop running

// ============================================================================
// Delivery tracking for sensor-state publishes
// ----------------------------------------------------------------------------
// publish() only appends to the client's outbox and returns; the packet reaches
// the wire later, on the client task. mqttWaiting used to be cleared as soon as
// the publishes were *enqueued*, which made mqttRunning() — and therefore the
// sleep guard in sleep.cpp — meaningless: the device could (and did) deep-sleep
// with sensor states still queued, and disconnect discarded them.
//
// So record the packetId of every state publish and clear it from onMqttPublish
// (fired on QoS 1 PUBACK / QoS 2 PUBCOMP). mqttWaiting now stays true until the
// broker has actually confirmed all of them. See issue #82.
//
// Touched from both the status task and the client task, hence the spinlock.
// ============================================================================

#define MQTT_MAX_PENDING_ACKS 8

static portMUX_TYPE pendingAckMux = portMUX_INITIALIZER_UNLOCKED;
static uint16_t pendingAcks[MQTT_MAX_PENDING_ACKS];
static size_t pendingAckCount;

// Record a publish() result. packetId 0 means the publish failed outright, so
// there is nothing to wait for. Only call this for QoS >= 1 publishes — QoS 0
// returns 1 without ever being ACKed, which would stall the wait until timeout.
static void trackPendingAck(uint16_t packetId, const char *what)
{
  if (packetId == 0)
  {
    Serial.printf("[MQTT][WARNING] publish failed for %s\n", what);
    return;
  }
  taskENTER_CRITICAL(&pendingAckMux);
  bool room = pendingAckCount < MQTT_MAX_PENDING_ACKS;
  if (room)
    pendingAcks[pendingAckCount++] = packetId;
  taskEXIT_CRITICAL(&pendingAckMux);
  if (!room)
    Serial.printf("[MQTT][WARNING] pending ack table full, not tracking %s\n", what);
}

static void clearPendingAcks()
{
  taskENTER_CRITICAL(&pendingAckMux);
  pendingAckCount = 0;
  taskEXIT_CRITICAL(&pendingAckMux);
}

static bool pendingAcksEmpty()
{
  taskENTER_CRITICAL(&pendingAckMux);
  bool empty = (pendingAckCount == 0);
  taskEXIT_CRITICAL(&pendingAckMux);
  return empty;
}

// Wait for the broker to confirm every tracked publish. Bounded, and bails out
// early if the connection drops (the packets are gone at that point anyway).
// Returns true if everything was ACKed.
static bool waitForPendingAcks(uint32_t timeoutMs, const char *what)
{
  unsigned long start = millis();
  while (!pendingAcksEmpty())
  {
    if (!mqttClient.connected())
    {
      Serial.printf("[MQTT][WARNING] disconnected before %s was ACKed\n", what);
      return false;
    }
    if (millis() - start > timeoutMs)
    {
      Serial.printf("[MQTT][WARNING] %s not fully ACKed after %ums\n", what, timeoutMs);
      return false;
    }
    vTaskDelay(50 / portTICK_PERIOD_MS);
  }
  Serial.printf("[MQTT] %s delivered (ACKed in %lums)\n", what, millis() - start);
  return true;
}

// State topic buffers (populated at startup)
static char state_topic_wifi_signal[128];
#ifdef INKPLATE_HAS_TEMPERATURE
static char state_topic_temperature[128];
#endif
static char state_topic_battery[128];
static char state_topic_boot[128];
static char state_topic_low_battery_alert[128];
static char topic_dither_options[128];

// Forward decls for config-entity helpers defined further below.
// Reboot / Enter Setup Mode button command topics. HA publishes presses to
// the /set topics, retained, so a press made while the device sleeps is
// delivered on the next wake. They are deliberately new topics: firmware up to
// v1.2.6 subscribes to the legacy topics below and restarts on any payload
// without clearing it, so a retained press on a topic it knows would restart a
// downgraded device in a loop. It never subscribes to the /set topics, so a
// retained press left there is inert to it. The legacy topics stay subscribed
// for user automations that publish to them directly.
static char btnRebootTopic[128];
static char btnSetupTopic[128];
static char btnRebootLegacyTopic[128];
static char btnSetupLegacyTopic[128];
static void sendConfigDiscovery(JsonDocument &deviceInfo, char *buff, size_t buffSz);

static void initMqttTopics()
{
  snprintf(mqttActionTopic, sizeof(mqttActionTopic),
           "homeplate/%s/activity/run", plateCfg.mqttNodeId);
  snprintf(state_topic_wifi_signal, sizeof(state_topic_wifi_signal),
           "%s/sensor/%s/wifi_signal/state", MQTT_DISCOVERY_TOPIC, plateCfg.mqttNodeId);
#ifdef INKPLATE_HAS_TEMPERATURE
  snprintf(state_topic_temperature, sizeof(state_topic_temperature),
           "%s/sensor/%s/temperature/state", MQTT_DISCOVERY_TOPIC, plateCfg.mqttNodeId);
#endif
  snprintf(state_topic_battery, sizeof(state_topic_battery),
           "%s/sensor/%s/battery/state", MQTT_DISCOVERY_TOPIC, plateCfg.mqttNodeId);
  snprintf(state_topic_boot, sizeof(state_topic_boot),
           "%s/sensor/%s/boot/state", MQTT_DISCOVERY_TOPIC, plateCfg.mqttNodeId);
  snprintf(state_topic_low_battery_alert, sizeof(state_topic_low_battery_alert),
           "%s/sensor/%s/low_battery_alert/state", MQTT_DISCOVERY_TOPIC, plateCfg.mqttNodeId);
  snprintf(topic_dither_options, sizeof(topic_dither_options),
           "homeplate/%s/dither/options", plateCfg.mqttNodeId);
  snprintf(btnRebootTopic, sizeof(btnRebootTopic),
           "homeplate/%s/cmd/reboot/set", plateCfg.mqttNodeId);
  snprintf(btnSetupTopic, sizeof(btnSetupTopic),
           "homeplate/%s/cmd/setup_mode/set", plateCfg.mqttNodeId);
  snprintf(btnRebootLegacyTopic, sizeof(btnRebootLegacyTopic),
           "homeplate/%s/cmd/reboot", plateCfg.mqttNodeId);
  snprintf(btnSetupLegacyTopic, sizeof(btnSetupLegacyTopic),
           "homeplate/%s/cmd/setup_mode", plateCfg.mqttNodeId);
}

static void mqttPublishDitherOptions()
{
  char buff[256];
  size_t n = buildDitherOptionsJson(buff, sizeof(buff));
  if (n == 0) {
    Serial.println("[MQTT][ERROR] dither options JSON overflow");
    return;
  }
  Serial.printf("[MQTT] Sending dither options: [%s] %s\n", topic_dither_options, buff);
  mqttClient.publish(topic_dither_options, 1, true, buff);
}

bool getMQTTFailed()
{
  return mqttFailed;
}

void waitForMQTT()
{
  while (!mqttClient.connected())
  {
    vTaskDelay(250 / portTICK_PERIOD_MS);
  }
}

bool mqttConnected()
{
  return mqttClient.connected();
}

void mqttSendWiFiStatus()
{
  long rssi = 0;
  static const int samples = 10;
  for (int i = 0; i < samples; i++)
  {
    rssi = rssi + WiFi.RSSI();
    vTaskDelay(20 / portTICK_PERIOD_MS);
  }

  rssi = rssi / samples;

  if (rssi >= 0)
  {
    Serial.printf("[MQTT] Got invalid WiFi RSSI (%ld), not sending status to mqtt\n", rssi);
    return;
  }

  JsonDocument doc;
  doc["signal"] = rssi;
  char buff[256];
  serializeJson(doc, buff);
  Serial.printf("[MQTT] Sending MQTT State: [%s] %s\n", state_topic_wifi_signal, buff);
  trackPendingAck(mqttClient.publish(state_topic_wifi_signal, 1, MQTT_RETAIN_SENSOR_VALUE, buff), "wifi_signal");
}

#ifdef INKPLATE_HAS_TEMPERATURE
// This can cause screen fade, use sparingly
void mqttSendTempStatus()
{
  int temperature = 0;
  i2cStart();
  displayStart();
  temperature = temperature + display.readTemperature();
  displayEnd();
  i2cEnd();

  if (temperature <= 1)
  {
    Serial.printf("[MQTT] Got invalid temperature (%d), not sending status to mqtt\n", temperature);
    return;
  }

  char buff[256];
  JsonDocument doc;
  doc["temperature"] = temperature;
  serializeJson(doc, buff);
  Serial.printf("[MQTT] Sending MQTT State: [%s] %s\n", state_topic_temperature, buff);
  trackPendingAck(mqttClient.publish(state_topic_temperature, 1, MQTT_RETAIN_SENSOR_VALUE, buff), "temperature");
}
#endif

void mqttSendBatteryStatus()
{
  double voltage = 0;
  i2cStart();
  voltage = display.readBattery();
  i2cEnd();

  voltage = round(voltage * 100) / 100; // rounds to 2 decimal places

  int percent = getBatteryPercent(voltage);

  if (voltage <= 0.1)
  {
    Serial.printf("[MQTT] Got invalid voltage (%.2f), not sending status to mqtt\n", voltage);
    return;
  }

  char buff[256];
  JsonDocument doc;
  doc["voltage"] = voltage;
  doc["battery"] = percent;
  serializeJson(doc, buff);
  Serial.printf("[MQTT] Sending MQTT State: [%s] %s\n", state_topic_battery, buff);
  trackPendingAck(mqttClient.publish(state_topic_battery, 1, MQTT_RETAIN_SENSOR_VALUE, buff), "battery");
}

void mqttSendBootStatus(uint boot, uint activityCount, const char *bootReason, uint sleepDuration)
{
  char buff[512];
  JsonDocument doc;
  doc["boot"] = boot;
  doc["activity_count"] = activityCount;
  doc["boot_reason"] = bootReason;
  doc["sleep_duration"] = sleepDuration;
  serializeJson(doc, buff);
  Serial.printf("[MQTT] Sending MQTT State: [%s] %s\n", state_topic_boot, buff);
  trackPendingAck(mqttClient.publish(state_topic_boot, 1, MQTT_RETAIN_SENSOR_VALUE, buff), "boot");
}

void mqttSendLowBatteryAlert(double voltage)
{
  JsonDocument doc;
  int percent = getBatteryPercent(voltage);
  doc["voltage"] = voltage;
  doc["battery"] = percent;
  doc["alert"] = "critical_low_battery";

  char buff[256];
  serializeJson(doc, buff);
  Serial.printf("[MQTT] Sending Low Battery Alert: [%s] %s\n", state_topic_low_battery_alert, buff);
  trackPendingAck(mqttClient.publish(state_topic_low_battery_alert, 2, true, buff), "low_battery_alert");
  // This one is published on the way to an indefinite power-down, so there is
  // no later wake to retry on. Block until the broker confirms it rather than
  // letting the caller hope a fixed delay was long enough.
  waitForPendingAcks(MQTT_STATUS_ACK_TIMEOUT_MS, "low battery alert");
}

void sendHAConfig()
{
  Serial.println("[MQTT] Sending MQTT Config");
  const bool retain = true;
  const int qos = 1;
  char buff[768];
  char configTopic[128];
  JsonDocument doc;
  uint32_t expireAfter = getMqttExpireAfterSec();

  // macaddr
  char macaddr[18];
  String mac_string = WiFi.macAddress();
  strncpy(macaddr, mac_string.c_str(), 17);
  macaddr[17] = '\0';

  // deviceinfo
  JsonDocument deviceInfo;
  deviceInfo.clear();
  deviceInfo["manufacturer"] = "Soldered";
  deviceInfo["model"] = DEVICE_MODEL;
  deviceInfo["name"] = plateCfg.mqttDeviceName;
  deviceInfo["sw_version"] = VERSION;
  deviceInfo["identifiers"][0] = plateCfg.mqttNodeId;
  deviceInfo["identifiers"][1] = macaddr;
  // Surface the WiFi MAC on the HA device card and let HA correlate this
  // device with DHCP / Zeroconf records.
  deviceInfo["connections"][0][0] = "mac";
  deviceInfo["connections"][0][1] = macaddr;

  // wifi RSSI
  doc.clear();
  doc["unique_id"] = mqttUniqueId("wifi_signal");
  doc["device_class"] = "signal_strength";
  doc["state_class"] = "measurement";
  doc["name"] = "WiFi Signal";
  doc["state_topic"] = state_topic_wifi_signal;
  doc["unit_of_measurement"] = "dBm";
  doc["value_template"] = "{{ value_json.signal }}";
  doc["expire_after"] = expireAfter;
  doc["entity_category"] = "diagnostic";
  doc["enabled_by_default"] = false;
  doc["device"] = deviceInfo;
  serializeJson(doc, buff);
  snprintf(configTopic, sizeof(configTopic), "%s/config", mqttBaseSensor("wifi_signal"));
  mqttClient.publish(configTopic, qos, retain, buff);

#ifdef INKPLATE_HAS_TEMPERATURE
  // temp
  doc.clear();
  doc["unique_id"] = mqttUniqueId("temperature");
  doc["device_class"] = "temperature";
  doc["state_class"] = "measurement";
  doc["name"] = "Temperature";
  doc["state_topic"] = state_topic_temperature;
  doc["unit_of_measurement"] = "°C";
  doc["value_template"] = "{{ value_json.temperature }}";
  doc["expire_after"] = expireAfter;
  doc["device"] = deviceInfo;
  serializeJson(doc, buff);
  snprintf(configTopic, sizeof(configTopic), "%s/config", mqttBaseSensor("temperature"));
  mqttClient.publish(configTopic, qos, retain, buff);
#endif

  // voltage
  doc.clear();
  doc["unique_id"] = mqttUniqueId("voltage");
  doc["device_class"] = "voltage";
  doc["state_class"] = "measurement";
  doc["name"] = "Voltage";
  doc["state_topic"] = state_topic_battery;
  doc["unit_of_measurement"] = "V";
  doc["value_template"] = "{{ value_json.voltage }}";
  doc["expire_after"] = expireAfter;
  doc["entity_category"] = "diagnostic";
  doc["enabled_by_default"] = false;
  doc["device"] = deviceInfo;
  serializeJson(doc, buff);
  snprintf(configTopic, sizeof(configTopic), "%s/config", mqttBaseSensor("voltage"));
  mqttClient.publish(configTopic, qos, retain, buff);

  // battery
  doc.clear();
  doc["unique_id"] = mqttUniqueId("battery");
  doc["device_class"] = "battery";
  doc["state_class"] = "measurement";
  doc["name"] = "Battery";
  doc["state_topic"] = state_topic_battery;
  doc["unit_of_measurement"] = "%";
  doc["value_template"] = "{{ value_json.battery }}";
  doc["expire_after"] = expireAfter;
  doc["device"] = deviceInfo;
  serializeJson(doc, buff);
  snprintf(configTopic, sizeof(configTopic), "%s/config", mqttBaseSensor("battery"));
  mqttClient.publish(configTopic, qos, retain, buff);

  // boot
  doc.clear();
  doc["unique_id"] = mqttUniqueId("boot");
  doc["state_class"] = "total_increasing";
  doc["name"] = "Boot Count";
  doc["state_topic"] = state_topic_boot;
  doc["unit_of_measurement"] = "boot";
  doc["icon"] = "mdi:chart-line-variant";
  doc["value_template"] = "{{ value_json.boot }}";
  doc["expire_after"] = expireAfter;
  doc["entity_category"] = "diagnostic";
  doc["enabled_by_default"] = false;
  doc["device"] = deviceInfo;
  serializeJson(doc, buff);
  snprintf(configTopic, sizeof(configTopic), "%s/config", mqttBaseSensor("boot"));
  mqttClient.publish(configTopic, qos, retain, buff);

  // boot reason
  doc.clear();
  doc["unique_id"] = mqttUniqueId("boot_reason");
  doc["name"] = "Boot Reason";
  doc["state_topic"] = state_topic_boot;
  doc["value_template"] = "{{ value_json.boot_reason }}";
  doc["expire_after"] = expireAfter;
  doc["entity_category"] = "diagnostic";
  doc["enabled_by_default"] = false;
  doc["device"] = deviceInfo;
  serializeJson(doc, buff);
  snprintf(configTopic, sizeof(configTopic), "%s/config", mqttBaseSensor("boot_reason"));
  mqttClient.publish(configTopic, qos, retain, buff);

  // activityCount
  doc.clear();
  doc["unique_id"] = mqttUniqueId("activity_count");
  doc["state_class"] = "total_increasing";
  doc["name"] = "Activity Count";
  doc["state_topic"] = state_topic_boot;
  doc["unit_of_measurement"] = "activities";
  doc["icon"] = "mdi:chart-line-variant";
  doc["value_template"] = "{{ value_json.activity_count }}";
  doc["expire_after"] = expireAfter;
  doc["entity_category"] = "diagnostic";
  doc["enabled_by_default"] = false;
  doc["device"] = deviceInfo;
  serializeJson(doc, buff);
  snprintf(configTopic, sizeof(configTopic), "%s/config", mqttBaseSensor("activity_count"));
  mqttClient.publish(configTopic, qos, retain, buff);

  // sleepTime
  doc.clear();
  doc["unique_id"] = mqttUniqueId("sleep_duration");
  doc["state_class"] = "measurement";
  doc["name"] = "Sleep Duration";
  doc["state_topic"] = state_topic_boot;
  doc["unit_of_measurement"] = "s";
  doc["icon"] = "mdi:power-sleep";
  doc["value_template"] = "{{ value_json.sleep_duration }}";
  doc["expire_after"] = expireAfter;
  doc["entity_category"] = "diagnostic";
  doc["enabled_by_default"] = false;
  doc["device"] = deviceInfo;
  serializeJson(doc, buff);
  snprintf(configTopic, sizeof(configTopic), "%s/config", mqttBaseSensor("sleep_duration"));
  mqttClient.publish(configTopic, qos, retain, buff);

  // low battery alert
  doc.clear();
  doc["unique_id"] = mqttUniqueId("low_battery_alert");
  doc["name"] = "Low Battery Alert";
  doc["state_topic"] = state_topic_low_battery_alert;
  doc["value_template"] = "{{ value_json.alert }}";
  doc["json_attributes_topic"] = state_topic_low_battery_alert;
  doc["icon"] = "mdi:battery-alert";
  doc["entity_category"] = "diagnostic";
  doc["enabled_by_default"] = false;
  doc["device"] = deviceInfo;
  serializeJson(doc, buff);
  snprintf(configTopic, sizeof(configTopic), "%s/config", mqttBaseSensor("low_battery_alert"));
  mqttClient.publish(configTopic, qos, retain, buff);

  // Config entities (number/select/text/switch) + reboot/setup buttons
  sendConfigDiscovery(deviceInfo, buff, sizeof(buff));
}

// ============================================================================
// Configuration entities exposed via HA MQTT Discovery
// ----------------------------------------------------------------------------
// Each ConfigEntity row describes one user-mutable setting. The table drives
// discovery publish, state publish, subscribe, and command dispatch — adding a
// new exposed setting only requires appending a row here (plus, if it's a new
// type, extending the small switch statements below).
//
// Topics:
//   discovery: <D>/<component>/<node>/cfg_<key>/config   (retained)
//   state:     homeplate/<node>/config/<key>/state       (retained, raw scalar)
//   command:   homeplate/<node>/config/<key>/set         (subscribed)
//
// Command idempotency: every handler dirty-checks against the live value
// before writing NVS, so retained replays on reconnect (or external retained
// publishes) are no-ops.
// ============================================================================

enum HAComp { HC_NUMBER, HC_SELECT, HC_TEXT, HC_TEXT_PASSWORD, HC_SWITCH };
enum CType  { CT_U16, CT_BOOL, CT_STR, CT_ENUM_STR, CT_DITHER };

struct ConfigEntity {
  const char *key;             // NVS key + topic slug
  const char *name;            // HA friendly name
  const char *icon;            // mdi:..., may be nullptr
  HAComp comp;
  CType  type;
  void  *valPtr;               // pointer into plateCfg
  size_t valSize;              // for strings (includes NUL)
  int32_t numMin, numMax;      // for HC_NUMBER
  const char *unit;            // for HC_NUMBER, may be nullptr
  const char *const *options;  // null-terminated for CT_ENUM_STR
  bool sensitive;              // mask in serial logs
  void (*applyFn)();           // optional post-write hook
  bool diagnostic;             // entity_category=diagnostic instead of config
};

static const char *const activityOpts[] = {"HomeAssistant", "Trmnl", "Info", "GuestWifi", nullptr};

static const ConfigEntity configEntities[] = {
  // key            name                   icon                            comp              type         valPtr                            valSize                                  min max    unit   options       sens   applyFn        diag
  {"sleep_min",    "Sleep Minutes",       "mdi:timer-sand",               HC_NUMBER,        CT_U16,      &plateCfg.sleepMinutes,           0,                                       1, 1440,  "min", nullptr,      false, nullptr,       false},
  {"quick_sleep",  "Quick Sleep Seconds", "mdi:timer",                    HC_NUMBER,        CT_U16,      &plateCfg.quickSleepSec,          0,                                       0, 86400, "s",   nullptr,      false, nullptr,       false},
  {"always_on",    "Always On",           "mdi:power-plug",               HC_SWITCH,        CT_BOOL,     &plateCfg.alwaysOn,               0,                                       0, 0,     nullptr, nullptr,      false, nullptr,       false},
  {"def_activity", "Default Activity",    "mdi:application",              HC_SELECT,        CT_ENUM_STR, plateCfg.defaultActivityStr,      sizeof(plateCfg.defaultActivityStr),     0, 0,     nullptr, activityOpts, false, nullptr,       false},
  {"image_url",    "Image URL",           "mdi:link-variant",             HC_TEXT,          CT_STR,      plateCfg.imageUrl,                sizeof(plateCfg.imageUrl),               0, 0,     nullptr, nullptr,      false, nullptr,       false},
  {"trmnl_url",    "TRMNL URL",           "mdi:link-variant",             HC_TEXT,          CT_STR,      plateCfg.trmnlUrl,                sizeof(plateCfg.trmnlUrl),               0, 0,     nullptr, nullptr,      false, nullptr,       false},
  {"trmnl_id",     "TRMNL ID",            "mdi:identifier",               HC_TEXT,          CT_STR,      plateCfg.trmnlId,                 sizeof(plateCfg.trmnlId),                0, 0,     nullptr, nullptr,      false, nullptr,       false},
  {"trmnl_token",  "TRMNL Token",         "mdi:key",                      HC_TEXT_PASSWORD, CT_STR,      plateCfg.trmnlToken,              sizeof(plateCfg.trmnlToken),             0, 0,     nullptr, nullptr,      true,  nullptr,       false},
  {"trmnl_log",    "TRMNL Logging",       "mdi:text-box-outline",         HC_SWITCH,        CT_BOOL,     &plateCfg.trmnlEnableLog,         0,                                       0, 0,     nullptr, nullptr,      false, nullptr,       false},
  {"dither_kern",  "Dither Kernel",       "mdi:image-filter-black-white", HC_SELECT,        CT_DITHER,   &plateCfg.ditherKernel,           0,                                       0, 0,     nullptr, nullptr,      false, nullptr,       false},
  {"disp_time",    "Show Update Time",    "mdi:clock-outline",            HC_SWITCH,        CT_BOOL,     &plateCfg.displayLastUpdateTime,  0,                                       0, 0,     nullptr, nullptr,      false, nullptr,       true},
  {"timezone",     "Timezone (POSIX TZ)", "mdi:earth",                    HC_TEXT,          CT_STR,      plateCfg.timezone,                sizeof(plateCfg.timezone),               0, 0,     nullptr, nullptr,      false, applyTimezone, false},
  {"qr_name",      "Guest WiFi SSID",     "mdi:wifi",                     HC_TEXT,          CT_STR,      plateCfg.qrWifiName,              sizeof(plateCfg.qrWifiName),             0, 0,     nullptr, nullptr,      false, nullptr,       false},
  {"qr_pass",      "Guest WiFi Password", "mdi:wifi-lock",                HC_TEXT_PASSWORD, CT_STR,      plateCfg.qrWifiPassword,          sizeof(plateCfg.qrWifiPassword),         0, 0,     nullptr, nullptr,      true,  nullptr,       false},
};
static constexpr size_t configEntitiesCount = sizeof(configEntities) / sizeof(configEntities[0]);

static const char *haComponentStr(HAComp c)
{
  switch (c)
  {
  case HC_NUMBER:        return "number";
  case HC_SELECT:        return "select";
  case HC_TEXT:
  case HC_TEXT_PASSWORD: return "text";
  case HC_SWITCH:        return "switch";
  }
  return "";
}

static void cfgStateTopic(char *buf, size_t sz, const char *key)
{
  snprintf(buf, sz, "homeplate/%s/config/%s/state", plateCfg.mqttNodeId, key);
}
static void cfgCmdTopic(char *buf, size_t sz, const char *key)
{
  snprintf(buf, sz, "homeplate/%s/config/%s/set", plateCfg.mqttNodeId, key);
}
static void cfgDiscoveryTopic(char *buf, size_t sz, HAComp comp, const char *key)
{
  snprintf(buf, sz, "%s/%s/%s/cfg_%s/config", MQTT_DISCOVERY_TOPIC, haComponentStr(comp), plateCfg.mqttNodeId, key);
}

static void publishConfigState(const ConfigEntity &e)
{
  char stTopic[128];
  char payload[260];
  cfgStateTopic(stTopic, sizeof(stTopic), e.key);
  switch (e.type)
  {
  case CT_U16:
    snprintf(payload, sizeof(payload), "%u", *(uint16_t *)e.valPtr);
    break;
  case CT_BOOL:
    snprintf(payload, sizeof(payload), "%s", *(bool *)e.valPtr ? "ON" : "OFF");
    break;
  case CT_STR:
  case CT_ENUM_STR:
    strlcpy(payload, (const char *)e.valPtr, sizeof(payload));
    break;
  case CT_DITHER:
    strlcpy(payload, ditherKernelName(*(uint8_t *)e.valPtr), sizeof(payload));
    break;
  }
  if (e.sensitive)
    Serial.printf("[MQTT] Publish config state: [%s] ***(%d)\n", stTopic, (int)strlen(payload));
  else
    Serial.printf("[MQTT] Publish config state: [%s] %s\n", stTopic, payload);
  mqttClient.publish(stTopic, 1, true, payload);
}

static void publishConfigDiscovery(const ConfigEntity &e, JsonDocument &deviceInfo, char *buff, size_t buffSz)
{
  JsonDocument doc;
  char stTopic[128], cmdTopic[128], discTopic[160], uniqueId[80];
  cfgStateTopic(stTopic, sizeof(stTopic), e.key);
  cfgCmdTopic(cmdTopic, sizeof(cmdTopic), e.key);
  cfgDiscoveryTopic(discTopic, sizeof(discTopic), e.comp, e.key);
  snprintf(uniqueId, sizeof(uniqueId), "%s_cfg_%s", plateCfg.mqttNodeId, e.key);

  doc["unique_id"] = uniqueId;
  doc["name"] = e.name;
  if (e.icon) doc["icon"] = e.icon;
  doc["state_topic"] = stTopic;
  doc["command_topic"] = cmdTopic;
  // Retain HA's command publishes so a change made while the device is asleep
  // is delivered on the next subscribe; otherwise the command is dropped and
  // the device's state-on-connect publish makes the change look like it
  // reverted. handleConfigCommand() dirty-checks, so retained replays are no-ops.
  doc["retain"] = true;
  // Optimistic UI updates: HA snaps the entity to the new value on command
  // publish without waiting for the device's state echo (which won't arrive
  // until the device next wakes from deep sleep). The post-subscribe grace
  // delay in onMqttConnect prevents our state-echo from briefly clobbering
  // the optimistic value. Ignored by HA for components that don't support it.
  doc["optimistic"] = true;
  doc["entity_category"] = e.diagnostic ? "diagnostic" : "config";
  doc["device"] = deviceInfo;

  switch (e.comp)
  {
  case HC_NUMBER:
    doc["min"] = e.numMin;
    doc["max"] = e.numMax;
    doc["step"] = 1;
    doc["mode"] = "box";
    if (e.unit) doc["unit_of_measurement"] = e.unit;
    break;
  case HC_SELECT:
  {
    JsonArray arr = doc["options"].to<JsonArray>();
    if (e.type == CT_DITHER)
    {
      arr.add(ditherKernelName(0)); // "off"
      for (uint8_t i = 1; i <= DITHER_KERNEL_COUNT; i++)
        arr.add(ditherKernelName(i));
    }
    else if (e.options)
    {
      for (const char *const *p = e.options; *p; p++)
        arr.add(*p);
    }
    break;
  }
  case HC_TEXT:
    doc["min"] = 0;
    // HA's mqtt.text platform rejects entities with max > 255 (silently — the
    // entity just never appears), so always advertise 255 regardless of the
    // NVS slot size. Real values are short enough that this isn't a constraint.
    doc["max"] = 255;
    doc["mode"] = "text";
    break;
  case HC_TEXT_PASSWORD:
    doc["min"] = 0;
    doc["max"] = 255;
    doc["mode"] = "password";
    break;
  case HC_SWITCH:
    doc["payload_on"]  = "ON";
    doc["payload_off"] = "OFF";
    doc["state_on"]    = "ON";
    doc["state_off"]   = "OFF";
    break;
  }
  serializeJson(doc, buff, buffSz);
  mqttClient.publish(discTopic, 1, true, buff);
}

static void publishConfigButtons(JsonDocument &deviceInfo, char *buff, size_t buffSz)
{
  // Reboot button
  {
    JsonDocument doc;
    char uniqueId[80], discTopic[160];
    snprintf(uniqueId, sizeof(uniqueId), "%s_cmd_reboot", plateCfg.mqttNodeId);
    snprintf(discTopic, sizeof(discTopic), "%s/button/%s/cmd_reboot/config", MQTT_DISCOVERY_TOPIC, plateCfg.mqttNodeId);
    doc["unique_id"] = uniqueId;
    doc["name"] = "Reboot";
    doc["command_topic"] = btnRebootTopic;
    // Retain so a press made while the device sleeps is delivered on the next
    // wake; handleCmdButton() clears it before acting (see there).
    doc["retain"] = true;
    doc["payload_press"] = "PRESS";
    doc["device_class"] = "restart";
    doc["entity_category"] = "diagnostic";
    doc["icon"] = "mdi:restart";
    doc["device"] = deviceInfo;
    serializeJson(doc, buff, buffSz);
    mqttClient.publish(discTopic, 1, true, buff);
  }
  // Setup-mode button
  {
    JsonDocument doc;
    char uniqueId[80], discTopic[160];
    snprintf(uniqueId, sizeof(uniqueId), "%s_cmd_setup_mode", plateCfg.mqttNodeId);
    snprintf(discTopic, sizeof(discTopic), "%s/button/%s/cmd_setup_mode/config", MQTT_DISCOVERY_TOPIC, plateCfg.mqttNodeId);
    doc["unique_id"] = uniqueId;
    doc["name"] = "Enter Setup Mode";
    doc["command_topic"] = btnSetupTopic;
    doc["retain"] = true;
    doc["payload_press"] = "PRESS";
    doc["entity_category"] = "diagnostic";
    doc["icon"] = "mdi:cog-play";
    doc["device"] = deviceInfo;
    serializeJson(doc, buff, buffSz);
    mqttClient.publish(discTopic, 1, true, buff);
  }
}

static void publishAllConfigStates()
{
  for (size_t i = 0; i < configEntitiesCount; i++)
    publishConfigState(configEntities[i]);
}

// ============================================================================
// Action entities — one-shot HA controls that trigger an Activity on the
// device. Each entity has its own per-key command topic; the device clears
// the retained command after handling so it doesn't refire on reconnect.
// Buttons take no payload. Text entities forward the typed value via
// setMessage() before starting the activity.
// ============================================================================

enum ActionComp { AC_BUTTON, AC_TEXT };

struct ActionEntity {
  const char *key;         // topic slug, e.g. "run_qr"
  const char *name;        // HA display name
  const char *icon;
  ActionComp comp;
  Activity activity;       // which activity to start when triggered
  bool wantsPayload;       // true for AC_TEXT (calls setMessage with payload)
};

static const ActionEntity actionEntities[] = {
  // key            name                   icon                   comp        activity       wantsPayload
  {"run_qr",       "Show Guest WiFi QR",  "mdi:qrcode",          AC_BUTTON,  GuestWifi,     false},
  {"run_info",     "Show Info",           "mdi:information",     AC_BUTTON,  Info,          false},
  {"run_hass",     "Show HomeAssistant",  "mdi:home-assistant",  AC_BUTTON,  HomeAssistant, false},
  {"run_trmnl",    "Show TRMNL",          "mdi:newspaper",       AC_BUTTON,  Trmnl,         false},
  {"run_message",  "Display Message",     "mdi:message-text",    AC_TEXT,    Message,       true},
  {"run_img",      "Display Image URL",   "mdi:image",           AC_TEXT,    IMG,           true},
  {"run_qrtext",   "Display QR Code",     "mdi:qrcode-scan",     AC_TEXT,    QRText,        true},
};
static constexpr size_t actionEntitiesCount = sizeof(actionEntities) / sizeof(actionEntities[0]);

static void actionCmdTopic(char *buf, size_t sz, const char *key)
{
  snprintf(buf, sz, "homeplate/%s/action/%s/set", plateCfg.mqttNodeId, key);
}
static void actionStateTopic(char *buf, size_t sz, const char *key)
{
  snprintf(buf, sz, "homeplate/%s/action/%s/state", plateCfg.mqttNodeId, key);
}
static void actionDiscoveryTopic(char *buf, size_t sz, ActionComp c, const char *key)
{
  const char *comp = (c == AC_BUTTON) ? "button" : "text";
  snprintf(buf, sz, "%s/%s/%s/%s/config", MQTT_DISCOVERY_TOPIC, comp, plateCfg.mqttNodeId, key);
}

static void publishActionDiscovery(const ActionEntity &e, JsonDocument &deviceInfo, char *buff, size_t buffSz)
{
  JsonDocument doc;
  char cmdTopic[128], stTopic[128], discTopic[160], uniqueId[80];
  actionCmdTopic(cmdTopic, sizeof(cmdTopic), e.key);
  actionDiscoveryTopic(discTopic, sizeof(discTopic), e.comp, e.key);
  snprintf(uniqueId, sizeof(uniqueId), "%s_%s", plateCfg.mqttNodeId, e.key);

  doc["unique_id"] = uniqueId;
  doc["name"] = e.name;
  doc["icon"] = e.icon;
  doc["command_topic"] = cmdTopic;
  // Retain so a press/send while asleep is delivered on next wake.
  doc["retain"] = true;
  doc["device"] = deviceInfo;

  if (e.comp == AC_BUTTON) {
    doc["payload_press"] = "PRESS";
  } else {
    actionStateTopic(stTopic, sizeof(stTopic), e.key);
    doc["state_topic"] = stTopic;
    doc["max"] = 255;
    doc["mode"] = "text";
  }
  serializeJson(doc, buff, buffSz);
  mqttClient.publish(discTopic, 1, true, buff);
}

static void publishAllActionDiscovery(JsonDocument &deviceInfo, char *buff, size_t buffSz)
{
  for (size_t i = 0; i < actionEntitiesCount; i++)
    publishActionDiscovery(actionEntities[i], deviceInfo, buff, buffSz);
}

// Publish an empty retained state for every text action entity. Without this,
// the broker has no retained payload on the state_topic and HA renders the
// entity as "unknown" until the first action runs.
static void publishAllActionStates()
{
  char stTopic[128];
  for (size_t i = 0; i < actionEntitiesCount; i++) {
    const ActionEntity &e = actionEntities[i];
    if (e.comp != AC_TEXT) continue;
    actionStateTopic(stTopic, sizeof(stTopic), e.key);
    mqttClient.publish(stTopic, 1, true, "");
  }
}

// Returns the packetId of the last SUBSCRIBE sent (0 if none was queued).
static uint16_t subscribeActionCommands()
{
  char cmdTopic[128];
  uint16_t lastId = 0;
  for (size_t i = 0; i < actionEntitiesCount; i++) {
    actionCmdTopic(cmdTopic, sizeof(cmdTopic), actionEntities[i].key);
    uint16_t id = mqttClient.subscribe(cmdTopic, 1);
    if (id != 0) lastId = id;
  }
  return lastId;
}

// Returns true if the topic matched an action entity.
static bool handleActionCommand(const char *topic, const char *payload, size_t len)
{
  char cmdTopic[128];
  for (size_t i = 0; i < actionEntitiesCount; i++) {
    const ActionEntity &e = actionEntities[i];
    actionCmdTopic(cmdTopic, sizeof(cmdTopic), e.key);
    if (strcmp(topic, cmdTopic) != 0) continue;

    // Empty payload is either our own retained-clear publish coming back
    // or a stray clear from somewhere else. Either way, nothing to do.
    if (len == 0) {
      return true;
    }

    char buf[320];
    size_t copyLen = len < sizeof(buf) - 1 ? len : sizeof(buf) - 1;
    memcpy(buf, payload, copyLen);
    buf[copyLen] = '\0';

    Serial.printf("[MQTT][ACT] %s triggered\n", e.key);
    if (e.wantsPayload) {
      setMessage(buf);
    }
    // Hold sleep longer than startActivity's default 3s bump so a user
    // firing several actions in a row from HA doesn't fall off the wake
    // window between them (especially when an activity short-circuits
    // with no WakeLock, e.g. HomeAssistant with no IMAGE_URL configured).
    delaySleep(10);
    startActivity(e.activity);

    // Clear retained command so it doesn't refire on reconnect.
    mqttClient.publish(cmdTopic, 1, true, "");
    // For text entities, also clear state so the user can re-submit the
    // same value (HA dedupes against current state otherwise).
    if (e.comp == AC_TEXT) {
      char stTopic[128];
      actionStateTopic(stTopic, sizeof(stTopic), e.key);
      mqttClient.publish(stTopic, 1, true, "");
    }
    return true;
  }
  return false;
}

static void subscribeConfigCommands()
{
  char cmdTopic[128];
  for (size_t i = 0; i < configEntitiesCount; i++)
  {
    cfgCmdTopic(cmdTopic, sizeof(cmdTopic), configEntities[i].key);
    mqttClient.subscribe(cmdTopic, 1);
  }
  mqttClient.subscribe(btnRebootTopic, 1);
  mqttClient.subscribe(btnSetupTopic, 1);
  mqttClient.subscribe(btnRebootLegacyTopic, 1);
  mqttClient.subscribe(btnSetupLegacyTopic, 1);
}

// Return true if the topic was handled by the config command dispatcher.
static bool handleConfigCommand(const char *topic, const char *payload, size_t len, bool isRetained)
{
  char cmdTopic[128];
  for (size_t i = 0; i < configEntitiesCount; i++)
  {
    const ConfigEntity &e = configEntities[i];
    cfgCmdTopic(cmdTopic, sizeof(cmdTopic), e.key);
    if (strcmp(topic, cmdTopic) != 0)
      continue;

    // Retained-clear marker (empty payload). Without this guard the empty
    // string would parse as 0 / false / "" and silently wipe the setting.
    if (isRetained && len == 0)
    {
      Serial.printf("[MQTT][CFG] Skipping empty retained for %s\n", e.key);
      return true;
    }

    // Portal-save policy: NVS wins. After a config-portal save, a retained
    // /set is a stale instruction from a previous HA session; applying it
    // would revert the values just saved in the portal (which writes NVS then
    // ESP.restart()s, setting the portalSaveReboot flag consumed at boot). So
    // clear it. On every other boot — deep-sleep wake OR an ordinary cold boot
    // (reflash, reset, power cycle) — we apply retained commands, so a change
    // made in HA while the device was asleep or rebooting still propagates.
    if (isRetained && portalSaveReboot)
    {
      Serial.printf("[MQTT][CFG] Portal-save boot, clearing stale retained set for %s\n", e.key);
      mqttClient.publish(cmdTopic, 1, true, "");
      publishConfigState(e);
      return true;
    }

    // Payload is not NUL-terminated; copy into a local buffer.
    char buf[320];
    size_t copyLen = len < sizeof(buf) - 1 ? len : sizeof(buf) - 1;
    memcpy(buf, payload, copyLen);
    buf[copyLen] = '\0';

    if (e.sensitive)
      Serial.printf("[MQTT][CFG] Received: %s = ***(%d)\n", e.key, (int)copyLen);
    else
      Serial.printf("[MQTT][CFG] Received: %s = %s\n", e.key, buf);

    bool dirty = false;
    bool invalid = false;
    switch (e.type)
    {
    case CT_U16:
    {
      int32_t v = atoi(buf);
      if (v < e.numMin) v = e.numMin;
      if (v > e.numMax) v = e.numMax;
      uint16_t *p = (uint16_t *)e.valPtr;
      if (*p != (uint16_t)v) { *p = (uint16_t)v; dirty = true; }
      break;
    }
    case CT_BOOL:
    {
      bool v = (strcasecmp(buf, "ON") == 0 || strcasecmp(buf, "true") == 0 || strcasecmp(buf, "1") == 0);
      bool *p = (bool *)e.valPtr;
      if (*p != v) { *p = v; dirty = true; }
      break;
    }
    case CT_ENUM_STR:
    {
      bool valid = false;
      for (const char *const *q = e.options; q && *q; q++)
        if (strcmp(buf, *q) == 0) { valid = true; break; }
      if (!valid) { invalid = true; break; }
      char *p = (char *)e.valPtr;
      if (strcmp(p, buf) != 0) { strlcpy(p, buf, e.valSize); dirty = true; }
      break;
    }
    case CT_STR:
    {
      char *p = (char *)e.valPtr;
      if (strcmp(p, buf) != 0) { strlcpy(p, buf, e.valSize); dirty = true; }
      break;
    }
    case CT_DITHER:
    {
      int8_t v = parseDitherName(buf);
      if (v < 0)
      {
        // also accept a numeric index
        char *endp = nullptr;
        long n = strtol(buf, &endp, 10);
        if (endp != buf && *endp == '\0' && n >= 0 && n <= DITHER_KERNEL_COUNT)
          v = (int8_t)n;
      }
      if (v < 0) { invalid = true; break; }
      uint8_t *p = (uint8_t *)e.valPtr;
      if (*p != (uint8_t)v) { *p = (uint8_t)v; dirty = true; }
      break;
    }
    }

    if (invalid)
    {
      Serial.printf("[MQTT][CFG][ERROR] invalid value for %s\n", e.key);
    }
    else if (dirty)
    {
      Serial.printf("[MQTT][CFG] %s changed, persisting to NVS\n", e.key);
      if (e.applyFn) e.applyFn();
      saveConfig();
    }
    else
    {
      Serial.printf("[MQTT][CFG] %s unchanged, skipping NVS write\n", e.key);
    }
    publishConfigState(e); // always echo current value
    return true;
  }
  return false;
}

// ---- Reboot / Enter Setup Mode buttons ----
//
// A press is retained on the broker (see publishConfigButtons), so it must be
// cleared before the device restarts, or the next connect would deliver it
// again and restart the device in a loop. Clearing means publishing an empty
// retained message, and espMqttClient's publish() only queues it: the client
// task, which also runs this message callback, sends it from its loop. So the
// callback cannot clear and restart by itself. It queues the clear and
// returns; buttonRestartTask waits for the broker's PUBACK and only then
// restarts. If the PUBACK never comes, the device does not restart and the
// press stays on the broker, to be retried on the next connect.
//
// Two guards back this up: an empty payload (our own clear, echoed back) never
// acts, and the first connect after a button restart, a portal save or a
// firmware change ignores and clears retained presses instead of acting on
// them (see onMqttConnect).

#define BTN_CLEAR_ACK_TIMEOUT_MS 5000
#define BTN_MAX_PENDING_CLEARS 4 // one per button topic

static portMUX_TYPE btnMux = portMUX_INITIALIZER_UNLOCKED;
static uint16_t btnPendingClears[BTN_MAX_PENDING_CLEARS];
static size_t btnPendingClearCount;
static bool btnRestartPending;   // buttonRestartTask is running
static bool btnRestartCommitted; // buttonRestartTask has decided to restart
static bool btnWantPortal;

// Set for the first connect of a boot whose retained presses are stale (see
// onMqttConnect). Only touched on the MQTT client task.
static bool btnIgnoreRetained = false;
static bool btnFirstConnectDone = false;

// Called from onMqttPublish (client task) for every PUBACK.
static void btnOnPublishAck(uint16_t packetId)
{
  taskENTER_CRITICAL(&btnMux);
  for (size_t i = 0; i < btnPendingClearCount; i++)
  {
    if (btnPendingClears[i] == packetId)
    {
      btnPendingClears[i] = btnPendingClears[--btnPendingClearCount];
      break;
    }
  }
  taskEXIT_CRITICAL(&btnMux);
}

static void btnResetPending()
{
  taskENTER_CRITICAL(&btnMux);
  btnPendingClearCount = 0;
  btnWantPortal = false;
  btnRestartPending = false;
  taskEXIT_CRITICAL(&btnMux);
}

static void buttonRestartTask(void *)
{
  unsigned long start = millis();
  bool portal = false;
  bool acked = false;
  while (true)
  {
    taskENTER_CRITICAL(&btnMux);
    acked = (btnPendingClearCount == 0);
    portal = btnWantPortal;
    if (acked)
      btnRestartCommitted = true;
    taskEXIT_CRITICAL(&btnMux);
    if (acked || !mqttClient.connected() || millis() - start > BTN_CLEAR_ACK_TIMEOUT_MS)
      break;
    vTaskDelay(50 / portTICK_PERIOD_MS);
  }

  if (!acked)
  {
    Serial.println("[MQTT][CMD][WARNING] button press not cleared on broker, not restarting; "
                   "a retained press is retried on the next connect");
    btnResetPending();
    vTaskDelete(NULL);
    return;
  }

  // Write the flags only now: had we given up instead, a stray force_portal
  // flag would send some later, unrelated boot into the portal.
  if (portal)
    setForcePortalFlag(true);
  setButtonRestartFlag(true);
  Serial.printf("[MQTT][CMD] Button press cleared on broker, %s\n",
                portal ? "restarting into setup mode" : "rebooting");
  vTaskDelay(200 / portTICK_PERIOD_MS); // let serial flush
  ESP.restart();
}

static bool handleCmdButton(const char *topic, const char *payload, size_t len, bool isRetained)
{
  bool setup;
  if (strcmp(topic, btnRebootTopic) == 0 || strcmp(topic, btnRebootLegacyTopic) == 0)
    setup = false;
  else if (strcmp(topic, btnSetupTopic) == 0 || strcmp(topic, btnSetupLegacyTopic) == 0)
    setup = true;
  else
    return false;

  // Our own retained clear echoed back by the subscription, or a clear from
  // somewhere else. Not a press.
  if (len == 0)
    return true;

  const char *what = setup ? "Setup mode" : "Reboot";

  // A stale press: clear it and do nothing, so it cannot loop. A genuine
  // press made in the same window is lost too; pressing again works.
  if (isRetained && btnIgnoreRetained)
  {
    Serial.printf("[MQTT][CMD] %s: ignoring stale retained press on %s, clearing it\n", what, topic);
    mqttClient.publish(topic, 1, true, "");
    return true;
  }

  // Once buttonRestartTask has committed to a restart, a late press is left
  // on the broker; the next boot's first connect treats it as stale.
  taskENTER_CRITICAL(&btnMux);
  bool committed = btnRestartCommitted;
  taskEXIT_CRITICAL(&btnMux);
  if (committed)
  {
    Serial.printf("[MQTT][CMD] %s: restart already under way, ignoring press\n", what);
    return true;
  }

  Serial.printf("[MQTT][CMD] %s requested via MQTT (%s)\n", what, topic);

  // Clear the press even when this delivery is live (retain flag unset): HA
  // publishes it retained, so the broker holds a copy either way.
  uint16_t id = mqttClient.publish(topic, 1, true, "");
  if (id == 0)
  {
    Serial.printf("[MQTT][CMD][WARNING] could not queue clear for %s, not restarting\n", topic);
    return true;
  }

  bool tracked = false;
  bool startTask = false;
  taskENTER_CRITICAL(&btnMux);
  if (btnPendingClearCount < BTN_MAX_PENDING_CLEARS)
  {
    btnPendingClears[btnPendingClearCount++] = id;
    tracked = true;
    if (setup)
      btnWantPortal = true;
    if (!btnRestartPending)
    {
      btnRestartPending = true;
      startTask = true;
    }
  }
  taskEXIT_CRITICAL(&btnMux);
  if (!tracked)
  {
    Serial.printf("[MQTT][CMD][WARNING] too many pending button clears, ignoring press on %s\n", topic);
    return true;
  }

  // Keep a timer wake from sleeping before the restart.
  delaySleep(10);

  if (startTask &&
      xTaskCreate(buttonRestartTask, "btn_restart", 4096, NULL, 1, NULL) != pdPASS)
  {
    Serial.println("[MQTT][CMD][ERROR] could not start restart task, not restarting");
    btnResetPending();
  }
  return true;
}

static void sendConfigDiscovery(JsonDocument &deviceInfo, char *buff, size_t buffSz)
{
  for (size_t i = 0; i < configEntitiesCount; i++)
    publishConfigDiscovery(configEntities[i], deviceInfo, buff, buffSz);
  publishConfigButtons(deviceInfo, buff, buffSz);
  publishAllActionDiscovery(deviceInfo, buff, buffSz);
}

void connectToMqtt(void *params)
{
  while (true)
  {
    printDebug("[MQTT] MQTT loop...");
    if (mqttClient.connected())
    {
      vTaskDelay(10000 / portTICK_PERIOD_MS);
      continue;
    }

    waitForWiFi();
    Serial.println("[MQTT] Connecting to MQTT...");
    mqttClient.connect();

    unsigned long startAttemptTime = millis();
    while (!mqttClient.connected() &&
           millis() - startAttemptTime < MQTT_TIMEOUT_MS)
    {
      vTaskDelay(100 / portTICK_PERIOD_MS);
    }

    if (!mqttClient.connected())
    {
      Serial.println("[MQTT] FAILED");
      displayStatusMessage("MQTT failed!");
      mqttFailed = true;
      vTaskDelay(MQTT_RECOVER_TIME_MS / portTICK_PERIOD_MS);
      continue;
    }

    Serial.println("[MQTT] Connected");
    printDebugStackSpace();
  }
}

// packetId of the last SUBSCRIBE sent by onMqttConnect; 0 once acknowledged.
// Only touched on the MQTT client task.
static uint16_t lastConnectSubscribeId = 0;

void onMqttConnect(bool sessionPresent)
{
  mqttFailed = false;
  Serial.println("[MQTT] Connected to MQTT.");
  Serial.print("[MQTT] Session present: ");
  Serial.println(sessionPresent);

  // Retained Reboot / Setup Mode presses are stale on the first connect after
  // a restart one of them caused, after a portal save, or after a firmware
  // change (a press left by other firmware, e.g. on the legacy topics, which
  // firmware up to v1.2.6 never cleared). handleCmdButton clears them without
  // acting. Later reconnects in the same boot act on them normally. The flags
  // are consumed here, not at boot, so they survive a setup-portal boot (which
  // never connects) and the sleeps after a portal timeout, until a connect can
  // actually see the stale press.
  if (!btnFirstConnectDone)
  {
    btnFirstConnectDone = true;
    bool buttonRestart = consumeButtonRestartFlag();
    bool firmwareChanged = consumeFirmwareChanged();
    btnIgnoreRetained = buttonRestart || firmwareChanged || portalSaveReboot;
    if (btnIgnoreRetained)
      Serial.printf("[MQTT] First connect after a %s: ignoring retained button presses\n",
                    buttonRestart ? "button restart" : firmwareChanged ? "firmware change" : "portal save");
  }
  else
  {
    btnIgnoreRetained = false;
  }

  uint16_t packetIdSub = mqttClient.subscribe(mqttActionTopic, 2);
  Serial.print("[MQTT] Subscribing at QoS 2, packetId: ");
  Serial.println(packetIdSub);

  subscribeConfigCommands();
  // The broker answers SUBSCRIBEs in order, so the SUBACK for this last one
  // means every subscription made here is in place (see onMqttSubscribe).
  lastConnectSubscribeId = subscribeActionCommands();

  if (!sleepBoot || (bootCount % MQTT_RESEND_CONFIG_EVERY) == 0) {
    sendHAConfig();
    mqttPublishDitherOptions();
  }

  // Brief grace period so the broker can deliver any retained /set commands
  // (queued by HA while we were asleep) before we re-publish state. Without
  // this, publishAllConfigStates would echo the pre-command NVS value and
  // briefly override HA's optimistic UI update before the retained set is
  // processed and the post-apply state echo arrives.
  vTaskDelay(200 / portTICK_PERIOD_MS);

  // Always publish current config state (retained) so HA stays in sync.
  publishAllConfigStates();
  publishAllActionStates();
}

void onMqttDisconnect(espMqttClientTypes::DisconnectReason reason)
{
  Serial.printf("[MQTT] Disconnected from MQTT: %s\n",
                espMqttClientTypes::disconnectReasonToString(reason));
}

// Fires 25 times per boot (action topic + 13 config commands + 2 buttons on
// 2 topics each + 7 action commands), so only say something when the broker actually refuses a
// subscription — a granted one carries no information.
void onMqttSubscribe(uint16_t packetId, const espMqttClientTypes::SubscribeReturncode *returncodes, size_t len)
{
  for (size_t i = 0; i < len; i++)
  {
    if (returncodes[i] == espMqttClientTypes::SubscribeReturncode::FAIL)
      Serial.printf("[MQTT][ERROR] Subscribe rejected by broker: packetId: %u\n", packetId);
    else if (DEBUG_PRINT)
      Serial.printf("[MQTT] Subscribe acknowledged: packetId: %u qos: %s\n", packetId,
                    espMqttClientTypes::subscribeReturncodeToString(returncodes[i]));
  }
  if (lastConnectSubscribeId != 0 && packetId == lastConnectSubscribeId)
  {
    lastConnectSubscribeId = 0;
    sleepOnMQTTSubscribed();
  }
}

// Fired on QoS 1 PUBACK / QoS 2 PUBCOMP — the broker has taken ownership of the
// message. Runs on the client task.
void onMqttPublish(uint16_t packetId)
{
  btnOnPublishAck(packetId);
  taskENTER_CRITICAL(&pendingAckMux);
  for (size_t i = 0; i < pendingAckCount; i++)
  {
    if (pendingAcks[i] == packetId)
    {
      pendingAcks[i] = pendingAcks[--pendingAckCount];
      break;
    }
  }
  taskEXIT_CRITICAL(&pendingAckMux);
}

void onMqttUnsubscribe(uint16_t packetId)
{
  Serial.printf("[MQTT] Unsubscribe acknowledged: packetId: %u\n", packetId);
}

void onMqttMessage(const espMqttClientTypes::MessageProperties &properties, const char *topic,
                   const uint8_t *payloadBytes, size_t len, size_t index, size_t total)
{
  if (!topic) {
    Serial.println("[MQTT] Invalid message: null topic");
    return;
  }

  // Payloads larger than the client's RX buffer arrive as several callbacks;
  // none of the handlers below reassemble, so only act on messages delivered
  // whole. Our own topics are all far smaller than one buffer.
  if (index != 0 || len != total) {
    Serial.printf("[MQTT] Ignoring chunked payload for %s (%zu bytes at %zu of %zu)\n",
                  topic, len, index, total);
    return;
  }

  // Empty retained publishes (e.g. the device's own clear-on-handle publishes
  // to action/<key>/set echoed back via the subscription) can arrive with a
  // null pointer and len=0. Treat them as legitimate empty messages —
  // handleConfigCommand / handleActionCommand both early-out on len==0.
  // Substitute a 1-byte buffer so memcpy(buf, payload, 0) is strictly defined
  // per the C standard.
  static const char emptyPayload[1] = {0};
  const char *payload = payloadBytes ? reinterpret_cast<const char *>(payloadBytes) : emptyPayload;

  const size_t MAX_MQTT_PAYLOAD_SIZE = 8192;
  if (len > MAX_MQTT_PAYLOAD_SIZE) {
    Serial.printf("[MQTT] Payload too large: %zu bytes (max %zu)\n", len, MAX_MQTT_PAYLOAD_SIZE);
    return;
  }

  // One line, not six: the handlers below log the topics they act on, so this
  // only needs to account for messages nothing claims.
  Serial.printf("[MQTT] Publish received: [%s] qos: %u retain: %u len: %zu\n",
                topic, properties.qos, properties.retain, len);

  // Dispatch to config/button handlers first (exact topic match). These
  // accept zero-length payloads (e.g. retained-clear for buttons) and return
  // true once a topic matches.
  if (handleCmdButton(topic, payload, len, properties.retain))
    return;
  if (handleConfigCommand(topic, payload, len, properties.retain))
    return;
  if (handleActionCommand(topic, payload, len))
    return;

  if (strcmp(topic, mqttActionTopic) != 0)
  {
    return;
  }

  if (len > 0)
  {
    // Clear the retained action so it doesn't refire on the next reconnect.
    // (AsyncMqttClient defaulted the payload; espMqttClient requires one.)
    mqttClient.publish(mqttActionTopic, 1, true, "");

    JsonDocument doc;
    DeserializationError error = deserializeJson(doc, payload, len, DeserializationOption::Filter(mqtt_filter));
    if (error)
    {
      Serial.printf("[MQTT][ERROR] JSON Deserialize error: %s\n", error.c_str());
      Serial.printf("[MQTT][ERROR] JSON: %.*s\n", len, payload);
      return;
    }

    Serial.printf("[MQTT] Deserialized json:\n");
    serializeJsonPretty(doc, Serial);
    Serial.printf("\n");
    const char *action = doc["action"];

    if (doc["refresh"].is<JsonVariant>())
    {
      int refresh = doc["refresh"].as<int>();
      Serial.printf("[MQTT][REFRESH]: %d\n", refresh);
      if (refresh > 0 && refresh < MAX_REFRESH_SEC)
      {
        setSleepDuration((uint32_t) refresh);
      }
      else
      {
        Serial.printf("[MQTT][ERROR] refresh value is out of range\n");
      }
    }

    if (strncmp("qr", action, 3) == 0)
    {
      startActivity(GuestWifi);
      return;
    }
    else if (strncmp("info", action, 5) == 0)
    {
      startActivity(Info);
      return;
    }
    else if (strncmp("hass", action, 5) == 0)
    {
      startActivity(HomeAssistant);
      return;
    }
    else if (strncmp("trmnl", action, 6) == 0)
    {
      startActivity(Trmnl);
      return;
    }
    else if (strncmp("message", action, 9) == 0)
    {
      if (!doc["message"].is<JsonVariant>())
      {
        Serial.printf("[MQTT][ERROR] message action has no message!\n");
        return;
      }
      setMessage(doc["message"]);
      startActivity(Message);
      return;
    }
    else if (strncmp("img", action, 4) == 0)
    {
      if (!doc["message"].is<JsonVariant>())
      {
        Serial.printf("[MQTT][ERROR] img action has no url message!\n");
        return;
      }
      const char *d = doc["dither"].is<const char *>() ? doc["dither"].as<const char *>() : nullptr;
      setPendingDitherOverride(parseDitherName(d));
      setMessage(doc["message"]);
      startActivity(IMG);
      return;
    }
    else if (strncmp("qrtext", action, 7) == 0)
    {
      if (!doc["message"].is<JsonVariant>())
      {
        Serial.printf("[MQTT][ERROR] qrtext action has no message!\n");
        return;
      }
      setMessage(doc["message"]);
      startActivity(QRText);
      return;
    }
    Serial.printf("[MQTT][ERROR] unable to handle action %s\n", action);
  }
}

void startMQTTTask()
{
  if (mqttTaskHandle != NULL)
  {
    Serial.printf("[MQTT] MQTT Task Already running\n");
    return;
  }

  initMqttTopics();

  Serial.printf("[MQTT] starting MQTT\n");
  mqttClient.onConnect(onMqttConnect);
  mqttClient.onDisconnect(onMqttDisconnect);
  mqttClient.onSubscribe(onMqttSubscribe);
  mqttClient.onUnsubscribe(onMqttUnsubscribe);
  mqttClient.onMessage(onMqttMessage);
  mqttClient.onPublish(onMqttPublish);

  mqtt_filter["action"] = true;
  mqtt_filter["message"] = true;
  mqtt_filter["refresh"] = true;
  mqtt_filter["dither"] = true;

  mqttClient.setClientId(plateCfg.hostname);
  mqttClient.setServer(plateCfg.mqttHost, plateCfg.mqttPort);
  if (strlen(plateCfg.mqttUser) > 0)
  {
    mqttClient.setCredentials(plateCfg.mqttUser, plateCfg.mqttPassword);
  }

  xTaskCreate(
      connectToMqtt,
      "MQTT_TASK",
      4096,
      NULL,
      MQTT_TASK_PRIORITY,
      &mqttTaskHandle);
}

void mqttStopTask()
{
  mqttKill = true;
  if (mqttTaskHandle != NULL)
  {
    Serial.println("[MQTT] Stopping and disconnecting...");
    // Stop the supervisor first so it can't race us by reconnecting.
    vTaskDelete(mqttTaskHandle);
    mqttTaskHandle = NULL;
  }

  if (mqttClient.disconnected())
    return;

  // A non-forced disconnect drains the outbox, sends the MQTT DISCONNECT, and
  // only then closes the socket — but all of that happens later, on the client
  // task. disconnect() returns as soon as the teardown is *initiated*, so we
  // have to wait for it to finish: our caller tears WiFi down immediately
  // after, and without this the DISCONNECT never reaches the wire and the
  // broker logs a keepalive timeout instead of a clean close. See issue #82.
  unsigned long start = millis();
  if (!mqttClient.disconnect())
  {
    // Not in a state where a clean disconnect is possible (e.g. still mid
    // connect). Nothing worth draining — just tear the socket down.
    mqttClient.disconnect(true);
  }
  while (!mqttClient.disconnected() && millis() - start < MQTT_DISCONNECT_TIMEOUT_MS)
    vTaskDelay(20 / portTICK_PERIOD_MS);

  if (mqttClient.disconnected())
  {
    Serial.printf("[MQTT] clean disconnect confirmed in %lums\n", millis() - start);
  }
  else
  {
    Serial.println("[MQTT][WARNING] DISCONNECT not confirmed before WiFi teardown, forcing");
    mqttClient.disconnect(true);
  }
}

void sendMQTTStatus()
{
  mqttRun = true;
}

bool mqttRunning()
{
  return mqttWaiting;
}

void sendMQTTStatusTask(void *param)
{
  while (!mqttKill)
  {
    vTaskDelay(SECOND * 2 / portTICK_PERIOD_MS);
    while (!mqttRun)
    {
      vTaskDelay(SECOND / portTICK_PERIOD_MS);
      continue;
    }
    Serial.println("[MQTT] sending status update");
    mqttWaiting = true;

    waitForMQTT();
    clearPendingAcks();
    mqttSendBootStatus(bootCount, activityCount, bootReason(), timeToSleep);
    mqttSendWiFiStatus();
#ifdef INKPLATE_HAS_TEMPERATURE
    mqttSendTempStatus();
#endif
    mqttSendBatteryStatus();

    // Hold mqttWaiting — and with it the sleep guard in sleep.cpp — until the
    // broker has ACKed every state above. The publishes are only queued at this
    // point; sleeping now would discard them.
    waitForPendingAcks(MQTT_STATUS_ACK_TIMEOUT_MS, "status update");

    mqttWaiting = false;
    mqttRun = false;
    printDebugStackSpace();
  }
  Serial.println("[MQTT] killing status task");
  vTaskDelete(NULL);
}

void startMQTTStatusTask()
{
  mqttWaiting = true;
  mqttRun = false;
  mqttKill = false;

  if (strlen(plateCfg.mqttHost) == 0)
  {
    Serial.println("[MQTT] not starting status task, MQTT host not configured");
    mqttFailed = true;
    return;
  }

  xTaskCreate(
      sendMQTTStatusTask,
      "MQTT_STAT_TASK",
      4096,
      NULL,
      MQTT_SEND_TASK_PRIORITY,
      NULL);
}
