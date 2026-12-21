#pragma once
//
// Emulatie van de TECH-internetmodule (ST-505) op de RS-poort van een TECH-regelaar.
//
// Eigen implementatie, geschreven vanuit eigen metingen
// (eigen metingen en logs van de L-8; het protocol zelf is een feitelijk gegeven).
//
// Opbouw:
//   proto::   constanten, CRC en hulpfuncties voor het bytenformaat
//   Frame     een gedecodeerd frame (adres + blokken)
//   FrameDecoder  zet een bytestroom om in frames
//   TextRx    zet losse berichtfragmenten van de regelaar samen tot één tekst
//   Record    één regel uit een <SU|..>, <MU|..> of <MI|..> bericht
//   Emulator  de gespreksstatus: wat wordt wanneer teruggestuurd
//
#ifndef ST505_TESTING
#include "esphome/core/component.h"
#include "esphome/core/log.h"
#include "esphome/core/hal.h"
#include "esphome/components/uart/uart.h"
#endif

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <functional>
#include <string>
#include <vector>

namespace tech_st505 {

static const char *const TAG = "st505";

// ───────────────────────────── byteformaat ─────────────────────────────
namespace proto {

constexpr uint16_t TAG_CTRL = 0x0400;    // blok met het bericht van/naar de regelaar
constexpr uint16_t TAG_MODULE = 0x1788;  // routeblok van/naar de internetmodule
constexpr uint16_t ADDR_BUS = 0xFFF4;    // gewoon verkeer regelaar <-> module
constexpr uint16_t ADDR_ACK = 0x0000;    // bevestigingsframe
constexpr uint16_t XFER_MODULE = 0x0050;  // transfer met gegevens van de module
constexpr uint16_t XFER_CTRL = 0x0049;    // transfer met gegevens van de regelaar

constexpr size_t MAX_FRAME = 1024;  // grotere frames behandelen we als ruis
constexpr size_t MAX_CHUNK = 128;   // maximale payload per berichtfragment

// CRC-16/MCRF4XX: begin 0xFFFF, gespiegeld polynoom 0x8408, geen eindbewerking.
inline uint16_t crc16(const uint8_t *data, size_t len) {
  uint16_t crc = 0xFFFF;
  while (len--) {
    crc ^= *data++;
    for (int bit = 0; bit < 8; bit++)
      crc = (crc & 1) ? (uint16_t) ((crc >> 1) ^ 0x8408) : (uint16_t) (crc >> 1);
  }
  return crc;
}

inline uint16_t be16(const uint8_t *p) { return (uint16_t) ((p[0] << 8) | p[1]); }
inline void put_be16(std::vector<uint8_t> &v, uint16_t x) {
  v.push_back((uint8_t) (x >> 8));
  v.push_back((uint8_t) (x & 0xFF));
}
// Een blok (kop van 4 bytes + inhoud) wordt aangevuld tot een veelvoud van 4 bytes.
inline size_t block_span(size_t content_len) { return (4 + content_len + 3) & ~(size_t) 3; }

inline std::string hex(const uint8_t *d, size_t n) {
  static const char digits[] = "0123456789ABCDEF";
  std::string s(n * 2, '0');
  for (size_t i = 0; i < n; i++) {
    s[2 * i] = digits[d[i] >> 4];
    s[2 * i + 1] = digits[d[i] & 0x0F];
  }
  return s;
}

}  // namespace proto

struct Block {
  uint16_t tag = 0;
  uint16_t declared_len = 0;  // lengte volgens de kop (kan afwijken bij een leeg routeblok)
  std::vector<uint8_t> data;
};

struct Frame {
  uint16_t addr = 0;
  std::vector<Block> blocks;
  std::vector<uint8_t> raw;  // volledige bytes, inclusief kop en CRC
  uint8_t empty_routes = 0;  // aantal lege routeblokken in dit frame
  size_t payload_end() const { return raw.size() - 4; }
};

// ───────────────────── bytestroom → frames ─────────────────────
// Een frame is: 02 26 <adres 2> <blokken> 02 18 <crc 2>. Een blok is: <tag 2> <lengte 2> <inhoud>
// <opvulling met nullen>. Omdat de eindmarker 02 18 op een blokgrens staat, is het frame
// te herkennen door de blokken één voor één over te slaan.
class FrameDecoder {
 public:
  uint32_t crc_errors = 0;

