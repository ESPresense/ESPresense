#include <unity.h>

#include "AHTX0.h"
#include "I2C.h"
#include "Settings.h"
#include "globals.h"
#include "mqtt.h"

namespace AHTX0 {
extern bool initialized;
}

namespace {
struct Sensor {
    bool resetAck = true;
    bool calibrationAck = true;
    bool calibrationSent = false;
    int statusBeforeCalibration = 0;
    int statusAfterCalibration = 0x08;
};

Sensor sensor;

void checkSetup(Sensor response, bool initialized, bool calibrationSent = true) {
    sensor = response;
    AHTX0::initialized = false;
    AHTX0::ConnectToWifi(false);
    AHTX0::Setup();
    TEST_ASSERT_EQUAL(initialized, AHTX0::initialized);
    TEST_ASSERT_EQUAL(calibrationSent, sensor.calibrationSent);
}
}  // namespace

Logger& Logger::instance() {
    static Logger logger;
    return logger;
}

Logger& Log = Logger::instance();
std::string roomsTopic;
void Logger::print(const char*) {}

std::string Settings::string(const std::string&, const std::string&, const char*) { return {}; }
bool pub(const char*, uint8_t, bool, const char*, size_t) { return true; }
bool sendSensorDiscovery(const std::string&, const std::string&, const std::string&, const std::string&, bool) { return true; }

namespace I2C {
int busSetting(const char*, const char*, int) { return 1; }
bool started(int bus) { return bus == 1; }
bool pickAddress(const std::string&, std::initializer_list<uint8_t> allowed, uint8_t& address) {
    address = *allowed.begin();
    return true;
}

bool write(int bus, uint8_t address, const uint8_t* data, size_t length) {
    TEST_ASSERT_EQUAL(1, bus);
    TEST_ASSERT_EQUAL_HEX8(0x38, address);
    if (length == 1) {
        TEST_ASSERT_EQUAL_HEX8(0xBA, data[0]);
        return sensor.resetAck;
    }
    const uint8_t calibrate[] = {0xE1, 0x08, 0x00};
    TEST_ASSERT_EQUAL(sizeof(calibrate), length);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(calibrate, data, sizeof(calibrate));
    sensor.calibrationSent = true;
    return sensor.calibrationAck;
}

bool read(int bus, uint8_t address, uint8_t* data, size_t length) {
    TEST_ASSERT_EQUAL(1, bus);
    TEST_ASSERT_EQUAL_HEX8(0x38, address);
    TEST_ASSERT_EQUAL(1, length);
    const int status = sensor.calibrationSent ? sensor.statusAfterCalibration : sensor.statusBeforeCalibration;
    if (status < 0) return false;
    data[0] = status;
    return true;
}
}  // namespace I2C

static void calibration_ack_and_calibrated_status_initialize_sensor() {
    checkSetup(Sensor{}, true);
}

static void calibration_nack_and_calibrated_status_initialize_sensor() {
    Sensor response;
    response.calibrationAck = false;
    checkSetup(response, true);
}

static void calibration_nack_without_calibrated_status_fails_setup() {
    Sensor response;
    response.calibrationAck = false;
    response.statusAfterCalibration = 0;
    checkSetup(response, false);
}

static void status_read_failure_after_calibration_fails_setup() {
    Sensor response;
    response.statusAfterCalibration = -1;
    checkSetup(response, false);
}

static void busy_sensor_after_calibration_fails_setup() {
    Sensor response;
    response.statusAfterCalibration = 0x88;
    checkSetup(response, false);
}

static void reset_failure_skips_calibration() {
    Sensor response;
    response.resetAck = false;
    checkSetup(response, false, false);
}

static void status_read_failure_before_calibration_skips_calibration() {
    Sensor response;
    response.statusBeforeCalibration = -1;
    checkSetup(response, false, false);
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(calibration_ack_and_calibrated_status_initialize_sensor);
    RUN_TEST(calibration_nack_and_calibrated_status_initialize_sensor);
    RUN_TEST(calibration_nack_without_calibrated_status_fails_setup);
    RUN_TEST(status_read_failure_after_calibration_fails_setup);
    RUN_TEST(busy_sensor_after_calibration_fails_setup);
    RUN_TEST(reset_failure_skips_calibration);
    RUN_TEST(status_read_failure_before_calibration_skips_calibration);
    return UNITY_END();
}
