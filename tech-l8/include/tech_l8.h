#pragma once
// Helpers voor het TECH RS-protocol
#include <string>
#include <vector>
#include "esphome/components/uart/uart.h"
#include "esphome/core/hal.h"
#include "esphome/core/helpers.h"
#include "driver/gpio.h"
#include "esphome/core/log.h"

// Zendlijn naar de L-8 (GPIO27 -> transistor -> bruin). GPIO hoog = transistor aan = lijn 0 V = mark (bit 1).
// De UART-TX staat op een losse pin (GPIO33) en dient alleen nog voor de >>>-log van uart_debug.
static bool tech_tx_release_idle = false;  // true: in rust lijn loslaten (2 ms-truc), false: permanent 0 V
static uint32_t tech_tx_gap_us = 0;        // extra rust tussen bytes

#ifdef TECH_TX_UART
// Hardware-UART-TX, geen bit-bang: diagnosevariant (tech-l8-uarttx.yaml) en de printplaat (tech_l8_bridge.h).
inline void tech_tx_idle() {}
inline void tech_tx_setup() {}
inline void tech_tx_frame(esphome::uart::UARTComponent *uart, const std::vector<uint8_t> &frame) {
  uart->write_array(frame);
}
#else
static const gpio_num_t TECH_TX_PIN = GPIO_NUM_27;

inline void tech_tx_idle() { gpio_set_level(TECH_TX_PIN, tech_tx_release_idle ? 0 : 1); }

inline void tech_tx_setup() {
  gpio_reset_pin(TECH_TX_PIN);
  gpio_set_direction(TECH_TX_PIN, GPIO_MODE_INPUT_OUTPUT);  // INPUT erbij voor terugleesdiagnose
  tech_tx_idle();
}

// 9600 8N1 bit-bang. Interrupts alleen per byte uit, zodat wifi blijft lopen.
// Diagnose: telt tijdens het zenden de niveauwisselingen op GPIO27 (zelf) en GPIO26 (RX via transistor).
inline void tech_tx_bitbang(const std::vector<uint8_t> &frame) {
  static const gpio_num_t RX_PIN = GPIO_NUM_26;
  uint32_t start = esphome::micros();
  uint32_t tx_edges = 0, rx_edges = 0, set_ones = 0;
  int last_tx = gpio_get_level(TECH_TX_PIN), last_rx = gpio_get_level(RX_PIN);
  int rx_before = last_rx;
  gpio_set_level(TECH_TX_PIN, 1);
  esphome::delayMicroseconds(2000);  // minstens 2 ms mark voor het eerste startbit
  for (uint8_t b : frame) {
    {
      esphome::InterruptLock lock;
      uint32_t t0 = esphome::micros();
      for (int bit = 0; bit < 10; bit++) {
        int level = bit == 0 ? 0 : bit == 9 ? 1 : (b >> (bit - 1)) & 1;
        gpio_set_level(TECH_TX_PIN, level);
        set_ones += level;
        while ((uint32_t) (esphome::micros() - t0) < (uint32_t) ((bit + 1) * 104167 / 1000)) {
          int t = gpio_get_level(TECH_TX_PIN), r = gpio_get_level(RX_PIN);
          if (t != last_tx) { tx_edges++; last_tx = t; }
          if (r != last_rx) { rx_edges++; last_rx = r; }
        }
      }
    }
    if (tech_tx_gap_us)
      esphome::delayMicroseconds(tech_tx_gap_us);
  }
  esphome::delayMicroseconds(200);
  tech_tx_idle();
  ESP_LOGI("tech_tx", "bit-bang %u bytes in %u us; enen gezet %u; wissels GPIO27 %u, GPIO26 %u; GPIO26 voor %d na %d",
           (unsigned) frame.size(), (unsigned) (esphome::micros() - start), (unsigned) set_ones,
           (unsigned) tx_edges, (unsigned) rx_edges, rx_before, gpio_get_level(RX_PIN));
}

// Verstuur op de bus en spiegel naar de UART voor de log.
inline void tech_tx_frame(esphome::uart::UARTComponent *uart, const std::vector<uint8_t> &frame) {
  tech_tx_bitbang(frame);
  uart->write_array(frame);
}
#endif

// CRC16 (poly 0x8408 reflected, init 0xFFFF) over alle bytes voor de 02 18-marker
inline uint16_t tech_crc(const std::vector<uint8_t> &data) {
  uint16_t crc = 0xFFFF;
  for (uint8_t b : data) {
    crc ^= b;
    for (int i = 0; i < 8; i++)
      crc = (crc & 1) ? (crc >> 1) ^ 0x8408 : (crc >> 1);
  }
  return crc;
}

// Poll van de L-8 naar de internetmodule: 02 26 FF F4 17 88 ...
inline bool tech_is_poll(const std::vector<uint8_t> &b) {
  return b.size() >= 6 && b[0] == 0x02 && b[1] == 0x26 && b[2] == 0xFF && b[3] == 0xF4 && b[4] == 0x17 &&
         b[5] == 0x88;
}

// Verstuur 02 26 + <hex payload> + 02 18 + CRC. Payload bevat adres en commando's, bijv. "0000".
inline void tech_send(esphome::uart::UARTComponent *uart, const std::string &hex) {
  std::vector<uint8_t> frame = {0x02, 0x26};
  std::string digits;
  for (char c : hex)
    if (isxdigit((unsigned char) c))
      digits += c;
  for (size_t i = 0; i + 1 < digits.size(); i += 2)
    frame.push_back((uint8_t) strtol(digits.substr(i, 2).c_str(), nullptr, 16));
  uint16_t crc = tech_crc(frame);
  frame.push_back(0x02);
  frame.push_back(0x18);
  frame.push_back(crc >> 8);
  frame.push_back(crc & 0xFF);
  tech_tx_frame(uart, frame);
}