  void clear() { this->buf_.clear(); }
  bool idle() const { return this->buf_.empty(); }

  // Geeft true als met deze byte een compleet, correct frame is binnengekomen.
  bool push(uint8_t b, Frame &out) {
    if (this->buf_.empty()) {
      if (b == 0x02)
        this->buf_.push_back(b);
      return false;
    }
    if (this->buf_.size() == 1 && b != 0x26) {
      this->buf_.clear();
      if (b == 0x02)
        this->buf_.push_back(b);
      return false;
    }
    this->buf_.push_back(b);
    if (this->buf_.size() > proto::MAX_FRAME) {
      this->drop_first();
      return false;
    }
    return this->try_complete(out);
  }

  // Bepaalt de inhoudslengte van het blok op positie pos. Een vastgelopen L-8 stuurt soms een
  // routeblok (tag 0400) met een lengte maar zonder inhoud: daarna begint direct het
  // berichtblok 1788. Zo'n blok tellen we als leeg. Geeft -1 als er nog bytes ontbreken.
  static int content_len(const uint8_t *p, size_t avail, size_t pos) {
    if (pos + 4 > avail)
      return -1;
    uint16_t tag = proto::be16(p + pos), len = proto::be16(p + pos + 2);
    if (tag == proto::TAG_CTRL && len > 0) {
      if (pos + 6 > avail)
        return -1;
      if (proto::be16(p + pos + 4) == proto::TAG_MODULE)
        return 0;
    }
    return len;
  }

  // Splitst de blokken uit een (reeds gecontroleerd) frame.
  void split_blocks(Frame &f) {
    const uint8_t *p = f.raw.data();
    size_t end = f.payload_end();
    f.addr = proto::be16(p + 2);
    f.blocks.clear();
    f.empty_routes = 0;
    size_t pos = 4;
    while (pos + 4 <= end) {
      int len = content_len(p, f.raw.size(), pos);
      if (len < 0)
        break;
      Block blk;
      blk.tag = proto::be16(p + pos);
      blk.declared_len = proto::be16(p + pos + 2);
      if (len == 0 && blk.declared_len != 0)
        f.empty_routes++;
      if (pos + 4 + (size_t) len > end)
        break;
      blk.data.assign(p + pos + 4, p + pos + 4 + len);
      f.blocks.push_back(std::move(blk));
      pos += proto::block_span((size_t) len);
    }
  }

 private:
  std::vector<uint8_t> buf_;

  void drop_first() {
    this->buf_.erase(this->buf_.begin());
    // Zoek de volgende mogelijke frameaanvang.
    while (!this->buf_.empty()) {
      if (this->buf_[0] == 0x02 && (this->buf_.size() == 1 || this->buf_[1] == 0x26))
        return;
      this->buf_.erase(this->buf_.begin());
    }
  }

  bool try_complete(Frame &out) {
    const uint8_t *p = this->buf_.data();
    size_t have = this->buf_.size();
    if (have < 8)
      return false;
    size_t pos = 4;
    for (;;) {
      if (pos + 2 > have)
        return false;
      if (p[pos] == 0x02 && p[pos + 1] == 0x18) {
        if (pos + 4 > have)
          return false;
        uint16_t got = proto::be16(p + pos + 2);
        uint16_t want = proto::crc16(p, pos);
        if (got == want) {
          out.raw.assign(this->buf_.begin(), this->buf_.begin() + pos + 4);
          this->buf_.erase(this->buf_.begin(), this->buf_.begin() + pos + 4);
          this->realign();
          this->split_blocks(out);
          return true;
        }
        this->crc_errors++;
        ESP_LOGW(TAG, "CRC-fout: ontvangen %04X, berekend %04X", got, want);
        this->drop_first();
        return false;
      }
      int len = content_len(p, have, pos);
      if (len < 0)
        return false;
      pos += proto::block_span((size_t) len);
      if (pos > proto::MAX_FRAME) {
        this->drop_first();
        return false;
      }
    }
  }

