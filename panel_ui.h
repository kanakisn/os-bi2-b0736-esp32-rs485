#pragma once
// Screen-side table for basement-panel.yaml: the fan coils it shows, and the
// Home Assistant entities that carry their state.
//
// The panel talks to NO fan coil directly. Every value comes from Home
// Assistant (homeassistant sensors on the climate entities) and every command
// goes back through HA as a climate.* action. So this table is the whole
// mapping between a row on the screen and a coil in the house.

#include <array>
#include <cmath>
#include <string>

#include <lvgl.h>

#include "esphome/components/sensor/sensor.h"
#include "esphome/components/text_sensor/text_sensor.h"
#include "esphome/core/hal.h"
#include "esphome/core/log.h"

namespace panel {

struct Coil {
  const char *entity;  // climate.* entity id in HA
  const char *label;   // shown on the screen
  bool fan_only;       // offers hvac_mode fan_only (olimpia_fancoil does; olimpia_b0736 does not)
  esphome::text_sensor::TextSensor *mode = nullptr;    // entity state: off/cool/heat/fan_only/auto
  esphome::text_sensor::TextSensor *action = nullptr;  // attribute hvac_action
  esphome::text_sensor::TextSensor *fan = nullptr;     // attribute fan_mode
  esphome::sensor::Sensor *current = nullptr;          // attribute current_temperature
  esphome::sensor::Sensor *target = nullptr;           // attribute temperature
  // Repaints this coil's card on the basement tile, if it has one (bound in
  // on_boot). Called from refresh_c<i> after the list row is repainted.
  void (*card)() = nullptr;
  // Repaints everything showing this coil (refresh_c<i>). Bound in on_boot.
  void (*refresh)() = nullptr;

