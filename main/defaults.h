#pragma once

// Number of ms between update checks
#ifndef CHECK_FOR_UPDATES_INTERVAL
#define CHECK_FOR_UPDATES_INTERVAL 900000
#endif

// The update check's HTTPS HEAD peaks at 19-25 KB on a C3 and fails cleanly (no crash) once
// mbedTLS can't get a ~4.7 KB block; it succeeded down to 30 KB free / 9 KB largest block
// (HIL probe, 2026-10-29). Peak use plus MQTT_MIN_FREE_MEMORY keeps MQTT publishing through it.
#define UPDATE_CHECK_MIN_FREE_HEAP 40000
#define UPDATE_CHECK_MIN_MAX_ALLOC 8192

// Number of seconds to wait for a Station Wifi connection to be established
#ifndef DEFAULT_WIFI_TIMEOUT
#define DEFAULT_WIFI_TIMEOUT 60
#endif

// Number of seconds to keep up captive portal (SoftAP) before rebooting
#ifndef DEFAULT_PORTAL_TIMEOUT
#define DEFAULT_PORTAL_TIMEOUT 300
#endif

#define UPDATE_STARTED -255
#define UPDATE_COMPLETE 255


#define BLE_SCAN_INTERVAL 0x80
#define BLE_SCAN_WINDOW 0x80

#define MAX_TIME_SLOTS 64

// Define the base topic for room detection. Usually "espresense"
#define CHANNEL "espresense"

// Replace with your MQTT Broker: a hostname (mqtt://, port 1883) or a URL like mqtts://host:8883
#define DEFAULT_MQTT_HOST "mqtt.z13.org"

// Replace with your MQTT Broker user
#define DEFAULT_MQTT_USER ""

// Replace with your MQTT Broker password
#define DEFAULT_MQTT_PASSWORD ""

#define DEFAULT_HA_DISCOVERY_PREFIX "homeassistant"

// Maximum distance (in meters) to report. Devices that are calculated to be further than this distance in meters will not be reported
#define DEFAULT_MAX_DISTANCE 16

// Seconds before reporting radar/motion cleared
#define DEFAULT_DEBOUNCE_TIMEOUT 0.5

#define DEFAULT_QUERY ""
#define DEFAULT_REQUERY_MS 300000

#define DEFAULT_INCLUDE ""
#define DEFAULT_EXCLUDE ""
#define DEFAULT_KNOWN_MACS ""
#define DEFAULT_KNOWN_IRKS ""

#define DEFAULT_RX_REF_RSSI (-65)
#define DEFAULT_TX_REF_RSSI (-59)
#define DEFAULT_ABSORPTION (2.7)

#define DEFAULT_FORGET_MS 150000  // Ms to remove fingerprint after not seeing it
#define DEFAULT_SKIP_DISTANCE 0.5 // If beacon has moved less than this skip update
#define DEFAULT_SKIP_MS 5000      // Ms to skip mqtt update if no movement
#define DEFAULT_RSSI_WINDOW_MS 15000  // Rolling window for AdaptivePercentileRSSI smoothing
#define DEFAULT_MAX_DIVISOR 10    // Max times to divide the skip update interval for large movements

#define DEFAULT_COUNT_ENTER 2.0f
#define DEFAULT_COUNT_EXIT 4.0f
#define DEFAULT_COUNT_MS 10000
#define DEFAULT_COUNT_IDS ""
#ifndef BLE_AXIS
#define BLE_AXIS 0
#endif
// BLE_AXIS (off by default) grows the 32-bit BleFingerprint from 168 to 176 bytes; the
// lower caps keep each chip's fingerprint memory budget unchanged when it is enabled.
#if defined(ESP32S3)
#define DEFAULT_MAX_FINGERPRINTS (BLE_AXIS ? 143 : 150)
#elif defined(ESP32C3)
// C3: one core, WiFi + BLE; at 150 a busy room (kitchen plug) sat at ~25 KB free with an 8 KB
// largest block. 100 leaves room for the web UI and OTA.
#define DEFAULT_MAX_FINGERPRINTS (BLE_AXIS ? 95 : 100)
#elif defined(ESP32C6)
#define DEFAULT_MAX_FINGERPRINTS (BLE_AXIS ? 190 : 200)
#else
#define DEFAULT_MAX_FINGERPRINTS (BLE_AXIS ? 42 : 45)
#endif