  // Na een compleet frame: gooi bytes weg tot de volgende frameaanvang.
  void realign() {
    while (!this->buf_.empty()) {
      if (this->buf_[0] == 0x02 && (this->buf_.size() == 1 || this->buf_[1] == 0x26))
        return;
      this->buf_.erase(this->buf_.begin());
    }
  }
};

// ───────────────────── regel uit een tekstbericht ─────────────────────
// Velden zijn door komma's gescheiden; veld 0 is het registernummer, veld 1 het type.
struct Record {
  uint16_t id = 0;
  uint16_t type = 0;
  std::vector<std::string> f;

  bool has(size_t i) const { return i < this->f.size(); }

  // Veld als getal. Lijsten ("{0;0;0}") en verwijzingen ("^3203") worden afgekapt.
  float num(size_t i, float def = NAN) const {
    if (!this->has(i))
      return def;
    const std::string &s = this->f[i];
    std::string head = s.substr(0, s.find_first_of("{^"));
    if (head.empty())
      return def;
    char *stop = nullptr;
    float v = strtof(head.c_str(), &stop);
    return stop == head.c_str() ? def : v;
  }
  // Temperatuur in graden. De regelaar meldt -2030 (of lager) voor een niet-aangesloten
  // voeler; dat geven we terug als NAN zodat Home Assistant "onbekend" toont.
  float temp(size_t i) const {
    float v = this->num(i);
    return (std::isnan(v) || v <= -2000.0f) ? NAN : v / 10.0f;
  }
  // Tekstveld zonder omringende aanhalingstekens.
  std::string str(size_t i) const {
    if (!this->has(i))
      return "";
    const std::string &s = this->f[i];
    if (s.size() >= 2 && s.front() == '"' && s.back() == '"')
      return s.substr(1, s.size() - 2);
    return s;
  }
  bool flag(size_t i) const { return this->num(i, 0) == 1; }
  // Voor registers waar 0 "actief" betekent.
  bool iflag(size_t i) const { return this->num(i, 1) == 0; }
  // Registernummer uit een verwijzing als "^3203"; 0 als die ontbreekt.
  uint16_t ref(size_t i) const {
    if (!this->has(i))
      return 0;
    size_t caret = this->f[i].find('^');
    return caret == std::string::npos ? 0 : (uint16_t) atoi(this->f[i].c_str() + caret + 1);
  }
  std::string line() const {
    std::string s;
    for (size_t i = 0; i < this->f.size(); i++)
      s += (i ? "," : "") + this->f[i];
    return s;
  }
};

inline std::vector<std::string> split(const std::string &s, char sep) {
  std::vector<std::string> out(1);
  for (char c : s) {
    if (c == sep)
      out.emplace_back();
    else
      out.back() += c;
  }
  return out;
}

// ───────────────────── de emulator ─────────────────────
class Emulator {
 public:
  // ── instellingen ──
  void set_uart(esphome::uart::UARTComponent *u) { this->uart_ = u; }
  void set_de_pin(esphome::GPIOPin *p) { this->de_ = p; }
  void set_module_id(uint32_t id) {
    for (int i = 0; i < 4; i++)
      this->mod_id_[i] = (uint8_t) (id >> (24 - 8 * i));
    this->mod_id_set_ = true;
  }
  void set_mac(const uint8_t mac[6]) { memcpy(this->mac_, mac, 6); }
  void set_ip(uint8_t a, uint8_t b, uint8_t c, uint8_t d) { set4(this->ip_, a, b, c, d); }
  void set_mask(uint8_t a, uint8_t b, uint8_t c, uint8_t d) { set4(this->mask_, a, b, c, d); }
  void set_gw(uint8_t a, uint8_t b, uint8_t c, uint8_t d) { set4(this->gw_, a, b, c, d); }
  void set_dns(uint8_t a, uint8_t b, uint8_t c, uint8_t d) { set4(this->dns_, a, b, c, d); }
  // Interval (ms) tussen leesopdrachten aan de regelaar.
  void set_read_interval(uint32_t ms) { this->read_interval_ = ms; }
  void set_dump(bool d) { this->dump_ = d; }
  // Noodstand: antwoord alleen met een leeg bevestigingsframe.
  void set_ack_only(bool a) { this->ack_only_ = a; }
  // Wacht zoveel ms met antwoorden (het referentiegedrag antwoordde pas na > 100 ms).
  void set_tx_delay(uint32_t ms) { this->tx_delay_ = ms; }
  // Eigen zendfunctie (bijv. bit-bang); zonder wordt de UART gebruikt.
  std::function<void(const std::vector<uint8_t> &)> tx_hook;

