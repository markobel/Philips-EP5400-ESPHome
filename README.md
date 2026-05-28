# ☕ Philips EP5400 (and series) ESPHome Custom Component

[![ESPHome](https://img.shields.io/badge/ESPHome-Ready-success.svg)](https://esphome.io/)
[![License: MIT](https://img.shields.io/badge/License-MIT-yellow.svg)](https://opensource.org/licenses/MIT)

A fully featured, stable custom component for ESPHome that integrates Philips Automatic Espresso Machines (tested on Series 5400) directly into Home Assistant.

This project uses an ESP32 as a "Man-in-the-Middle" (transparent bridge) between the coffee machine's Mainboard and the Display via the UART bus.

## 🌟 Why this project & Acknowledgements
A huge thanks to **DivanX10** and his [ESP-Philips-5400-Coffee-Machine repository](https://github.com/DivanX10/ESP-Philips-5400-Coffee-Machine/blob/main/README_EN.md). His work served as a massive inspiration and starting point for understanding the UART protocol. Furthermore, **the hardware wiring and cabling setup used in this project is entirely based on his excellent guide**.

**However, my specific version of the Philips 5400 did not respond to the commands and logic from the original publication.** Because of this, I had to completely rebuild the project, spending hours performing from-scratch reverse engineering on the serial bus. I had to sniff, decode, and find the correct packet values, strict timings, and the dual-counter synchronization required to make newer (or different) firmware versions of the machine work. 

If you tried the original repository and your coffee machine ignored the commands or got stuck in a boot-loop, this rebuilt component is exactly what you need!

## ✨ Features
* **Ultra-Fast Transparent Bridge**: The original display continues to work perfectly with zero lag.
* **Smart Injection (Collision Avoidance)**: Injects custom commands synchronized with the mainboard's counter, temporarily muting the display to prevent bus collisions.
* **Real-Time State Tracking**: Monitors the machine state (Off, Starting, Heating, Ready, Working).
* **Live Alerts**: Detects "Water Empty", "Waste Bin Full", "Tray Open", and "No Beans" directly from the UART payload.
* **Dynamic Recipes**: Control coffee volume, milk volume, and bean intensity directly from Home Assistant sliders/selects.
* **Hardware Fallback**: Supports a physical relay/optocoupler fallback (e.g., GPIO12) to wake up the machine from deep sleep if the UART bus is inactive.

## 🛠️ Hardware Requirements & Wiring
* 1x ESP32 (e.g., ESP32-WROOM or D1 Mini32)
* Jumper wires to intercept the UART bus (TX/RX)
* (Optional) Optocoupler/Relay connected to the machine's physical power button for deep-sleep wake-up.

### Wiring Guide
For the complete, step-by-step physical wiring guide, **please refer to [DivanX10's original wiring instructions](https://github.com/DivanX10/ESP-Philips-5400-Coffee-Machine/blob/main/README_EN.md#connection)**.

The default pins used in this ESPHome configuration are:
* **ESP32 RX (GPIO16) / TX (GPIO17)** -> Connected to the **Display**.
* **ESP32 RX (GPIO14) / TX (GPIO5)** -> Connected to the **Mainboard**.
* **ESP32 GPIO12** -> (Optional) Connected to the relay for the physical power button.
* **GND** -> Must be shared between the ESP32 and the Coffee Machine.

## 🚀 Installation

1. Copy the `components/philips_series_5400` folder into the `custom_components` (or `components`) directory of your ESPHome server.
2. Check the `examples/caffe.yaml` file for the exact ESPHome configuration. Copy the relevant parts to your node's YAML file, making sure to replace the placeholder WiFi and API credentials.
3. Flash the firmware to your ESP32.

## 📱 Home Assistant Dashboard
This repository includes a beautiful, fully dynamic custom dashboard card for Home Assistant (utilizing `button-card` and `browser_mod`). 

Check the `examples/ha_dashboard.yaml` file to copy the code.

![Dashboard Preview](images/dash_01.png)

## 🐛 Debugging & Advanced Options
To minimize network traffic and keep your Home Assistant database clean, verbose logging of the continuous UART communication is **disabled by default**. 

However, if you want to dig deeper into the protocol or find the byte codes for new recipes, this component exposes powerful diagnostic switches directly in Home Assistant:
* **Verbose Protocol Log**: Turn this on to see every single packet (including keep-alives and periodic states) flowing between the Mainboard and Display.
* **BB Diagnostic Log**: Enable this to log the raw 125-byte `BB` diagnostic packets whenever they change. This is incredibly useful for reverse-engineering unmapped warning flags, temperatures, or internal counters.
* **Sniffer Mode**: Turn this on to filter out all "background noise" (periodic packets) and ONLY log real user interactions (e.g., button presses on the physical display). *Tip: Use this to easily sniff the HEX payload of a drink you want to automate!*

## ⚠️ Disclaimer
This project is the result of hobbyist reverse engineering. I am not affiliated with Philips. Modifying your coffee machine's hardware will void your warranty and carries the risk of damaging your appliance or causing injury. **Proceed entirely at your own risk.**
