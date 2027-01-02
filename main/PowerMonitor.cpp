#include "PowerMonitor.h"

#include <atomic>
#include <cstring>
#include <string>

#ifdef SHELLY_GEN4
#include "BL0942.h"
#endif
#include "CSE7766.h"
#include "Settings.h"
#include "driver/uart.h"
#include "driver/gpio.h"
#include "globals.h"
#include "mqtt.h"
#include "string_utils.h"
#include "util.h"

// Defined in main.cpp: set once status=online has gone out.
extern bool online;

namespace PowerMonitor {
namespace {
// GPIO interrupts rather than PCNT: the ESP32-C3 in most plugs has no PCNT. Pulse rates are a
// few kHz at most (about 2.7 kHz at 3.5 kW on a BL0937).
std::atomic<uint32_t> cfPulses{0}, cf1Pulses{0};
void IRAM_ATTR onCf(void*) { cfPulses.fetch_add(1, std::memory_order_relaxed); }
void IRAM_ATTR onCf1(void*) { cf1Pulses.fetch_add(1, std::memory_order_relaxed); }

constexpr unsigned long WINDOW_MS = 2000;   // one CF1 reading per window
constexpr int WINDOWS_PER_MODE = 3;         // the first after a SEL switch is discarded (settling)
constexpr int WINDOWS_PER_PUBLISH = 5;      // 10 s
constexpr unsigned long SAVE_MS = 10 * 60 * 1000;  // energy to flash at most every 10 min
const char* const ENERGY_FILE = "/power_energy";

bool enabled = false;
bool bl0937 = true;
bool cse = false;  // CSE7766: serial frames on rxPin instead of pulses
int rxPin = -1;
constexpr uart_port_t CSE_UART = UART_NUM_1;
#ifdef SHELLY_GEN4
// The Gen4 plugs' BL0942 shares the CSE7766 path (cse is true for both), but has to be asked for
// each frame on txPin, and its counts are divided by the board's references.
bool bl0942 = false;
int txPin = UART_PIN_NO_CHANGE;
size_t frameSize = 24;
float voltageRef = 0, currentRef = 0;
bool decode(const uint8_t* f, CseReading& r) { return bl0942 ? blDecode(f, voltageRef, currentRef, r) : cseDecode(f, r); }
#else
constexpr int txPin = UART_PIN_NO_CHANGE;
constexpr size_t frameSize = 24;
bool decode(const uint8_t* f, CseReading& r) { return cseDecode(f, r); }
#endif
bool selInverted = false;
int cfPin = -1, cf1Pin = -1, selPin = -1;
float powerMult = 0, currentMult = 0, voltageMult = 0;  // per Hz (ESPHome's hlw8012 formulas)

bool currentMode = true;
int windowInMode = 0, windows = 0;
unsigned long windowStart = 0, lastSave = 0;
float power = 0, voltage = 0, current = 0;
double energyWs = 0, savedWs = 0;

// SEL picks what CF1 measures: high for current, as in ESPHome's hlw8012; sel_inverted is
// ESPHome's "inverted: true" on sel_pin (common on BL0937 plugs).
void applySel() {
    if (selPin >= 0) digitalWrite(selPin, currentMode != selInverted ? HIGH : LOW);
}

void attach(int pin, gpio_isr_t isr) {
    gpio_config_t c = {};
    c.pin_bit_mask = 1ULL << pin;
    c.mode = GPIO_MODE_INPUT;
    c.pull_up_en = GPIO_PULLUP_ENABLE;  // CF/CF1 are open-drain on some boards
    c.intr_type = GPIO_INTR_POSEDGE;
    gpio_config(&c);
    gpio_install_isr_service(0);  // ESP_ERR_INVALID_STATE if already installed; fine
    gpio_isr_handler_add((gpio_num_t)pin, isr, nullptr);
}

bool pubValue(const char* name, double v, int decimals) {
    return pub((roomsTopic + "/" + name).c_str(), 0, true, toStr(v, decimals).c_str());
}
}  // namespace

void ConnectToWifi(bool updating) {
    std::string text = Settings::json("power", "{}", "Power monitor", {{"rx", PinUse::Input},
#ifdef SHELLY_GEN4
        {"tx", PinUse::Output},
#endif
        {"cf", PinUse::Input}, {"cf1", PinUse::Input}, {"sel", PinUse::Output}});
    DynamicJsonDocument cfg(text.size() * 2 + 128);
    enabled = false;
    if (deserializeJson(cfg, text) || !cfg.is<JsonObject>()) return;
    std::string model = cfg["model"] | "";
    cse = model == "cse7766";
    rxPin = cfg["rx"] | -1;
#ifdef SHELLY_GEN4
    bl0942 = model == "bl0942";
    if (bl0942) {
        cse = true;
        frameSize = BL0942_FRAME;
        txPin = cfg["tx"] | -1;
        voltageRef = cfg["voltage_reference"] | 15883.34116f;  // ESPHome's bl0942 defaults
        currentRef = cfg["current_reference"] | 251065.6814f;
        if (txPin < 0 || voltageRef <= 0 || currentRef <= 0) return;
    }
#endif
    if (cse) {
        if (rxPin < 0) return;
        energyWs = savedWs = toFloat(Settings::slurp(ENERGY_FILE)) * 3600000.0;
        cf1Pin = rxPin;  // reports voltage and current too (see SendDiscovery)
        enabled = true;
        return;
    }
    cfPin = cfg["cf"] | -1;
    cf1Pin = cfg["cf1"] | -1;
    selPin = cfg["sel"] | -1;
    selInverted = cfg["sel_inverted"] | false;
    float divider = cfg["voltage_divider"] | 2351.0f;
    float resistor = cfg["current_resistor"] | 0.001f;
    if ((model != "bl0937" && model != "hlw8012") || cfPin < 0 || resistor <= 0) return;
    bl0937 = model == "bl0937";
    if (bl0937) {
        const float vref = 1.218f;
        powerMult = vref * vref * divider / resistor / 1721506.0f;
        currentMult = vref / resistor / 94638.0f;
        voltageMult = vref * divider / 15397.0f;
    } else {
        const float vref = 2.43f, fosc = 3579000.0f;
        powerMult = vref * vref * divider / resistor * 64.0f / 24.0f / fosc;
        currentMult = vref / resistor * 512.0f / 24.0f / fosc;
        voltageMult = vref * divider * 256.0f / fosc;
    }
    energyWs = savedWs = toFloat(Settings::slurp(ENERGY_FILE)) * 3600000.0;
    enabled = true;
}

// Serial frame state: a sliding window of frameSize bytes over the stream, and per-window sums.
uint8_t frameBuf[24];
size_t frameLen = 0;
double sumV = 0, sumI = 0, sumP = 0;
int frames = 0;
int32_t lastCf = -1;  // chip's 16-bit pulse counter at the previous frame; -1 before the first

void setupCse() {
    uart_config_t c = {};
    c.baud_rate = 4800;
    c.data_bits = UART_DATA_8_BITS;
    c.parity = UART_PARITY_EVEN;
    c.stop_bits = UART_STOP_BITS_1;
    c.flow_ctrl = UART_HW_FLOWCTRL_DISABLE;
    c.source_clk = UART_SCLK_DEFAULT;
#ifdef SHELLY_GEN4
    if (bl0942) {
        c.baud_rate = 9600;
        c.parity = UART_PARITY_DISABLE;
    }
#endif
    if (uart_driver_install(CSE_UART, 256, 0, 0, nullptr, 0) != ESP_OK || uart_param_config(CSE_UART, &c) != ESP_OK
        || uart_set_pin(CSE_UART, txPin, rxPin, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE) != ESP_OK) {
        Log.println("Power: CSE7766 UART setup failed");
        enabled = false;
    }
#ifdef SHELLY_GEN4
    if (enabled && bl0942) {
        gpio_pullup_en((gpio_num_t)rxPin);  // the BL0942's TX needs it
        uart_write_bytes(CSE_UART, BL0942_RESET, sizeof(BL0942_RESET));
    }
#endif
}

// Drain the UART; every valid frame adds to this window's sums and to energy.
void readCse() {
    uint8_t b;
    while (uart_read_bytes(CSE_UART, &b, 1, 0) == 1) {
        if (frameLen == frameSize) {
            memmove(frameBuf, frameBuf + 1, frameSize - 1);
            frameLen--;
        }
        frameBuf[frameLen++] = b;
        CseReading r;
        if (frameLen < frameSize || !decode(frameBuf, r)) continue;
        frameLen = 0;
        sumV += r.voltage;
        sumI += r.current;
        sumP += r.power;
        frames++;
        if (lastCf >= 0) energyWs += (uint16_t)(r.cfPulses - lastCf) * r.joulesPerPulse;
        lastCf = r.cfPulses;
    }
}

void Setup() {
    if (!enabled) return;
    windowStart = lastSave = millis();
    if (cse) {
        setupCse();
        return;
    }
    if (selPin >= 0) {
        applySel();
        pinMode(selPin, OUTPUT);
    }
    attach(cfPin, onCf);
    if (cf1Pin >= 0) attach(cf1Pin, onCf1);
    windowStart = lastSave = millis();
}

void Loop() {
    if (!enabled) return;
    if (cse) readCse();
    unsigned long now = millis();
    unsigned long dt = now - windowStart;
    if (dt < WINDOW_MS) return;
    windowStart = now;
    double secs = dt / 1000.0;

    if (cse) {
        if (frames) {
            voltage = sumV / frames;
            current = sumI / frames;
            power = sumP / frames;
        } else {
            voltage = current = power = 0;  // no frames: unplugged chip or wrong pin
        }
        sumV = sumI = sumP = 0;
        frames = 0;
#ifdef SHELLY_GEN4
        if (bl0942) uart_write_bytes(CSE_UART, BL0942_REQUEST, sizeof(BL0942_REQUEST));
#endif
    } else {
    uint32_t cf = cfPulses.exchange(0), cf1 = cf1Pulses.exchange(0);
    power = cf / secs * powerMult;
    energyWs += cf * powerMult;
    if (windowInMode++ > 0) {  // skip the settling window
        if (currentMode)
            current = cf1 / secs * currentMult;
        else
            voltage = cf1 / secs * voltageMult;
    }
    if (selPin >= 0 && windowInMode >= WINDOWS_PER_MODE) {
        currentMode = !currentMode;
        windowInMode = 0;
        applySel();
    }
    }

    if (++windows % WINDOWS_PER_PUBLISH == 0 && online) {
        pubValue("power", power, 1);
        if (cf1Pin >= 0) {
            pubValue("voltage", voltage, 1);
            pubValue("current", current, 3);
        }
        pubValue("energy", energyWs / 3600000.0, 3);
    }
    if (now - lastSave >= SAVE_MS && energyWs != savedWs) {
        lastSave = now;
        savedWs = energyWs;
        Settings::spurt(ENERGY_FILE, toStr(energyWs / 3600000.0, 4));
    }
}

// Sensors this configuration doesn't have are cleaned up by Mqtt::PruneStaleDiscovery.
bool SendDiscovery() {
    if (!enabled) return true;
    bool cf1 = cf1Pin >= 0;
    return sendSensorDiscovery("Power", EC_NONE, "power", "W")
        && (!cf1 || sendSensorDiscovery("Voltage", EC_NONE, "voltage", "V"))
        && (!cf1 || sendSensorDiscovery("Current", EC_NONE, "current", "A"))
        && sendSensorDiscovery("Energy", EC_NONE, "energy", "kWh");
}
}  // namespace PowerMonitor