  // ── callbacks ──
  std::function<void(const std::string &, const std::string &)> on_message;  // soort, tekst
  std::function<void(const std::string &, const Record &)> on_record;
  std::function<void(bool)> on_link;
  // Registerframes van andere adressen: register, waarde, context (laatst gezette 0x16EF).
  std::function<void(uint16_t, uint16_t, uint8_t)> on_reg;

  // ── tellers en toestand ──
  uint32_t rx_frames = 0;
  uint32_t rx_legacy = 0;
  uint32_t tx_frames = 0;
  uint32_t crc_errors = 0;
  uint32_t empty_routes = 0;
  bool linked = false;   // de regelaar stuurt met routeblok, dus ziet ons
  bool init_ok = false;  // de regelaar heeft na de aanmelding gegevens gestuurd

  void loop() {
    if (this->uart_ == nullptr)
      return;
    if (!this->started_) {
      this->started_ = true;
      this->queue_init();
    }
    uint32_t now = esphome::millis();
    if (!this->delayed_.empty() && (int32_t) (now - this->delayed_at_) >= 0) {
      std::vector<uint8_t> f;
      f.swap(this->delayed_);
      this->transmit(f);
    }
    uint8_t b;
    while (this->uart_->available() && this->uart_->read_byte(&b))
      this->feed(b);
    now = esphome::millis();
    if (!this->decoder_.idle() && now - this->last_byte_ > 300)
      this->decoder_.clear();
    if (this->linked && now - this->last_ctrl_ > 15000) {
      this->linked = false;
      this->init_ok = false;
      this->rx_.open = false;
      this->queue_init();
      if (this->on_link)
        this->on_link(false);
      ESP_LOGW(TAG, "Geen frames meer van de regelaar - verbinding verbroken");
    }
  }

  // Opnieuw aanmelden: eerst twee korte berichten, dan het registratieblok.
  void queue_init() {
    this->outbox_.clear();
    this->outbox_.push_back({0x03, 0x01, 0x00});
    this->outbox_.push_back({0x03, 0x01});
    this->queue_transfer(this->registration_data(), proto::XFER_MODULE);
    this->phase_ = Phase::Register;
  }

  // Zet een eigen transfer (aankondiging + fragmenten + einde) of, met raw=true, één los
  // bericht achter de lopende wachtrij.
  void queue_custom(uint16_t type, const std::vector<uint8_t> &payload, bool raw) {
    if (raw)
      this->outbox_.push_back(payload);
    else
      this->queue_transfer(payload, type);
    ESP_LOGI(TAG, "Test: %s type %04X, %u bytes in wachtrij", raw ? "bericht" : "transfer",
             (unsigned) type, (unsigned) payload.size());
  }