  // ---- a command in flight ----
  // Set when a command goes to HA, cleared when HA reports the coil in the
  // asked-for state. While anything is pending the coil's controls are
  // locked, so taps can't pile up behind a slow round trip.
  std::string pend_mode;      // hvac_mode asked for, "" = none
  std::string pend_fan;       // fan_mode asked for, "" = none
  float pend_sp = NAN;        // setpoint asked for, NAN = none
  uint32_t pend_since = 0;    // millis() of the first pending command, 0 = idle
  uint32_t failed_at = 0;     // millis() of the last timeout, 0 = none
};

static const int N = 7;

inline std::array<Coil, N> &coils() {
  static std::array<Coil, N> c{{
      {"climate.master_bedroom_fcu_fan_coils", "Master bedroom", false},
      {"climate.guest_room_fcu_fan_coils", "Guest room", false},
      {"climate.first_floor_fcu_fan_coils", "First floor", false},
      {"climate.loft_fcu_fan_coil", "Loft", true},
      {"climate.basement_fcu_1_fan_coil", "Basement 1", true},
      // The T-CAN485 board (olimpia.yaml, not on this branch). Its node is
      // still named olimpia-sniffer - a copy-paste leftover - hence the id.
      {"climate.olimpia_sniffer_fan_coils", "Living room", false},
      {"climate.basement_fcu_2_fan_coil", "Basement 2", true},
  }};
  return c;
}

inline std::string text(esphome::text_sensor::TextSensor *t) {
  return (t != nullptr && t->has_state()) ? t->state : std::string();
}

inline float num(esphome::sensor::Sensor *s) {
  return (s != nullptr && s->has_state()) ? s->state : NAN;
}

// HA reports "unavailable" when the coil's own ESPHome node is down.
inline bool available(const Coil &c) {
  std::string m = text(c.mode);
  return !m.empty() && m != "unavailable" && m != "unknown";
}

// One accent per mode - the same palette as the loft screen. Off is RED so a
// switched-off coil stands out; offline is a neutral grey (the row also says
// "Offline"), so the two are never confused.
static const uint32_t COLOR_OFF = 0xE53935;
static const uint32_t COLOR_OFFLINE = 0x6B7480;

// ---- commands in flight ----
// A command not confirmed within PENDING_TIMEOUT_MS is dropped and the coil
// shows "No response" for FAILED_SHOW_MS. The screen always draws the coil's
// REAL state, so dropping the pending marks is all the "revert" there is.
static const uint32_t PENDING_TIMEOUT_MS = 10000;
static const uint32_t FAILED_SHOW_MS = 6000;
static const uint32_t COLOR_PENDING = 0xF2B233;
static const uint32_t COLOR_STATUS = 0x7D8794;

inline bool busy(const Coil &c) { return c.pend_since != 0; }
inline bool failed(const Coil &c) {
  return c.failed_at != 0 && esphome::millis() - c.failed_at < FAILED_SHOW_MS;
}

inline void begin_(Coil &c) {
  if (c.pend_since == 0)
    c.pend_since = esphome::millis() | 1;  // never 0, which means idle
  c.failed_at = 0;
}

// Marks a mode change as in flight. False = don't send: the coil is already
// busy, or already in that mode (HA would report no change, so it would only
// end in a false "No response").
inline bool begin_mode(Coil &c, const std::string &m) {
  if (busy(c) || text(c.mode) == m)
    return false;
  c.pend_mode = m;
  begin_(c);
  return true;
}

inline bool begin_fan(Coil &c, const std::string &f) {
  if (busy(c) || text(c.fan) == f)
    return false;
  c.pend_fan = f;
  begin_(c);
  return true;
}

// The setpoint is not refused for busy: -/+ are locked while busy, so an edit
// only reaches here when it began before a mode tap - it must still go out.
inline bool begin_setpoint(Coil &c, float sp) {
  if (std::isnan(sp) || std::fabs(num(c.target) - sp) < 0.05f)
    return false;
  c.pend_sp = sp;
  begin_(c);
  return true;
}

// Called on every HA update: clears what HA now confirms.
inline void settle(Coil &c) {
  if (!busy(c))
    return;
  if (!c.pend_mode.empty() && text(c.mode) == c.pend_mode)
    c.pend_mode.clear();
  if (!c.pend_fan.empty() && text(c.fan) == c.pend_fan)
    c.pend_fan.clear();
  if (!std::isnan(c.pend_sp) && std::fabs(num(c.target) - c.pend_sp) < 0.05f)
    c.pend_sp = NAN;
  if (c.pend_mode.empty() && c.pend_fan.empty() && std::isnan(c.pend_sp)) {
    ESP_LOGI("panel", "%s: confirmed in %u ms", c.label, (unsigned) (esphome::millis() - c.pend_since));
    c.pend_since = 0;
  }
}

// Once a second. True when the coil needs a repaint: a command timed out, or
// the "No response" notice has run its time.
inline bool expire(Coil &c, uint32_t now) {
  if (busy(c) && now - c.pend_since >= PENDING_TIMEOUT_MS) {
    ESP_LOGW("panel", "%s: no confirmation after %u ms (mode '%s', fan '%s', setpoint %.1f)", c.label,
             (unsigned) (now - c.pend_since), c.pend_mode.c_str(), c.pend_fan.c_str(), c.pend_sp);
    c.pend_mode.clear();
    c.pend_fan.clear();
    c.pend_sp = NAN;
    c.pend_since = 0;
    c.failed_at = now | 1;
    return true;
  }
  if (c.failed_at != 0 && now - c.failed_at >= FAILED_SHOW_MS) {
    c.failed_at = 0;
    return true;
  }
  return false;
}

inline uint32_t status_color(const Coil &c, uint32_t normal) {
  if (failed(c))
    return COLOR_OFF;
  if (busy(c))
    return COLOR_PENDING;
  return normal;
}

// One control button while a command may be in flight: greyed out, and
// ignoring taps, while locked. No outline or frame - the spinner next to the
// status says "sending" (an amber outline was tried and read as clutter).
inline void lock_btn(lv_obj_t *o, bool disabled) {
  if (disabled)
    lv_obj_add_state(o, LV_STATE_DISABLED);
  else
    lv_obj_remove_state(o, LV_STATE_DISABLED);
}

// A mode button: checked = the coil's real mode; disabled = a command is in
// flight (all but the tapped one), or the coil can't do it (fan-only on the
// B0736 coils). The tapped one stays at full strength so it reads as "this".
inline void mode_btn(lv_obj_t *o, const Coil &c, const char *m, bool supported = true) {
  bool on = text(c.mode) == m;
  if (on) lv_obj_add_state(o, LV_STATE_CHECKED);
  else lv_obj_remove_state(o, LV_STATE_CHECKED);
  lock_btn(o, !supported || (busy(c) && c.pend_mode != m));
}

inline void fan_btn(lv_obj_t *o, const Coil &c, const char *f) {
  bool on = text(c.fan) == f;
  if (on) lv_obj_add_state(o, LV_STATE_CHECKED);
  else lv_obj_remove_state(o, LV_STATE_CHECKED);
  lock_btn(o, busy(c) && c.pend_fan != f);
}

// The spinner that stands in for the status text while a command is in flight.
inline void spinner(lv_obj_t *sp, const Coil &c) {
  if (busy(c)) lv_obj_remove_flag(sp, LV_OBJ_FLAG_HIDDEN);
  else lv_obj_add_flag(sp, LV_OBJ_FLAG_HIDDEN);
}

// The setpoint to draw, and its colour: the number being sent (grey) while
// pending, else the coil's own (white, grey when off/offline).
inline float shown_setpoint(const Coil &c) { return std::isnan(c.pend_sp) ? num(c.target) : c.pend_sp; }
inline uint32_t setpoint_color(const Coil &c) {
  if (!std::isnan(c.pend_sp))
    return COLOR_STATUS;
  return available(c) && text(c.mode) != "off" ? 0xF2F4F7 : 0x6B7480;
}

inline std::string temp(float t) {
  char buf[16];
  if (std::isnan(t))
    return "--.-°";
  snprintf(buf, sizeof(buf), "%.1f°", t);
  return buf;
}

inline const char *mode_label(const std::string &m) {
  if (m == "cool") return "Cool";
  if (m == "heat") return "Heat";
  if (m == "fan_only") return "Fan";
  if (m == "auto") return "Auto";
  if (m == "off") return "Off";
  return "Offline";
}

// What the coil is doing, which can differ from what it was asked to do: a
// coil in "cool" whose action is "idle" is waiting (setpoint met, or water not
// ready on the olimpia_fancoil units).
inline std::string status_line(const Coil &c) {
  if (failed(c))
    return "No response";
  if (busy(c))
    return "";  // the spinner says it
  if (!available(c))
    return "Offline";
  std::string a = text(c.action);
  std::string m = text(c.mode);
  if (m == "off")
    return "Off";
  if (a == "cooling") return "Cooling";
  if (a == "heating") return "Heating";
  if (a == "fan") return "Fan running";
  // ASCII only: the built-in Montserrat fonts have no "·" and draw a box.
  return std::string(mode_label(m)) + " (idle)";
}

// Accents per mode: see COLOR_OFF / COLOR_OFFLINE above.

inline uint32_t accent(const Coil &c) {
  if (!available(c))
    return COLOR_OFFLINE;
  std::string m = text(c.mode);
  if (m == "cool") return 0x2F9BFF;
  if (m == "heat") return 0xFF7043;
  if (m == "fan_only") return 0x26C6A6;
  if (m == "off") return COLOR_OFF;
  return 0x6B7480;
}

// ---- option C: the ring ----
// An LVGL arc, 270 degrees, values in half degrees (32..56 = 16..28 degC).
// The indicator takes the mode's colour while the coil is on; off or offline,
// the ring and its knob go grey.
static const uint32_t RING_TRACK_OFF = 0x3A424D;

inline void ring(lv_obj_t *arc, const Coil &c, float sp) {
  if (!std::isnan(sp))
    lv_arc_set_value(arc, (int32_t) lroundf(sp * 2.0f));
  bool on = available(c) && text(c.mode) != "off";
  lv_obj_set_style_arc_color(arc, lv_color_hex(on ? accent(c) : RING_TRACK_OFF), LV_PART_INDICATOR);
  lv_obj_set_style_bg_color(arc, lv_color_hex(on ? 0xF2F4F7 : 0x6B7480), LV_PART_KNOB);
}

inline std::string room_line(const Coil &c) { return "Room " + temp(num(c.current)); }

}  // namespace panel
