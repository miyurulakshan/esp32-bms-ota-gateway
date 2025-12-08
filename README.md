# ESP32 BMS OTA Gateway

**A high-integrity WiFi-to-CAN bridge designed to perform wireless firmware updates for Battery Management Systems (BMS).**

## 📖 Project Overview

This project implements a **Protocol Gateway** using the ESP32 SoC to bridge high-level TCP/IP networks (WiFi) with low-level automotive control networks (CAN bus). It enables engineers and technicians to flash BMS firmware updates Over-the-Air (OTA) via a secure web browser interface, eliminating the need for physical programming cables.

The system utilizes a **Store-and-Verify** architecture: firmware is fully buffered in the ESP32's RAM and cryptographically verified (SHA-256) before any data is sent to the target BMS, ensuring safety and reliability.

---

## 👨‍💻 Author Information

| Role | Details |
| :--- | :--- |
| **Author** | **Miyuru Lakshan** |
| **Employee ID** | **E2237** |
| **Date** | December 2025 |

---

## 🚀 Key Features

* **SoftAP Network Mode:** Operates as an independent Access Point (`ESP32_BMS_Updater`), removing dependency on external routers.
* **End-to-End Integrity:**
    * **SHA-256:** The web browser calculates a hash of the file. The ESP32 recalculates it in RAM and compares the two to detect any upload corruption.
    * **CRC-16:** Every CAN bus packet includes a custom CRC check to prevent electrical noise corruption.
* **Robust CAN Protocol:** Uses the **TWAI** driver with a custom **Stop-and-Wait ARQ** protocol (Handshake $\to$ Size $\to$ Start $\to$ Data).
* **Verbose Debugging:** Detailed packet-level logging via Serial/UART for in-depth troubleshooting.
* **Remote Reset:** "Soft Reset" functionality via the web dashboard to clear buffers and restart the system without power cycling.
* **Format Support:** Automatically handles and cleans `.txt` and `.hex` firmware input files.

---

## 🛠️ Technical Architecture

### 1. Network Layer (Ingestion)
* **Stack:** LwIP / ESP-HTTPD.
* **Protocol:** HTTP/1.1 POST.
* **Security:** WPA2-PSK (Default Password: `password123`).

### 2. Transport Layer (Transmission)
* **Driver:** ESP32 TWAI (Two-Wire Automotive Interface), compatible with ISO 11898-1 (CAN 2.0B).
* **Bitrate:** 250 kbps.
* **Flow Control:** Strict Request/Acknowledge (ACK) mechanism. The ESP32 waits for the BMS to confirm every command (Handshake, Start, Data Write) before proceeding.

---

## 🔌 Hardware Configuration

This firmware is configured for **ESP32-WROOM-32** or **ESP32-WROVER** modules.

### Pinout Mapping
| Signal | ESP32 GPIO | Description |
| :--- | :--- | :--- |
| **CAN TX** | `GPIO 32` | Connect to Transceiver TX (CTX) |
| **CAN RX** | `GPIO 35` | Connect to Transceiver RX (CRX) |
| **VCC/GND** | - | 3.3V / GND |

**Required Components:**
* ESP32 Development Board.
* 3.3V CAN Transceiver
* Target BMS with compatible Bootloader.

---

## 📦 Installation & Setup

### 1. Prerequisites
* **ESP-IDF v5.x** (Espressif IoT Development Framework).
* **Visual Studio Code** with Espressif Extension.

### 2. Build and Flash
```bash
# 1. Clone the repository
git clone <repository_url>

# 2. Configure Project (Optional)
idf.py menuconfig
# Navigate to "BMS Updater Configuration" to change WiFi SSID/Pass

# 3. Build
idf.py build

# 4. Flash (Replace COMx with your port)
idf.py -p COM3 flash monitor