  // Verwerk één ontvangen byte.
  void feed(uint8_t b) {
    this->last_byte_ = esphome::millis();
    Frame f;
    if (this->decoder_.push(b, f)) {
      this->crc_errors = this->decoder_.crc_errors;
      this->on_frame(f);
    }
    this->crc_errors = this->decoder_.crc_errors;
  }

 protected:
  enum class Phase { Register, NetZero, NetReal, Run };

  // Berichtfragmenten van de regelaar die tot één tekst worden samengevoegd.
  struct TextRx {
    bool open = false;
    uint16_t bytes = 0;  // aantal ontvangen tekstbytes in deze transfer
    uint8_t state = 0;   // 0 = niets, 1 = bezig, 3 = laatste fragment
    std::vector<uint8_t> text;
    void reset() {
      open = false;
      bytes = 0;
      state = 0;
      text.clear();
    }
  };

  static void set4(uint8_t *dst, uint8_t a, uint8_t b, uint8_t c, uint8_t d) {
    dst[0] = a;
    dst[1] = b;
    dst[2] = c;
    dst[3] = d;
  }

  // ── ontvangst ──
  void on_frame(const Frame &f) {
    if (this->dump_)
      ESP_LOGD(TAG, "RX %s", proto::hex(f.raw.data(), f.raw.size()).c_str());
    bool no_payload = f.payload_end() <= 4;

    if (f.addr == proto::ADDR_ACK && no_payload)
      return;
    // Frames met een ander adres zijn geen gesprek met ons (de regelaar praat met een paneel of
    // andere module). We lezen ze mee maar zenden nooit, om niet door andermans verkeer te storen.
    if (f.addr != proto::ADDR_BUS) {
      this->on_register_frame(f);
      return;
    }
    if (no_payload)
      return;
    // Echo van ons eigen frame herkennen we aan de exacte inhoud.
    if (f.raw == this->last_tx_ && esphome::millis() - this->last_tx_time_ < 500)
      return;

    if (f.empty_routes) {
      this->empty_routes += f.empty_routes;
      if (this->empty_routes == f.empty_routes || this->empty_routes % 100 < f.empty_routes)
        ESP_LOGW(TAG, "Leeg routeblok van de regelaar (%u keer)", (unsigned) this->empty_routes);
    }

    this->rx_frames++;
    this->last_ctrl_ = esphome::millis();

    if (f.blocks.size() < 2) {
      // De regelaar ziet ons niet: hij stuurt een frame zonder routeblok.
      if (this->linked) {
        this->linked = false;
        if (this->on_link)
          this->on_link(false);
      }
      // Begint het frame met de modulestag (kale poll), dan antwoorden we met een
      // foutbevestiging; elk ander frame zonder route krijgt de aanmeldopdracht.
      if (proto::be16(f.raw.data() + 4) == proto::TAG_MODULE)
        this->send_error_ack();
      else
        this->send_start_request();
      return;
    }

    if (!this->linked) {
      this->linked = true;
      if (this->on_link)
        this->on_link(true);
      ESP_LOGI(TAG, "Regelaar ziet de module - verbinding tot stand gekomen");
    }

    const std::vector<uint8_t> &msg = f.blocks.back().data;
    bool short_route = false, transfer_done = false;
    if (msg.size() >= 2) {
      uint16_t op = proto::be16(msg.data());
      if (op == 0x0101 && msg.size() >= 8) {
        short_route = true;
        uint16_t type = proto::be16(msg.data() + 4);
        if (type == proto::XFER_CTRL) {
          this->rx_.reset();
          this->rx_.open = true;
          ESP_LOGD(TAG, "Regelaar kondigt %u bytes aan", (unsigned) proto::be16(msg.data() + 6));
        }
      } else if (op == 0x0301 && this->rx_.open) {
        size_t n = msg.size() - 2;
        this->rx_.bytes = (uint16_t) (this->rx_.bytes + n);
        this->rx_.state = 1;
        bool closes = (n == 0);
        for (size_t k = 2; k < msg.size(); k++) {
          this->rx_.text.push_back(msg[k]);
          if (msg[k] == '>')
            closes = true;
        }
        if (closes) {
          this->rx_.state = 3;
          transfer_done = true;
        }
      }
    }

    this->answer(short_route);

    if (transfer_done) {
      std::string text(this->rx_.text.begin(), this->rx_.text.end());
      this->rx_.reset();
      this->deliver(text);
    }
  }

