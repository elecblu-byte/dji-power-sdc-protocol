// Pin and default settings for the SDC experiment base. Defaults are for a classic ESP32 DevKit (ESP32-WROOM).
// SDC pin numbers: see docs/sdc-port-pinout.svg (station socket: 3 4 on top, 1 2 below).
#pragma once

#define FW_VERSION "0.2.0"

// ---- UART lines (3.3 V logic, connect through 1 kOhm series resistors) ----
// Line A: station TX (station -> accessory). Always an input for the ESP32.
#define PIN_LINE_A_RX 16
// Line B: accessory TX (accessory -> station).
//   sniff mode: read on PIN_LINE_B_RX, PIN_LINE_B_TX stays high-impedance
//   hv mode:    the ESP32 drives PIN_LINE_B_TX
#define PIN_LINE_B_RX 4
#define PIN_LINE_B_TX 17

// Unused dummy TX pins for the receive-only UART setups. Leave unconnected.
#define PIN_DUMMY_TX1 14
#define PIN_DUMMY_TX2 13

// ---- ID pin (SDC pin 2): resistors to SDC minus, each switched by an N-MOSFET (2N7002) ----
// -1 = not fitted
#define PIN_ID_1K 25    // 1 kOhm  -> charger / MPPT (UART)
#define PIN_ID_12K 26   // 12 kOhm -> station outputs 12 V
#define PIN_ID_18K 27   // 18 kOhm -> station outputs 24 V (reported, untested)

// ID pin voltage, direct through 1 kOhm (pin 2 is at most 3.3 V). ADC1 pin only. -1 = not fitted.
#define PIN_ID_ADC 35
#define ID_PULLUP_OHM 10000.0f   // pull-up inside the station (reported)
#define ID_PULLUP_V 3.3f

// ---- +5 V pin (SDC pin 1) ----
// Sense through 10k/10k divider. -1 = not fitted.
#define PIN_5V_ADC 39
#define V5_ADC_RATIO 2.0f
// Wake: switches 5 V from the DevKit (Schottky diode + 100 Ohm) onto SDC pin 1, e.g. with a PhotoMOS. -1 = not fitted.
#define PIN_WAKE 32
#define WAKE_PULSE_MS 1000

// ---- SDC+ voltage: divider 100k / 4.7k (up to 58.4 V). ADC1 pin only. -1 = not fitted. ----
#define PIN_SDC_ADC 34
#define SDC_ADC_RATIO 22.28f   // (100k + 4.7k) / 4.7k

// Status LED (on-board LED of most DevKits)
#define PIN_LED 2

// ---- Safety defaults ----
#define DEFAULT_MAX_DISCHARGE_A 5.0f   // hv: stop answering if the station reports more discharge current
#define STATION_TIMEOUT_MS 3000        // warn if the station stops polling
#define ARM_WINDOW_MS 30000            // "arm" is valid this long
