#pragma once
#include <cstdint>

// A sensor is available only after both fresh readings have been published.
// On reconnect or failure, remove retained readings before accepting new ones.
namespace QMP6988
{
    // A reconnect can happen inside the MQTT publish call. Check on both sides
    // so the caller retries cleanup instead of accepting a stale generation.
    template<typename Current, typename Publish>
    bool publishIfCurrent(Current current, Publish publish, const char* topic, const char* value)
    {
        return current() && publish(topic, value) && current();
    }

    class MqttState
    {
        bool connected = false;
        bool clearPending = true;
        bool available = false;
        uint32_t generation = 0;

    public:
        // Return true when the connection changed, even between two polls.
        bool connection(bool isConnected, uint32_t currentGeneration)
        {
            if (connected == isConnected && generation == currentGeneration) return false;
            connected = isConnected;
            generation = currentGeneration;
            clearPending = true;
            available = false;
            return true;
        }

        void invalidate()
        {
            clearPending = true;
            available = false;
        }

        template<typename Publish>
        bool clearRetained(Publish publish)
        {
            if (!connected) return false;
            if (!clearPending) return true;

            if (!publish("qmp6988_status", "offline")
                || !publish("qmp6988_temperature", "")
                || !publish("qmp6988_pressure", ""))
                return false;

            clearPending = false;
            return true;
        }

        template<typename Publish>
        bool publishReading(Publish publish, const char* temperature, const char* pressure)
        {
            if (!connected || clearPending) return false;

            if (!publish("qmp6988_temperature", temperature)
                || !publish("qmp6988_pressure", pressure)
                || (!available && !publish("qmp6988_status", "online"))) {
                invalidate();
                return false;
            }

            available = true;
            return true;
        }
    };
}
