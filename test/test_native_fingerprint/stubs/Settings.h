#pragma once
// The settings BleFingerprintCollection::ConnectToWifi reads; the test supplies the values.
#include <string>

namespace Settings {
std::string string(const std::string &name, const std::string &init = "", const char *label = "");
long integer(const std::string &name, long min, long max, long init = 0, const char *label = "");
float floating(const std::string &name, long min, long max, float init = 0, const char *label = "");
}  // namespace Settings
bool spurt(const std::string &fn, const std::string &content);
