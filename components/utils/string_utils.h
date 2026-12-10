#pragma once
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>

std::string slugify(const std::string& text);
std::string kebabify(const std::string& text);
// kebabify() into out[0..cap), no NUL added. Returns the length the result needs; if that is more
// than cap, out holds only the first cap characters. Allocates nothing.
size_t kebabifyInto(std::string_view text, char* out, size_t cap);
std::string hexStr(const uint8_t* data, int len);
std::string hexStr(const char* data, int len);
std::string hexStr(const std::string& s);
std::string hexStrRev(const uint8_t* data, int len);
std::string hexStrRev(const char* data, int len);
std::string hexStrRev(const std::string& s);
bool hextostr(const std::string& hexStr, uint8_t* output, size_t len);
// Does s start with any of the space-separated prefixes, ignoring ASCII case? Allocates nothing.
bool prefixExists(std::string_view prefixes, std::string_view s);
