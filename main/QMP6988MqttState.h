#pragma once

// A sensor is available only after both fresh readings have been published.
// On reconnect or failure, remove retained readings before accepting new ones.
namespace QMP6988
{
    class MqttState
    {
        bool connected = false;
        bool clearPending = true;
        bool available = false;

    public:
        void connection(bool isConnected)
        {
            if (connected == isConnected) return;
            connected = isConnected;
            clearPending = true;
            available = false;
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
