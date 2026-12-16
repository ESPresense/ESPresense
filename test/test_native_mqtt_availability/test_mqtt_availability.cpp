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

int main(int, char**)
{
    UNITY_BEGIN();
    RUN_TEST(test_single_availability_topic);
    RUN_TEST(test_sensor_availability_is_a_flat_array);
    return UNITY_END();
}
