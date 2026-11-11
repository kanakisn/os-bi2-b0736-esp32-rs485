# Basement wall panel: ESP32-P4-86-Panel as an HA remote for every fan coil

**Status:** flashed and booting 2026-10-20 (WiFi up, touch responding). HA adoption,
the fan-coil rows and the relay click are **not yet confirmed**.
**Layout (2026-10-26):** header (title, clock) over a three-tile `tileview` - swipe
between **lights** (two tall tiles side by side: relay 1 "Basement Hall lights" on the
left, HA `light.basement_basement_lights_lights` on the right - swapped 2026-11-11), **basement fan coils** (two big cards, Basement 1
and Basement 2, with setpoint -/+ and the four modes right on the card) and **all fan
coils** (seven rows: living room, master, guest, first floor, loft, basement 1,
basement 2). Tapping a row, or a card's header, opens `detail_page`. After 10 min idle it returns to the lights
tile and goes dark. The living room coil is `climate.olimpia_sniffer_fan_coils` - the
T-CAN485 node from `olimpia.yaml`, still named `olimpia-sniffer`.
**Config:** `basement-panel.yaml` + `panel_ui.h` + `panel/coil.yaml` + `panel/coil_row.yaml`.
Node `basement-panel`, "Basement Panel", 192.168.0.128.
**Board:** Waveshare ESP32-P4-86-Panel-ETH-2RO (720x720 MIPI-DSI, GT911, 2 relays).

## The design decision: through Home Assistant, not Modbus

This is the only node in the repo that talks to **no** fan coil. It mirrors each coil's
climate entity from HA (`homeassistant` text sensors and sensors, `internal: true`) and
sends commands back as `climate.set_hvac_mode` / `set_fan_mode` / `set_temperature`
actions.

Why: every coil already has exactly one Modbus master (its own node). A second master
on any of those buses would collide with the single-outstanding-transaction polling in
`olimpia_b0736` / `olimpia_fancoil`. Going through HA also gives one UI for both coil
types without caring that their registers differ.

Consequences:

- HA must **allow the device to perform actions** (ESPHome integration -> device ->
  Configure). Without it every tap is dropped silently.
- `panel_ui.h` hardcodes the seven **entity ids**, which are ESPHome's defaults derived
  from `friendly_name` + climate `name` (e.g. "Master Bedroom FCU" + "Fan coils" ->
  `climate.master_bedroom_fcu_fan_coils`). Renaming an entity in HA breaks its row
  (shows "Offline").
- Fan-only is offered per coil (`Coil::fan_only` in `panel_ui.h`). `olimpia_b0736`
  doesn't support it, `olimpia_fancoil` does.
- Setpoint taps are debounced 2 s (`commit_setpoint`), because the B0736 keeps reg 231
  in EEPROM.

Structure: `panel/coil.yaml` is included once per coil under `packages:` with
`vars: {i, entity}`. It creates `c${i}_*` sensors and a `refresh_c${i}` script that
repaints row `i`. `panel/coil_row.yaml` is `!include`d inside the LVGL widget list.
The basement cards are `panel/card_widget.yaml` (widgets, ids `k${i}_*`) plus
`panel/card.yaml` (package: their own setpoint debounce and `k${i}_refresh`). A coil's
`refresh_c${i}` repaints its card through `Coil::card`, a function pointer bound in
`on_boot` - only coils 4 and 6 have one. The cards keep a debounce separate from the
detail page's, so + on one card then the other can't send one coil's setpoint to the
other. The single detail page serves whichever coil is selected (`sel`) through
`panel::coils()`, which `on_boot` (priority 600) fills with the sensor pointers.

## Board facts and the traps hit bringing it up

