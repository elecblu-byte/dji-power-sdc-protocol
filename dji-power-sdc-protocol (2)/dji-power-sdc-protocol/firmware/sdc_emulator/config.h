// Pin and default settings for the SDC emulator. Defaults are for a classic ESP32 DevKit (ESP32-WROOM).
#pragma once

#define FW_VERSION "0.1.0"

// Line A: station TX (station -> accessory). Always an input for the ESP32.
#define PIN_LINE_A_RX 16

// Line B: accessory TX (accessory -> station).
//   Sniff mode:   read on PIN_LINE_B_RX, PIN_LINE_B_TX stays high-impedance.
//   Charger mode: the ESP32 drives PIN_LINE_B_TX.
// Wire both pins to line B (see firmware README).
#define PIN_LINE_B_RX 4
#define PIN_LINE_B_TX 17

// Unused dummy TX pins for the receive-only UART setups. Leave unconnected.
#define PIN_DUMMY_TX1 14
#define PIN_DUMMY_TX2 13

// Optional: voltage divider from SDC+ (100k / 4.7k). ADC1 pin only (32..39). -1 = not fitted.
#define PIN_SDC_ADC 34
#define SDC_ADC_RATIO 22.28f   // (100k + 4.7k) / 4.7k

// Optional: PhotoMOS relay that puts the 12 kOhm ID resistor across the ID contacts (12 V mode). -1 = not fitted.
#define PIN_ID_RELAY 25

// Status LED (on-board LED of most DevKits)
#define PIN_LED 2

// Safety defaults
#define DEFAULT_MAX_DISCHARGE_A 5.0f   // stop answering if the station reports more discharge current than this
#define STATION_TIMEOUT_MS 3000        // warn if the station stops polling