// Receiver offset (rx_offset_rssi, added to every reading): 0 on every chip. A board that reads
// weak or strong carries its offset in its template.
#define DEFAULT_RX_OFFSET_RSSI 0

// The settings v5 replaced, for the first-boot conversion (SettingsMigration.h): the old
// subtracted rx_adj_rssi default, and v4's default I2C bus 1 pins (v4 had no C6 build).
#if defined(ESP32S3)
#define LEGACY_RX_ADJ_RSSI 20
#define V4_I2C_BUS_1_SDA 21
#define V4_I2C_BUS_1_SCL 22
#elif defined(ESP32C3)
#define LEGACY_RX_ADJ_RSSI 0
#define V4_I2C_BUS_1_SDA 19
#define V4_I2C_BUS_1_SCL 18
#elif defined(ESP32C6)
#define LEGACY_RX_ADJ_RSSI 0
#define V4_I2C_BUS_1_SDA -1
#define V4_I2C_BUS_1_SCL -1
#else
#define LEGACY_RX_ADJ_RSSI 0
#define V4_I2C_BUS_1_SDA 21
#define V4_I2C_BUS_1_SCL 22
#endif

// I2C Defaults: off unless configured. Any default pin collides with something on some board
// (RMII Ethernet, plug metering pins, the C3's USB pins, status LEDs).
#define DEFAULT_I2C_BUS_1_SDA -1
#define DEFAULT_I2C_BUS_1_SCL -1
#define DEFAULT_I2C_BUS_2_SDA -1
#define DEFAULT_I2C_BUS_2_SCL -1
#define DEFAULT_I2C_BUS_3_SDA -1
#define DEFAULT_I2C_BUS_3_SCL -1
#define DEFAULT_I2C_BUS 1

// TSL2561 Defaults
#define DEFAULT_TSL2561_I2C_GAIN "auto"

#define DEFAULT_ARDUINO_OTA false
#define DEFAULT_AUTO_UPDATE false

// Status LED for a generic devkit; other boards set theirs with a template.
#define DEFAULT_LED1_TYPE 0
#define DEFAULT_LED1_PIN 2
#define DEFAULT_LED1_CNTRL Control_Type_Status
#define DEFAULT_LED1_CNT 1

// Build-time knobs that used to be platformio.ini build flags.
#define SCAN_TASK_STACK_SIZE 3072
#define LOOP_TASK_STACK_SIZE 5120  // fleet low-water mark 1,896 left of 5,632 (S3-cdc), Nov 2026
#define MQTT_MIN_FREE_MEMORY 12192
// Largest-contiguous-block floor for the low-heap watchdog (#2309): above the 2312 byte
// allocation that failed in that report, far below a healthy node's ~100KB.
#define MIN_MAX_ALLOC_HEAP 4096

// Inbound MQTT. The largest message anything here reads is a space-separated settings list
// (known_irks, known_macs, include, ...) sent to <room>/<setting>/set; device configs are
// under 200 bytes. Bigger messages are dropped with a log line, never allocated.
#define MQTT_MAX_INBOUND_PAYLOAD 4096
#define MQTT_MAX_INBOUND_TOPIC 256

// Retained device configs (espresense/settings/+/config), packed (DeviceConfigStore.h). Every
// node holds every config in the deployment, whatever its fingerprint cap, so it's the same on
// every chip: a house shouldn't resolve an alias on one node and not the next. Sized for 50
// configs. The HIL house's 49 average 40.2 bytes (1,971 total); 2,560 holds 50 at up to 51
// bytes each (a mix 27% heavier), or about 63 at that density. Past the end a config is
// refused, with one log line, until one is deleted.
#define DEVICE_CONFIG_BYTES 2560
// Identity resolving keys from irk: configs and known_irks. Each one costs an AES-128 per
// random-address advert, so the table is small.
#define MAX_IRKS 32
// Home Assistant discovery topics tracked for the stale-config prune; past this the prune is
// skipped for that connection.
#define MAX_DISCOVERY_TOPICS 96
#define BLE_GATTC_UNRESPONSIVE_TIMEOUT_MS 2000
#if CONFIG_FREERTOS_UNICORE
#define LOOP_TASK_CORE 0
#else
#define LOOP_TASK_CORE 1
#endif