  // Registerframes: reeks van paren (register, waarde). Register 0x16EF kiest de context
  // waarvoor de volgende paren gelden.
  void on_register_frame(const Frame &f) {
    this->rx_legacy++;
    this->last_ctrl_ = esphome::millis();
    uint8_t ctx = 0;
    for (size_t i = 4; i + 4 <= f.payload_end(); i += 4) {
      uint16_t reg = proto::be16(f.raw.data() + i), val = proto::be16(f.raw.data() + i + 2);
      if (reg == 0x16EF)
        ctx = (uint8_t) val;
      if (this->on_reg)
        this->on_reg(reg, val, ctx);
    }
  }

  // Een compleet tekstbericht: <SOORT|versie|n|record|record|...>
  void deliver(const std::string &raw_text) {
    size_t open = raw_text.find('<'), close = raw_text.rfind('>');
    if (open == std::string::npos || close == std::string::npos || close <= open)
      return;
    std::string body = raw_text.substr(open + 1, close - open - 1);
    std::vector<std::string> parts = split(body, '|');
    if (!this->init_ok) {
      this->init_ok = true;
      ESP_LOGI(TAG, "Aanmelding afgerond - gegevens komen binnen");
    }
    ESP_LOGI(TAG, "<%s> %u tekens", parts[0].c_str(), (unsigned) body.size());
    for (size_t p = 0; p < body.size(); p += 180)
      ESP_LOGI(TAG, "  %s", body.substr(p, 180).c_str());

    if (this->on_message)
      this->on_message(parts[0], body);
    if (!this->on_record)
      return;
    for (size_t k = 3; k < parts.size(); k++) {
      Record r;
      r.f = split(parts[k], ',');
      if (r.f.size() < 2)
        continue;
      r.id = (uint16_t) atoi(r.f[0].c_str());
      r.type = (uint16_t) atoi(r.f[1].c_str());
      this->on_record(parts[0], r);
    }
  }

  // ── antwoorden ──
  void answer(bool short_route) {
    if (this->ack_only_) {
      this->send_ack();
      return;
    }
    if (this->outbox_.empty())
      this->refill_outbox();
    if (this->outbox_.empty()) {
      this->send_message({0x03, 0x02}, short_route);  // keepalive
      return;
    }
    std::vector<uint8_t> m = std::move(this->outbox_.front());
    this->outbox_.pop_front();
    this->send_message(m, short_route);
  }

  // Wanneer de wachtrij leeg is: eerst de netwerkparameters, daarna periodiek een leesopdracht.
  void refill_outbox() {
    switch (this->phase_) {
      case Phase::Register:
        if (this->init_ok) {
          this->queue_transfer(this->net_data(false), proto::XFER_MODULE);
          this->phase_ = Phase::NetZero;
        }
        break;
      case Phase::NetZero:
        this->queue_transfer(this->net_data(true), proto::XFER_MODULE);
        this->phase_ = Phase::NetReal;
        break;
      case Phase::NetReal:
        this->phase_ = Phase::Run;
        this->last_read_ = 0;
        break;
      case Phase::Run:
        // Niet midden in een transfer van de regelaar beginnen.
        if (!this->rx_.open) {
          uint32_t now = esphome::millis();
          if (now - this->last_read_ >= this->read_interval_) {
            this->last_read_ = now;
            this->queue_transfer({0x03, 0x1E, 0x00, 0x01}, proto::XFER_MODULE);  // leesopdracht
          }
        }
        break;
    }
  }

