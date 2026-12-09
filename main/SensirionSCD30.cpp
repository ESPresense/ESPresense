#ifdef SENSORS
#include "SensirionSCD30.h"

#include <atomic>
#include <cmath>
#include <cstring>

#include "I2C.h"
#include "driver/i2c_master.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "globals.h"
#include "mqtt.h"

namespace SensirionSCD30 {
namespace {
constexpr uint8_t ADDRESS = 0x61;
constexpr unsigned long POLL_MS = 2000;
constexpr unsigned long WARMUP_MS = 30000;
constexpr unsigned long REPORT_MS = 60000;
int bus;
i2c_master_dev_handle_t device;
constexpr int TRANSFER_TIMEOUT_MS = 250;
enum class Phase { Disabled, Starting, Idle, Busy, ReadyReply, MeasurementReply, Sample };
enum class Request : uint32_t { Poll = 1, ReadReady, ReadMeasurement };
std::atomic<Phase> phase{Phase::Disabled};
TaskHandle_t worker;
// The worker writes these before publishing the corresponding phase to Loop().
int64_t replyAfterUs;
uint8_t frame[18];
bool reported;
unsigned long startedAt;
unsigned long lastPoll;
unsigned long lastReport;

uint8_t crc(const uint8_t* word) {
    uint8_t result = 0xff;
    for (int i = 0; i < 2; ++i) {
        result ^= word[i];
        for (int bit = 0; bit < 8; ++bit)
            result = (result & 0x80) ? (result << 1) ^ 0x31 : result << 1;
    }
    return result;
}

bool command(uint16_t code) {
    const uint8_t bytes[] = {static_cast<uint8_t>(code >> 8), static_cast<uint8_t>(code)};
    return i2c_master_transmit(device, bytes, sizeof(bytes), TRANSFER_TIMEOUT_MS) == ESP_OK;
}

bool readWords(uint8_t* bytes, size_t size) {
    if (i2c_master_receive(device, bytes, size, TRANSFER_TIMEOUT_MS) != ESP_OK) return false;
    for (size_t i = 0; i < size; i += 3)
        if (crc(bytes + i) != bytes[i + 2]) return false;
    return true;
}

float decode(const uint8_t* value) {
    const uint32_t bits = (uint32_t(value[0]) << 24) | (uint32_t(value[1]) << 16) | (uint32_t(value[3]) << 8) | value[4];
    float result;
    static_assert(sizeof(result) == sizeof(bits));
    std::memcpy(&result, &bits, sizeof(result));
    return result;
}
// SCD30 interface description, p. 4: leave >3 ms between the command STOP and read START.
void requestReply(uint16_t code, Phase reply) {
    if (!command(code)) {
        phase = Phase::Idle;
        return;
    }
    replyAfterUs = esp_timer_get_time() + 4000;
    phase = reply;
}

void runSensor(void*) {
    command(0x0104);  // Stop any measurement left running across an ESP restart.
    uint8_t start[] = {0x00, 0x10, 0x00, 0x00, 0x00};  // pressure compensation disabled
    start[4] = crc(start + 2);
    if (i2c_master_transmit(device, start, sizeof(start), TRANSFER_TIMEOUT_MS) != ESP_OK) {
        Log.println("[SCD30] Start failed; check wiring and I2C bus");
        phase = Phase::Disabled;
        vTaskDelete(nullptr);
        return;
    }
    startedAt = lastPoll = millis();
    phase = Phase::Idle;
    for (;;) {
        uint32_t request;
        if (xTaskNotifyWait(0, UINT32_MAX, &request, portMAX_DELAY) != pdTRUE) continue;
        switch (static_cast<Request>(request)) {
            case Request::Poll:
                requestReply(0x0202, Phase::ReadyReply);
                break;
            case Request::ReadReady: {
                uint8_t ready[3];
                if (readWords(ready, sizeof(ready)) && ready[0] == 0 && ready[1] == 1)
                    requestReply(0x0300, Phase::MeasurementReply);
                else
                    phase = Phase::Idle;
                break;
            }
            case Request::ReadMeasurement:
                phase = readWords(frame, sizeof(frame)) ? Phase::Sample : Phase::Idle;
                break;
        }
    }
}

void submit(Request request) {
    phase = Phase::Busy;
    xTaskNotify(worker, static_cast<uint32_t>(request), eSetValueWithOverwrite);
}
}  // namespace

void ConnectToWifi(bool) {
    bus = I2C::busSetting("SCD30_I2c_Bus");
}

void Setup() {
    if (!bus || !I2C::started(bus)) return;
#if CONFIG_IDF_TARGET_ESP32
    Log.println("[SCD30] The original ESP32 cannot support the required clock stretch");
    return;
#endif
    i2c_master_bus_handle_t controller;
    if (i2c_master_get_bus_handle(bus - 1, &controller) != ESP_OK) return;
    i2c_device_config_t config = {};
    config.dev_addr_length = I2C_ADDR_BIT_LEN_7;
    config.device_address = ADDRESS;
    config.scl_speed_hz = 50000;
    // The SCD30 can hold SCL low for 150 ms. The classic ESP32 cannot wait that long.
    config.scl_wait_us = 150000;
    if (!device && i2c_master_bus_add_device(controller, &config, &device) != ESP_OK) {
        Log.println("[SCD30] Could not configure I2C device");
        return;
    }
    phase = Phase::Starting;
    if (xTaskCreate(runSensor, "scd30", 3072, nullptr, 1, &worker) != pdPASS) {
        phase = Phase::Disabled;
        Log.println("[SCD30] Could not start sensor task");
    }
}

void SerialReport() {
    if (bus != 0) Log.printf("SCD30:        on bus %d\n", bus);
}

void Loop() {
    const auto current = phase.load();
    const auto now = millis();
    switch (current) {
        case Phase::Idle:
            if (now - lastPoll >= POLL_MS) {
                lastPoll = now;
                submit(Request::Poll);
            }
            return;
        case Phase::ReadyReply:
            if (esp_timer_get_time() >= replyAfterUs) submit(Request::ReadReady);
            return;
        case Phase::MeasurementReply:
            if (esp_timer_get_time() >= replyAfterUs) submit(Request::ReadMeasurement);
            return;
        case Phase::Sample:
            phase = Phase::Idle;
            break;
        default:
            return;
    }
    // Consume samples even between reports so the next report uses a fresh reading.
    if (now - startedAt < WARMUP_MS || (reported && now - lastReport < REPORT_MS)) return;

    const float co2 = decode(frame);
    const float temperature = decode(frame + 6);
    const float humidity = decode(frame + 12);
    if (!std::isfinite(co2) || !std::isfinite(temperature) || !std::isfinite(humidity)) return;

    pub((roomsTopic + "/scd30_co2").c_str(), 0, 1, toStr(co2).c_str());
    pub((roomsTopic + "/scd30_temperature").c_str(), 0, 1, toStr(temperature).c_str());
    pub((roomsTopic + "/scd30_humidity").c_str(), 0, 1, toStr(humidity).c_str());
    lastReport = now;
    reported = true;
}

bool SendDiscovery() {
    const auto current = phase.load();
    if (current == Phase::Starting) return false;
    if (current == Phase::Disabled) return true;
    return sendSensorDiscovery("SCD30 CO2", EC_NONE, "carbon_dioxide", "ppm") &&
           sendSensorDiscovery("SCD30 Temperature", EC_NONE, "temperature", "°C") &&
           sendSensorDiscovery("SCD30 Humidity", EC_NONE, "humidity", "%");
}
}  // namespace SensirionSCD30
#endif
