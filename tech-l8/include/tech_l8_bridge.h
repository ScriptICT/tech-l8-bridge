#pragma once
// Printplaat (ESP32-C3): zenden via de hardware-UART op GPIO5, geen bit-bang.
// Moet in esphome.includes vóór tech_l8.h staan.
// Loopback (25-10-2026, tech-l8-uarttx.yaml) bevestigde dat UART-TX correct op de lijn
// komt, en de doorbraak van 25-10 dat "lijn permanent laag" (= UART-rust) werkt.
// De combinatie UART-TX + emulator tegen de L-8 is nog niet getest.
#define TECH_TX_UART