  // Aankondiging (0101 0000 <type> <lengte>), fragmenten (0301 <data>) en een leeg slotfragment.
  void queue_transfer(const std::vector<uint8_t> &payload, uint16_t type) {
    std::vector<uint8_t> announce = {0x01, 0x01, 0x00, 0x00};
    proto::put_be16(announce, type);
    proto::put_be16(announce, (uint16_t) payload.size());
    this->outbox_.push_back(announce);
    for (size_t pos = 0; pos < payload.size(); pos += proto::MAX_CHUNK) {
      size_t n = std::min(proto::MAX_CHUNK, payload.size() - pos);
      std::vector<uint8_t> chunk = {0x03, 0x01};
      chunk.insert(chunk.end(), payload.begin() + pos, payload.begin() + pos + n);
      this->outbox_.push_back(std::move(chunk));
    }
    this->outbox_.push_back({0x03, 0x01});
  }

  // ── frames opbouwen en zenden ──
  static void put_block(std::vector<uint8_t> &out, uint16_t tag, const uint8_t *data, size_t len) {
    proto::put_be16(out, tag);
    proto::put_be16(out, (uint16_t) len);
    out.insert(out.end(), data, data + len);
    while (out.size() % 4)
      out.push_back(0);
  }

  void send_message(const std::vector<uint8_t> &msg, bool short_route) {
    std::vector<uint8_t> f = {0x02, 0x26, 0xFF, 0xF4};
    if (short_route) {
      const uint8_t route[4] = {0x02, 0x01, 0xFF, 0xFF};
      put_block(f, proto::TAG_MODULE, route, sizeof route);
    } else {
      const uint8_t route[6] = {0x04, (uint8_t) (this->rx_.bytes >> 8), (uint8_t) this->rx_.bytes,
                                this->rx_.state, 0xFF, 0xFF};
      put_block(f, proto::TAG_MODULE, route, sizeof route);
    }
    put_block(f, proto::TAG_CTRL, msg.data(), msg.size());
    this->send_frame(f);
  }

  // Aanmeldopdracht aan een regelaar die ons nog niet ziet.
  void send_start_request() {
    const uint8_t m[8] = {0x01, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01};
    std::vector<uint8_t> f = {0x02, 0x26, 0xFF, 0xF4};
    put_block(f, proto::TAG_CTRL, m, sizeof m);
    this->send_frame(f);
  }

  // Antwoord op een kale poll: wist de communicatiefout in de regelaar.
  void send_error_ack() { this->send_frame({0x02, 0x26, 0xFF, 0xF4, 0x17, 0x88, 0x01, 0x01}); }

  void send_ack() { this->send_frame({0x02, 0x26, 0x00, 0x00}); }

  // Voegt eindmarker en CRC toe en zendt (eventueel vertraagd).
  void send_frame(std::vector<uint8_t> f) {
    uint16_t crc = proto::crc16(f.data(), f.size());
    f.push_back(0x02);
    f.push_back(0x18);
    proto::put_be16(f, crc);
    if (this->tx_delay_ > 0) {
      this->delayed_ = std::move(f);
      this->delayed_at_ = esphome::millis() + this->tx_delay_;
    } else {
      this->transmit(f);
    }
  }

  void transmit(const std::vector<uint8_t> &f) {
    if (this->tx_hook) {
      this->tx_hook(f);
    } else if (this->de_ != nullptr) {
      // RS485: zenderichting aan tot de laatste byte de lijn uit is.
      this->de_->digital_write(true);
      this->uart_->write_array(f.data(), f.size());
      this->uart_->flush();
      this->de_->digital_write(false);
    } else {
      this->uart_->write_array(f.data(), f.size());
    }
    this->tx_frames++;
    this->last_tx_ = f;
    this->last_tx_time_ = esphome::millis();
    if (this->dump_)
      ESP_LOGD(TAG, "TX %s", proto::hex(f.data(), f.size()).c_str());
  }