| | |
| --- | --- |
| Flash port | the **"USB to UART"** Type-C (WCH CH343, `1a86:55d3`). The **OTG** Type-C shows nothing on the Mac at all - that was the first "not detected". |
| USB logs | silent on the UART port - the logger defaults to the P4's native USB. Use `esphome logs --device 192.168.0.128`. |
| Silicon | **ESP32-P4 rev v1.3** -> `engineering_sample: true`, max 360 MHz. Without it ESPHome assumes rev 3 silicon. Check with `esptool flash-id`. |
| Flash | chip has 32 MB, declared **16 MB**: OTA above 16 MB needs `enable_idf_experimental_features` (esphome/esphome#11775). |
| LDOs | `esp_ldo` is **required** by `mipi_dsi`: channel 3 = 2.5 V (DSI PHY). Channel 4 = 3.3 V for the GPIO46-48 domain (relay 2, RS485), but 3.3 V is not a valid LDO voltage (max 2.7) - it is `voltage: passthrough`. |
| WiFi | ESP32-C6 over SDIO, `esp32_hosted`: reset 54, cmd 19, clk 18, d0-d3 14-17, `active_high: true` (from #11775). Worked first time. |
| Display | `mipi_dsi` model `WAVESHARE-P4-86-PANEL` (built into ESPHome 2026.7). |
| Touch | GT911, I2C SDA 7 / SCL 8, reset GPIO23. On-boot 300 ms delay + `setup_priority: -200` per esphome/esphome#15019 (settle-after-reset bug). |
| Backlight | PWM GPIO26 (ledc) is **active low** -> `inverted: true`. Boost enable GPIO33 held HIGH (correct - it was briefly suspected and removed, wrongly). |
| Relays | GPIO32 (relay 1 -> `light` "Basement Hall lights"), GPIO46 (relay 2 -> `switch` "Relay 2"). |
| BOOT button | **GPIO35**, active low (`boot_button`, toggles the screen via `toggle_screen`). Espressif's P4 convention - the wiki doesn't name it, and lists GPIO35 as Ethernet TXD1 (unused, we're on WiFi). **Confirmed 2026-10-20**: presses logged and the screen toggled. Read only at runtime, so holding it at power-on still enters download mode. |
| Power | DC 6-30 V. |

The board also has RS485 (RX GPIO48, TX GPIO47), so it could drive a fan coil directly
like the loft screen does. It deliberately doesn't - see the design decision above.

Lambda trap, again: a C++ ternary with `" : "` in a one-line `!lambda` is parsed as a
YAML mapping ("mapping values are not allowed here"). Use a `|-` block.

## The black screen (2026-10-20)

After the first flash the screen was black while logs said `Backlight >> ON, 100%`.
Clues, in the order they arrived:

- Pressing the side **RESET** button lit the screen for an instant, then black again.
  During reset every pin floats, so the backlight lit by itself - the firmware was
  actively switching it *off*.
- 50% brightness (sent over the API) lit the screen; a touch, which sets 100%, blacked
  it. So the GPIO26 PWM is **active low**. Fix: `inverted: true` on the ledc output.
- A 10% test looked like it failed only because a touch reset it to 100% straight away.

**Red herring that cost a build:** GPIO33 (boost enable, held HIGH) was removed on
suspicion. The board then showed `OTA rollback detected ... reset before the boot was
marked successful` and was running the *old* build again. That wasn't a crash: the
side RESET was pressed twice inside the boot window, which ESPHome's safe mode treats
as a boot loop and rolls back. **After pressing RESET during testing, check the
`compiled on` time in the log before believing which build you are testing.**

## Colours

Mode accents are shared with the loft screen: cool `0x2F9BFF`, heat `0xFF7043`, fan
`0x26C6A6`. **Off is red `0xE53935`** (the Off tile when active, and the row strip),
because a switched-off coil must stand out. **Offline is neutral grey `0x6B7480`** - it
used to be red, which made "off" and "offline" look alike. Defined as
`panel::COLOR_OFF` / `COLOR_OFFLINE` in `panel_ui.h`.

## The wake tap must not press a button (2026-10-20)

Reported: touching the sleeping screen woke it **and toggled the lights**. My original
design kept a *dimmed* screen (15% after 60 s idle) fully clickable, on the theory that
"dim is still usable". In a dark room a 15% screen looks asleep, so the wake tap hit
the tile underneath. LVGL's `resume_on_input: false` only protects the *paused* (dark)
state, and even there a touch can be replayed after `lvgl.resume`.

Fix: `wake_shield`, a transparent full-screen `obj` on LVGL's **`top_layer`**, hidden
while awake. **Every** path into sleep shows it: idle dim, idle dark, BOOT off. It
catches the first touch, whose `on_release` runs `wake_screen` (backlight 100%, then
hides the shield 400 ms later, once the finger is up). The touchscreen's own
`on_release` only resumes LVGL when paused, because a paused LVGL sees no input at all.

Rule for any future screen here: **asleep means "looks asleep", not "is paused"** -
shield the dimmed state as well as the dark one.

## One command in flight per coil (2026-10-29)

Reported: after a tap (Off, a setpoint) nothing changed until the coil answered through
HA, so people tapped again or tapped something else, and commands piled up.

Rule: **a tap answers at once, and that coil is locked until HA confirms.** In
`panel_ui.h` (`// ---- commands in flight ----`):

- `begin_mode` / `begin_fan` / `begin_setpoint` mark the command pending on the `Coil`
  before the `homeassistant.action` goes out. Mode and fan refuse while busy, and also
  when the coil is already in that state (HA would report no change, so it would only
  end in a false "No response"). The setpoint is never refused for busy: -/+ are locked,
  so an edit that reaches commit began before a mode tap and must still go.
- `settle` (top of every `refresh_c<i>`, i.e. on every HA update) clears what HA now
  confirms and logs `"<coil>: confirmed in N ms"` - the real round trip.
- `expire` (a 1 s `interval:` in `basement-panel.yaml`) drops anything unconfirmed after
  `PENDING_TIMEOUT_MS` (10 s) and shows **"No response"** in red for 6 s. The screen
  always draws the coil's real state, so dropping the pending marks is the revert.
- Drawing: the coil's other controls (mode, fan, -/+) are greyed out (`mode_btn`,
  `fan_btn`, `lock_btn`; the tapped one stays at full strength), a small amber
  **spinner** (`c<i>_spin`, `k<i>_spin`, `spin_detail`) replaces the status text, and a
  setpoint being sent shows in grey. **Rejected (2026-11-08):** an amber outline on the
  tapped button and the words "Sending..." - the user found the frame and the text
  ugly; the spinner alone was asked for.

Only that one coil is locked; lights and other coils stay usable. Every repaint path
(row, card, detail page) runs from `refresh_c<i>` (bound as `Coil::refresh`), so a
pending mark shows everywhere that coil appears.

## Look: option C, "Rings" (2026-11-08)

Chosen by the user from three mockups (A Calm Dark, B Daylight, C Rings; Claude design
canvas "Fan Coil Screens Redesign"). Applied to both screens, this one and the loft.

- Palette: page `0x08090B`, cards `0x121418`, buttons `0x1E232B`, pressed `0x2A3038`.
  Mode colours unchanged (cool `0x2F9BFF`, heat `0xFF7043`, fan `0x26C6A6`, off
  `0xE53935`).
- Type: Inter for text (`inter_13`..`inter_28`, default glyph set GF_Latin_Kernel, so
  "°" and "·" render - Montserrat's built-ins boxed them), Space Grotesk for numbers
  (`font_ring_sp`, `font_ring_xl`, `font_row`, `font_clock`).
- A setpoint is a **ring**: an LVGL `arc`, 270 deg, values in half degrees 32..56, display
  only (`adjustable: false`, `clickable: false` - a drag would fight the tileview swipe),
  set by -/+ at its foot. `panel::ring()` paints it: indicator in the mode colour while
  on, grey `RING_TRACK_OFF` when off/offline; knob white when on.
- Modes are round icon buttons (`mode_round` style), fan speed a pill strip
  (`fan_pill`, checked = white pill with dark text). The basement cards carry fan speed
  too (`set_fan_of`), so the detail page is optional for them.
