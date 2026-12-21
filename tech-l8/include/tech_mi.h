#pragma once
// Generiek lezen/schrijven van installateursmenu-instellingen (MI-records) van de L-8.
// Lezen: MI-record <id>,<ouder>,<type>,<zichtbaar>,<tekst>,?,?,<waarde>,... -> waarde = veld 7.
// Schrijven: transfer type 0x0049 met "<X|0.0.1|<id>,<waarde>>" (getest 13-11-2026).
// Een schrijfopdracht is pas klaar als de L-8 een MI-record met de nieuwe waarde terugstuurt;
// anders na 30 s opnieuw, max 10 pogingen (vlak na een herstart negeert de L-8 schrijfopdrachten een tijd).
#include <climits>
#include <cstdio>
#include <map>
#include <string>
#include <vector>
#include "tech_st505.h"

namespace tech_mi {

static const char *const TAG = "mi";

struct Item {
  int last = INT_MIN;                // laatst ontvangen waarde
  int pend = INT_MIN;                // openstaande schrijfopdracht
  uint32_t at = 0;
  int tries = 0;
};

inline std::map<int, Item> &items() {
  static std::map<int, Item> m;
  return m;
}

// Aanroepen voor elk record uit een <MI>-bericht. Alleen instellingen (type 1-3, 10, 11) hebben een waarde.
inline void on_record(const tech_st505::Record &r) {
  int type = (int) r.num(2, -1);
  if (!((type >= 1 && type <= 3) || type == 10 || type == 11))
    return;
  float v = r.num(7);
  if (std::isnan(v))
    return;
  Item &item = items()[(int) r.id];
  item.last = (int) v;
  if (item.pend != INT_MIN && item.pend == item.last) {
    ESP_LOGI(TAG, "MI %d = %d bevestigd door L-8", (int) r.id, item.last);
    item.pend = INT_MIN;
  }
}

inline bool has(int id) {
  auto it = items().find(id);
  return it != items().end() && it->second.last != INT_MIN;
}
inline int get(int id) { return has(id) ? items()[id].last : 0; }

// Voor template-entiteiten: waarde of leeg (= onbekend) zolang niets ontvangen is.
inline esphome::optional<float> number(int id, float scale) {
  if (!has(id))
    return {};
  return get(id) / scale;
}
inline esphome::optional<bool> boolean(int id) {
  if (!has(id))
    return {};
  return get(id) != 0;
}

inline void send(int id, int value) {
  char buf[40];
  snprintf(buf, sizeof(buf), "<X|0.0.1|%d,%d>", id, value);
  ESP_LOGI(TAG, "Schrijf %s", buf);
  std::vector<uint8_t> p(buf, buf + strlen(buf));
  tech_st505::emu().queue_custom(0x0049, p, false);
}

// Vanuit een HA-entiteit: nieuwe waarde aanvragen. De verzending gebeurt in tick().
inline void request(int id, int value) {
  Item &item = items()[id];
  item.pend = value;
  item.tries = 0;
  item.at = 0;
}

// Elke paar seconden aanroepen.
inline void tick(bool linked) {
  for (auto &kv : items()) {
    Item &item = kv.second;
    if (item.pend == INT_MIN)
      continue;
    if (item.tries > 0 && millis() - item.at < 30000)
      continue;
    if (item.tries >= 10) {
      ESP_LOGW(TAG, "MI %d = %d niet bevestigd na 10 pogingen, opgegeven", kv.first, item.pend);
      item.pend = INT_MIN;
      continue;
    }
    if (!linked)
      continue;
    send(kv.first, item.pend);
    item.at = millis();
    item.tries++;
    return;  // één per keer, de L-8 verwerkt transfers na elkaar
  }
}

}  // namespace tech_mi