  // ── gegevens waarmee de module zich bekendmaakt ──
  // Elk item: <lengte = 2 + n> <id laag> <id hoog> <n bytes waarde>.
  static void add_item(std::vector<uint8_t> &p, uint16_t id, const uint8_t *v, size_t n) {
    p.push_back((uint8_t) (2 + n));
    p.push_back((uint8_t) id);
    p.push_back((uint8_t) (id >> 8));
    p.insert(p.end(), v, v + n);
  }
  static void add_item_le(std::vector<uint8_t> &p, uint16_t id, uint32_t v, size_t n) {
    uint8_t b[4] = {(uint8_t) v, (uint8_t) (v >> 8), (uint8_t) (v >> 16), (uint8_t) (v >> 24)};
    add_item(p, id, b, n);
  }

  const uint8_t *module_id() {
    if (!this->mod_id_set_) {
      this->mod_id_[0] = 0x43;
      memcpy(this->mod_id_ + 1, this->mac_ + 3, 3);
    }
    return this->mod_id_;
  }

  std::vector<uint8_t> registration_data() {
    std::vector<uint8_t> p;
    const uint8_t zeros[4] = {0, 0, 0, 0};
    const uint8_t version[2] = {0x13, 0x12};
    uint8_t hw[8] = {0};
    memcpy(hw, this->mac_, 6);
    add_item(p, 0x0015, version, 2);
    add_item(p, 0x0014, hw, 8);
    add_item_le(p, 0x0028, 6, 4);
    add_item_le(p, 0x002A, 505, 4);  // apparaattype: ST-505
    add_item_le(p, 0x001E, 1, 1);
    add_item(p, 0x002B, this->module_id(), 4);
    add_item_le(p, 0x0001, 1, 1);
    add_item(p, 0x0002, zeros, 4);  // adressen volgen pas in de tweede ronde
    add_item(p, 0x0003, zeros, 4);
    add_item(p, 0x0004, zeros, 4);
    add_item(p, 0x0005, this->dns_, 4);
    add_item_le(p, 0x000A, 1, 1);
    return p;  // 77 bytes
  }

  std::vector<uint8_t> net_data(bool real) {
    std::vector<uint8_t> p;
    const uint8_t zeros[4] = {0, 0, 0, 0};
    add_item(p, 0x0002, real ? this->ip_ : zeros, 4);
    add_item(p, 0x0003, real ? this->mask_ : zeros, 4);
    add_item(p, 0x0004, real ? this->gw_ : zeros, 4);
    return p;  // 21 bytes
  }

  // ── toestand ──
  esphome::uart::UARTComponent *uart_{nullptr};
  esphome::GPIOPin *de_{nullptr};
  FrameDecoder decoder_;
  TextRx rx_;
  Phase phase_{Phase::Register};
  std::deque<std::vector<uint8_t>> outbox_;
  std::vector<uint8_t> last_tx_, delayed_;
  uint32_t last_tx_time_{0}, delayed_at_{0}, last_byte_{0}, last_ctrl_{0}, last_read_{0};
  uint32_t read_interval_{2000}, tx_delay_{0};
  bool dump_{false}, ack_only_{false}, started_{false}, mod_id_set_{false};

  uint8_t mac_[6] = {0xDE, 0x74, 0x4E, 0x09, 0x53, 0x37};
  uint8_t mod_id_[4] = {0x43, 0x09, 0x53, 0x37};
  uint8_t ip_[4] = {192, 168, 0, 111};
  uint8_t mask_[4] = {255, 255, 255, 0};
  uint8_t gw_[4] = {192, 168, 0, 1};
  uint8_t dns_[4] = {8, 8, 8, 8};
};

inline Emulator &emu() {
  static Emulator e;
  return e;
}

}  // namespace tech_st505
