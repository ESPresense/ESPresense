#include <unity.h>
#include <ArduinoJson.h>

#include "MqttDiscoveryAvailability.h"

void test_single_availability_topic()
{
    DynamicJsonDocument doc(256);
    setSensorAvailability(doc, "");

    TEST_ASSERT_EQUAL_STRING("~/status", doc["avty_t"].as<const char*>());
    TEST_ASSERT_TRUE(doc["avty"].isNull());
    TEST_ASSERT_TRUE(doc["avty_mode"].isNull());
}

void test_sensor_availability_is_a_flat_array()
{
    DynamicJsonDocument doc(256);
    setSensorAvailability(doc, "~/qmp6988_status");

    TEST_ASSERT_FALSE(doc.overflowed());
    TEST_ASSERT_TRUE(doc["avty_t"].isNull());
    TEST_ASSERT_EQUAL_STRING("all", doc["avty_mode"].as<const char*>());
    JsonArray availability = doc["avty"].as<JsonArray>();
    TEST_ASSERT_EQUAL_UINT32(2, availability.size());
    TEST_ASSERT_TRUE(availability[0].is<JsonObject>());
    TEST_ASSERT_TRUE(availability[1].is<JsonObject>());
    TEST_ASSERT_EQUAL_STRING("~/status", availability[0]["t"].as<const char*>());
    TEST_ASSERT_EQUAL_STRING("~/qmp6988_status", availability[1]["t"].as<const char*>());

    char json[256];
    serializeJson(doc, json, sizeof(json));
    TEST_ASSERT_EQUAL_STRING(
        R"json({"avty":[{"t":"~/status"},{"t":"~/qmp6988_status"}],"avty_mode":"all"})json",
        json);
}

void test_long_room_discovery_capacity()
{
    DynamicJsonDocument doc(DISCOVERY_JSON_CAPACITY);
    const std::string room(80, 'r');
    doc["dev"]["ids"][0] = "espresense_abcdef";
    doc["dev"]["cns"][0][0] = "mac";
    doc["dev"]["cns"][0][1] = "aa:bb:cc:dd:ee:ff";
    doc["dev"]["name"] = "ESPresense " + room;
    doc["dev"]["sa"] = room;
    doc["dev"]["sw"] = std::string(80, 'v');
    doc["dev"]["mf"] = "ESPresense (esp32s3-cdc)";
    doc["dev"]["cu"] = "http://192.168.100.100";
    doc["dev"]["mdl"] = std::string(80, 'b');
    doc["dev"]["hw"] = "ESP32-S3";
    doc["~"] = "espresense/rooms/" + room;
    doc["name"] = "QMP6988 Temperature";
    doc["uniq_id"] = "espresense_abcdef_qmp6988_temperature";
    setSensorAvailability(doc, "~/qmp6988_status");
    doc["stat_t"] = "~/qmp6988_temperature";
    doc["unit_of_meas"] = "°C";
    doc["dev_cla"] = "temperature";
    doc["frc_upd"] = false;
    TEST_ASSERT_TRUE(discoveryComplete(doc));
    TEST_ASSERT_EQUAL_STRING("~/qmp6988_temperature", doc["stat_t"].as<const char*>());

    DynamicJsonDocument tooSmall(32);
    tooSmall["key"] = std::string(100, 'x');
    TEST_ASSERT_FALSE(discoveryComplete(tooSmall));
}

int main(int, char**)
{
    UNITY_BEGIN();
    RUN_TEST(test_single_availability_topic);
    RUN_TEST(test_sensor_availability_is_a_flat_array);
    RUN_TEST(test_long_room_discovery_capacity);
    return UNITY_END();
}
