# ESPresense

![GitHub release (latest by date)](https://img.shields.io/github/v/release/ESPresense/ESPresense)
![GitHub all releases](https://img.shields.io/github/downloads/ESPresense/ESPresense/total)
[![.github/workflows/main.yml](https://github.com/ESPresense/ESPresense/actions/workflows/build.yml/badge.svg)](https://github.com/ESPresense/ESPresense/actions/workflows/build.yml)


An ESP32 based presence detection node for use with the [Home Assistant](https://www.home-assistant.io/) [`mqtt_room` component](https://www.home-assistant.io/components/sensor.mqtt_room/) or [ESPresense-companion](https://github.com/ESPresense/ESPresense-companion) for indoor positioning

**Documentation:** https://espresense.com/

**Building:** [building](./BUILDING.md).

**Release Notes:** [changelog](./CHANGELOG.md).

**Sensirion SCD30:** In the node's Hardware page, select the wired hardware I2C bus under SCD30 and save. The sensor uses address `0x61`. Supported targets are ESP32-C3, ESP32-C6 and ESP32-S3. The original ESP32 hardware controller cannot accommodate the longest SCD30 clock stretch. Home Assistant MQTT discovery exposes separate CO₂ (ppm), temperature (°C), and humidity (%) entities.
# trigger CI
