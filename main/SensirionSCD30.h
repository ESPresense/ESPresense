#pragma once
#ifdef SENSORS
namespace SensirionSCD30 {
void ConnectToWifi(bool updating);
void SerialReport();
bool SendDiscovery();
void Setup();
void Loop();
}  // namespace SensirionSCD30
#endif
