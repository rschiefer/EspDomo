<h1>
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="docs/brand/espdomo-logo-on-dark.svg">
    <img src="docs/brand/espdomo-logo-on-light.svg" alt="EspDomo" width="360">
  </picture>
</h1>

A small, self-contained smart-home hub on an ESP32-S3, shaped like Home
Assistant (devices, entities, rooms, automations, MQTT discovery) and built to
take several radios. Today: Z-Wave through a USB stick, IP cameras, TP-Link
Kasa Wi-Fi plugs, Tasmota and Shelly Wi-Fi switches, Bluetooth Mesh lights and
phone presence (home / away).

Live demo and overview: [espdomo.com](https://espdomo.com), where the
simulator runs in your browser.

[![GitHub stars](https://img.shields.io/github/stars/rschiefer/EspDomo?style=social)](https://github.com/rschiefer/EspDomo)

Standalone Z-Wave smart-home controller: ESP32-S3-DevKitC-1 acting as USB host
for a Zooz ZST39 (800-series Z-Wave LR stick in Serial API mode). The stick
handles radio/MAC/routing; this firmware implements the host side — everything
Z-Wave JS normally does.

```
Z-Wave devices ⇆ ZST39 (1a86:55d4, CDC-ACM) ⇆ USB-OTG ⇆ ESP32-S3 (this firmware) ⇆ WiFi (UI/API)
```

## Scope (v1)

Supported-device targets: one mains-powered switch, one sleeping (battery)
sensor, one multi-endpoint device, one S2 device. Explicitly out of scope for
v1: secondary-controller mode, controller replication, secure multicast,
device firmware updates, full CC coverage.

## Status

Working today (v0.3.0), verified on the real ZST39 unless noted:

- USB host link to the stick through a hub, with automatic reconnect on replug
- Serial API engine: framing, ACK/NAK/CAN, retransmits, callback correlation,
  stick lock-up recovery (soft reset, then port reopen)
- Controller startup: capabilities, 16-bit node IDs, region, Long Range node
  list, node registry restored from flash and reconciled with the stick
- Non-secure inclusion and exclusion, remove failed node, dead-node detection
- Node interview: node info, manufacturer, versions, Z-Wave Plus, Multi
  Channel endpoints, wake-up interval, lifeline association
- Sleeping devices: commands are queued until the device wakes up
- Command classes: Basic, Binary/Multilevel Switch, Binary/Multilevel Sensor,
  Meter, Notification, Battery, Central Scene, Configuration, Thermostat
  Mode / Setpoint / Operating State / Fan Mode / Fan State, Color Switch, Indicator, Association /
  Multi Channel Association / Association Group Info, Supervision, CRC-16,
  Multi Command
- Network heal (neighbor rediscovery) for one device or the whole network.
  A whole-network heal pauses while a device is added or removed or a
  controller backup runs, then carries on
- Controller NVM backup: Z-Wave settings (⚙ on the Z-Wave page) → Back up controller, then Download (40 KB,
  about 6 s, read-only; verified on the ZST39)
- Settings export/import: device names, rooms and automations as a JSON file
  (these live on the ESP32, not in the stick backup); verified on the board
- Saved backups: every controller backup is also kept on the ESP32's own
  flash (newest 5 per network), and one is made automatically 5 minutes after
  devices are added or removed (held off for 2 minutes after any action in the
  web UI; a save that fails is retried after 30 minutes and shown under
  Z-Wave settings → Backup). Listed under Z-Wave settings → Backup with
  Download / Restore / Delete, this network's backups first, newest first
  (saving, pruning and download verified on the board). Restoring another
  network's backup also drops the old network's automations.
  A backup turns the stick's radio off for a few seconds: Add/Remove device
  are greyed out meanwhile, and the header shows *Backing up controller…*
  If the ESP32 restarts in the middle, the controller start-up turns the
  stick's radio back on (and closes its memory).
- One-file backup: Settings → Backup and updates → Download backup gives one JSON file
  with the newest saved stick backup, every device record (so devices need no
  new interview after a restore), names, rooms, automations, scenes, groups,
  helpers, the alarm, cameras, plugs, Tuya and Tasmota/Shelly devices, tracked
  phones, the 433 MHz sensors, alert, energy and notification settings, the
  time zone, location, weather, MQTT settings and the app password (with the
  passwords and keys: keep the file private). When devices were added or
  removed since the last controller backup, the page makes a fresh one first
  (the stick's radio is off for a few seconds). With no stick ready the file
  has the hub's settings only (`espdomo-settings.json`).
  Restore backup… on the same or another ESP32:
  - the stick already has the file's network (the same stick, moved to a new
    board, or this board after a wipe): the stick is left as it is; the
    controller restarts and takes the device records from the file;
  - the stick has another network (a spare stick): the page asks again before
    writing the file's network to it (same Z-Wave firmware version needed);
  - no stick, or a settings-only file: only the hub's settings come back.
  Not in the file: Wi-Fi (set it up first, on the hub's setup network),
  Tailscale (sign the new board in again) and Bluetooth mesh lights (their keys
  live in the mesh stack: pair them again on a new board). The download and the
  refusals were verified on the board; the restore paths are tested against the
  simulator.
- NVM restore: Z-Wave settings → Restore backup… writes a backup back to the stick and
  restarts the controller. Tested against the simulator only (it uses the same
  open/close sequence as the verified backup). The backup must come from a
  stick with the same firmware version.
- Automations: "when <device value> is/above/below/changes [for N s], set
  <device value> (up to 4 devices)", or "at hh:mm on <days>, set ...", optionally only between
  two times of day, edited in the web UI and run on the ESP32 itself (time
  rules and windows verified on the board)
- Associations: read groups (with names), add/remove direct device-to-device
  links, in a node's details
- Identify (Indicator v3 devices blink), configuration parameter get/set
- MQTT with Home Assistant discovery (switches, dimmers, sensors, meters,
  binary/notification sensors, thermostat setpoint/mode, scene buttons as
  events), per-device
  availability, and a controller device with pairing/heal/backup buttons. The topic mapping is host-tested. On the board, the client was
  first run against a loopback test broker (`selftest-mqtt`): it connects, publishes
  its status, subscribes, and a `/set` reaches the controller. It has since
  talked to a real broker over WiFi: on Dec 15, 2026 it ran against a real
  broker with a real Home Assistant instance, which discovered the devices
  and shared them in. The hub can also be the broker: tick "Run the broker
  on this hub" and it runs Mosquitto itself (section 5).
- Clock: internet time (SNTP) with a time zone setting, or the browser's
  clock on networks without internet
- Web UI and JSON REST API, serial console, WiFi setup access point,
  `espdomo.local` (mDNS), optional web password, OTA firmware upload. The web
  server, password check and OTA were verified on the board over loopback
  (`selftest`, `selftest-ota`).

Inclusion, device control and the interview are covered by simulated
devices in the host test suite. On real hardware, the stick link is verified
on the ZST39. Three Z-Wave door sensors and a Z-Wave siren are paired
and running, with a simple automation tested end to end, and two Z-Wave
thermostats (one older, one brand new) are tested and working. Govee leak
sensors are heard through a CC1101 433 MHz radio. ESPDomo runs the whole
house now; the old commercial controller is unplugged (December 2026).

Security 2 (S2) inclusion with PIN or DSK, encrypted control and reports,
SmartStart and Z-Wave Long Range inclusion are in, tested against simulated
S2 devices (and the crypto against published test vectors). On real
hardware, a two-outlet Long Range plug joined by SmartStart (S2
Authenticated, node 256) and both outlets switch from the hub and Home
Assistant. Classic-mesh S2 hasn't been tried with a real device yet. Not done: S0 (devices
that only do S0 are added without security), S2 multicast, and NVM
conversion between stick firmware versions.

After a reboot, listening devices are re-read. Sleeping devices show their
last known values, dimmed, until they report again. Those values are saved
to flash at most once a minute per device, and before any deliberate reboot.

## Roadmap

| Phase | Deliverable |
|---|---|
| 0 | Dev container builds + flashes via usbipd ✅ |
| 1 | ZST39 enumerates over USB host (via powered hub, `CONFIG_USB_HOST_HUBS_SUPPORTED`), descriptors + raw traffic captured in `test/fixtures/` ✅ |
| 2 | Serial API transaction engine: framing codec, ACK/NAK/CAN timers (1600 ms, ≤3 retx), response vs callback correlation, callback-ID wrap, controller-lockup recovery (soft reset → port reopen); host-testable with mock transport + virtual time ✅ |
| 2.5 | S2 crypto: AES-CMAC/CCM, CTR_DRBG, X25519, written from the spec (no Silicon Labs code), checked against NIST/RFC test vectors ✅ |
| 3 | Startup sequence (region → LR query → 16-bit node IDs); SendData + Binary Switch CC, non-secure inclusion ✅ |
| 4 | Management UI (inclusion/exclusion, node status, DSK/PIN entry) ✅ |
| 5 | Node lifecycle, resumable interviews, sleeping nodes (Wake Up CC, per-node queues), lifeline associations, Supervision CC, S2 bootstrap ✅ |
| 6 | Backup/restore: controller NVM + host registry/keys, bound to Home ID — NVM backup ✅ (manual + automatic, kept on flash), restore ✅ (simulator-tested), names/rules export ✅ |
| 7 | App layer: web UI ✅, authenticated admin ✅ (basic auth), automation rules (value + time of day) ✅, associations ✅, MQTT + HA discovery ✅ |
| 8 | SmartStart + Z-Wave Long Range ✅ (a real Long Range plug works) |
| 9 | Hardening: OTA ✅, task watchdog ✅, network heal ✅, metrics ✅ (serial counters, heap, per-device radio stats) |

Cross-cutting from the start: `uint16_t` node IDs everywhere, deterministic
unit tests (injected transport/clock/RNG, frame fuzzing), memory budgets
(internal SRAM vs PSRAM), observability.

## Reference code

- **Serial API host logic**: ZPC `components/zwave_api` (C, small POSIX shim)
  — github.com/SiliconLabsSoftware/z-wave-protocol-controller. ⚠ MSLA license:
  use as reference, verify before vendoring.
- **Behavioral reference** (startup, LR, lockup recovery, S2): Z-Wave JS (MIT)
  — `packages/serial/src/serialapi/**`, `lib/driver/Driver.ts`,
  `packages/core/src/security/Manager2.ts`.
- **S2**: written from the Z-Wave spec (SDS13783), with Z-Wave JS (MIT) as the
  behavioural reference. Silicon Labs `libs2` (MSLA) is not used.
- **Spec**: Z-Wave Alliance public spec (z-wavealliance.org) + Silicon Labs
  Serial API Host App Programming Guide (docs.silabs.com); PDF mirror at
  github.com/zwave-js/specs.

## Hardware setup

The devkit has two USB-C ports:

- **UART port** (labelled UART, CH343 chip): plug this into the PC. It powers
  the board and is used for flashing, logs and the console. It appears as
  `/dev/ttyACM0` in the container.
- **Native USB port** (labelled USB): the board acts as a USB *host* here.
  Connect a **powered USB hub** to it with an OTG adapter, and plug the ZST39
  into the hub. The hub supplies the stick's 5 V. The devkit's own port can't
  supply it, because a diode blocks power from flowing out of that port.

The firmware supports a hub (`CONFIG_USB_HOST_HUBS_SUPPORTED`) and finds the
stick by USB ID 1a86:55d4, or failing that, any CDC serial device.

## Dev workflow (Windows + WSL2 + Docker-in-WSL)

1. Open in VS Code → “Reopen in Container” (uses `espressif/idf:release-v5.5`).
2. Attach the board's serial port to WSL (elevated PowerShell on the host):

   ```powershell
   usbipd bind --busid <BUSID>     # once per device
   usbipd attach --wsl --busid <BUSID>   # after every replug
   ```

   Find `<BUSID>` with `usbipd list` (COMx = the devkit's CH343 bridge;
   appears as `/dev/ttyACM0` in WSL/container).
3. Inside the container:

   ```bash
   idf.py build flash monitor
   ```

## Using it

### 1. Get it on your WiFi

When no WiFi is configured, or when it can't join new WiFi settings for 30 s,
the board opens a setup access point named `EspDomo-XXXX` (password
`zwavesetup`). Once your WiFi has worked, a WiFi outage (power cut, router
reboot) opens the setup access point only after 15 minutes without your
network; until then it just keeps retrying (the serial console can change
WiFi at any time). Either:

- join that network, open http://192.168.4.1, then Settings → Wi-Fi, **or**
- on the serial console (`idf.py -p /dev/ttyACM0 monitor`), type
  `wifi MySSID MyPassword`.

While the setup access point is on, the board retries your WiFi only every
30 s (every 2 min while a phone or laptop is connected to it), so the setup
page stays reachable.

The board reboots and joins your network. Then open **http://espdomo.local**
(or the IP that `status` prints on the console).

### 2. Add a device

Click **Add device** (or type `include` on the console), then press the
device's pairing button, which is usually a triple-press. The banner counts
down for 60 s. The device then shows up and is interviewed. Battery devices
finish their interview the next time they wake: press their button again to
wake them now.

To remove a device, or to reset one that was paired elsewhere, use
**Remove device** (`exclude`) and press its button.

If no device answers within 60 s, or the add fails, the banner stays up with
what to try. The most common cause is a device that is still paired with
another hub or controller (a previous system, or a test at the factory or
shop): it ignores **Add device** until it has been excluded. Click **Remove
device first**, press the device's button, then **Try again**. Also keep the
device within a few metres of the stick, and check its manual for the
inclusion button sequence. Only Z-Wave devices made for the stick's region
(shown in the header, e.g. USA) can be added: Wi-Fi or IP cameras and other
non-Z-Wave devices never answer. The activity log says *inclusion: device
found* when the stick heard the device; if that line never appears, the
device wasn't in inclusion mode, is still paired elsewhere, or isn't a
Z-Wave device for this region.

A **Remove device** that nobody answers, or that fails, also leaves a hint
with **Try again** (which removes again).

The 60 s start when the stick is actually ready to add (if other radio traffic
was queued, a little later than the click). Add device is refused, with the
reason, while a controller backup has the radio off: wait a few seconds.

**Stop** is hidden once the stick has found a device: stopping then would
leave the device half added. If the device takes longer than a minute to
finish, it is added anyway and interviewed. If the device's button is
pressed just as Stop is clicked (or the minute runs out), the stick may
already be adding or removing it: that is finished and the device is added
(or removed) all the same. The countdown in the banner is the controller's
own; Add and Remove device are greyed out while one of them runs.

A device that's broken or gone shows as *dead*. Open its details and use
**Remove failed**.

#### Secure devices (Security 2)

Devices that support Security 2 (most made since 2017: locks, garage
doors, sensors, switches) are added encrypted. The hub makes its network
keys on first start (random, kept in flash and in the backup file, never
shown) and gives each device the keys it asks for.

- **Unauthenticated**: nothing to do; it's encrypted once added.
- **Authenticated / Access Control** (locks, garage doors, most new
  devices): after it is added, the hub asks for the device's **PIN**: the
  first 5 digits of the code printed on the device or its box (the DSK,
  40 digits in 8 groups; the prompt shows the rest so you can check it is
  the right label). You have 4 minutes. A wrong PIN, a skipped PIN or a
  device that stops answering leaves it added **without security**: it
  works, unencrypted, and says so. Remove it and add it again to secure it.
- To skip the prompt, tap **📷 Scan QR code** and scan the device's QR
  code (adding starts right away), or type the PIN, the whole DSK or the QR
  code text (starting `90`) in **Device PIN or QR code** before **Start**.
  With a whole DSK or QR code the hub also checks that the device that
  joined is that one. The PIN prompt has a **Scan** button too: it takes
  the PIN from the QR code, and refuses another device's label.

**Scanning QR codes.** The scanner (`/qr.js`: [jsQR](https://github.com/cozmo/jsQR),
Apache-2.0, in `main/web/vendor/`, plus `main/web/qrscan.js`) loads the
first time someone taps Scan. Browsers only let a page use the camera live
over HTTPS, and the hub is plain HTTP on the home network, so on a phone
**Take a photo** opens the camera app: take a picture of the code and the
page reads it from the photo (**Choose a picture** takes one already
taken, such as a photo of the box). On an HTTPS page (or localhost) it
scans live from the camera. Only Z-Wave codes (starting `90`) are taken.

Each device's details show its level (🔒 S2 Authenticated, …), its DSK,
and the command classes it takes encrypted. The hub sends those encrypted
and ignores unencrypted reports for them: a frame from someone else's
radio can't open the alarm or switch the lights. Devices that only do S0
(older locks) are added without security. While a device is getting its
keys, **Add device** waits.

#### SmartStart and Long Range

On the Z-Wave page, **SmartStart** takes the QR code of a SmartStart
device (**📷 Scan**, or its text or DSK typed). **Add device** does the same
with a SmartStart code. The device then joins by itself, securely, as soon as
it's powered: no button, no PIN. A QR code that says the device does
**Z-Wave Long Range** puts it on Long Range when the stick's region has it
(USA Long Range here). Those devices talk to the stick directly over up to
a mile or so, get node IDs from 256, and use separate Long Range keys
(Authenticated or Access Control only). Entries can be paused, and the list
is kept in flash and in the backup file.

### 3. Web UI

The main page (`/`) is the EspDomo dashboard below. The Z-Wave page is at
`/zwave` (Settings › Z-Wave and radios › Z-Wave › **Z-Wave settings**, or search
"Z-Wave"); during WiFi setup `/` shows it
too, since it has the WiFi form.

- Device cards with switches, dimmer sliders, thermostat mode and setpoint,
  and sensor readings
- Details (⋯): rename, all values, command classes, configuration
  parameters, raw commands, refresh, ping, re-interview
- Z-Wave settings (⚙): controller info, RF region, stick restart, heal, stick
  backups, names and automations export / import. The hub's own settings are
  on the Settings page (below).
- Activity log at the bottom

### Settings (dashboard sidebar → Settings)

One page for the hub itself, in tabs:

- **General**: time zone, location (for the weather and sunrise / sunset: search
  for the place by name, or type latitude and longitude), web password, and
  phone notifications.
- **Wi-Fi**: the current connection, and joining another network (the hub
  restarts; a wrong password lands on its setup network).
- **Remote access**: Tailscale (below).
- **Home Assistant (MQTT)**: the broker (section 5).
- **Z-Wave and radios**: a page per protocol with what it is doing: **Z-Wave** (stick,
  region, devices, and a link to the Z-Wave settings), **Bluetooth** (Mesh
  lights), **Wi-Fi devices** (Kasa, Tasmota / Shelly, cameras), and
  **Thread** and **Matter**, not available yet (Thread needs the 802.15.4 radio:
  the ESP32-C6 below, surveying for now).
- **Backup and updates**: the one-file backup (download / restore) and
  firmware update. A new firmware is kept once it has run for 60 s, or when
  you restart or change Wi-Fi yourself; a crash before then boots the
  previous firmware again.
- **System health**: a summary, the log, tasks, and **Restart the hub**.

### Weather (next to the logo, every page)

Once the hub's location is set, the header shows the weather there: an icon, the
temperature and the place's name. Tap it for feels-like, humidity, wind and
three days (high, low, chance of rain). The hub fetches it from
[Open-Meteo](https://open-meteo.com) (free, no account or key) every 15 minutes and as
soon as the location changes; browsers only ask the hub. Picking a place in the
search also sets °F or °C (°F in the US) and suggests its time zone.

The weather is also a device, **Weather <place>** (Devices page; not on Home, the header has
it), with sensors for automations, history and Home Assistant: temperature, feels like,
humidity, wind, condition, **Raining** and **Snowing** (on / off), today's and tomorrow's
high and low, and the chance of rain today and tomorrow. For example: *when Tomorrow's low
goes below 32 → notify "Frost tonight"*, or *when Raining turns on → close the skylight*.

```
GET  /api/weather                     {"configured","place","unit":"F"|"C","at","temp","feels","humidity","wind",
                                       "text","icon","days":[{"date","text","icon","hi","lo","rain"}],"error"?}
GET  /api/weather/places?q=Paris      [{"name","region","country","country_code","lat","lon","tz"}]
POST /api/weather                     {"place":"Home","unit":"C","lat":48.85,"lon":2.35} (lat/lon set the location)
```

Every page and tab has its own address, e.g. `http://<hub>/#/settings/backup`,
`#/devices/batteries`, `#/automations/alarm`.

### Dashboard (`/`)

`http://espdomo.local/` (also `/home`; **Home** at the top of the Z-Wave page) shows
every device's entities by room, the way Home Assistant does: switches and
sirens with a toggle (an Aeotec Siren Gen5 also gets Sound 1–5 and Low / Medium /
High volume, used when it turns on), lights and fans with a slider, covers with open / close /
position, thermostats with mode, fan and setpoint, sensors with their value, door
and motion sensors as Open / Closed, Detected / Clear. It follows changes live.

- **At a glance**: chips at the top show the alarm, who is home, how many
  lights are on, doors open and locks unlocked (tap one to show only those),
  the inside temperature, and what needs attention (low batteries, devices
  not responding: tap it for the list, tap an item for that device).
- **Scenes** are one-tap chips under them; **cameras** are a row of pictures
  with their last motion (tap a picture for live view).
- **Favorites**: the ☆ on a tile (or "Show in Favorites" in its settings)
  puts it in a ★ Favorites section at the top.
- **Rooms** show in the order set under Devices › Rooms (↑ ↓), the devices
  without a room last; on a wide screen small rooms sit side by side.
- **Search** (top bar) keeps the tiles whose name, device, room or state has
  every word typed, and offers pages, settings and devices to jump to.
- On a phone the tiles go two across, the pages (Settings too) are in a bar at the bottom,
  and dialogs open from the bottom. A dialog closes with its ×, Escape, or a tap outside it;
  its Save and Cancel stay in view while you scroll.

The pages: **Home**, **Cameras** (pictures, live view, settings), **Automations**
(automations, scenes, helpers, the alarm), **Activity** (logbook,
notifications), **Devices** (all devices, rooms, groups, signal strength, find nearby) and **Settings**.

**Devices** lists every device. Tap one for its settings (name, room, Remove); pick its room
right in the list. Chips show only the ones that need attention, battery devices (lowest
first) or the ones hidden from Home, which have a **Show on Home** button. **＋ Add device**
is at the top, with a note when the hub has found new devices nearby. On **Cameras**, the
picture opens live view; **Name and login** holds the camera's address, login and Delete;
**Picture** holds size, quality, night vision and the camera password. Tap an automation
to edit it (Delete is in there); its switch and ▶ Run work on the card.

The ⋯ on a tile (or its name) opens its settings: name, room, what a binary sensor shows as
(door, window, motion…), hide it from the dashboard, add it to Favorites. The device's name and room
are there too, with its model and diagnostics. **Devices › Rooms** adds, renames and
deletes rooms, and picks each device's room. A device's Z-Wave location is used as its room until you pick
one. These settings belong to the hub, not to Z-Wave, and are kept in the
one-file backup.

### Entity automations (Automations page)

Automations on the hub's entities work for any radio: "when **Front door ·
Door** becomes **Open**, between 22:00 and 06:00 → **Alarm · Siren**: turn on,
wait 30 s, turn off". Triggers: a device changes (optionally held for a while),
a number goes above / below, a button press (Central Scene / Scene
Activation), a time on chosen weekdays, sunrise / sunset (with an offset of up
to ±3 h, e.g. "30 min before sunset"). Conditions: a device's state, a number,
a time window / weekdays, the sun up / down. Sun triggers need the hub's
location (Settings → General → Location, decimal degrees); the automations list
shows today's sunrise and sunset once it is set. Actions: control an entity (on / off / toggle,
brightness, position, mode, temperature, value, press) or wait. They are kept
on the device and in the one-file backup. The older Z-Wave rules below still
run alongside.

```
GET  /api/hub/automations             {"clock":bool,"sunrise"?:"HH:MM","sunset"?:"HH:MM","automations":[{id,name,enabled,triggers,conditions,
                                       actions,last_triggered?,running}]}
POST /api/hub/automations             a definition (see components/hub/include/hub_auto.h); with "id" replaces it
POST /api/hub/automations/{id}/run|enable|disable|delete
```

### System (Settings → System health)

How the hub itself is doing, without a serial cable:

- **Summary**: firmware and which slot it runs from, uptime and why it last
  started (power-on, a crash, a watchdog, an update), WiFi signal, memory
  (internal and PSRAM, with the lowest it has been), storage and settings
  space.
- **Crash report**: after a crash the hub restarts by itself and keeps the
  panic in the coredump partition. The page shows the task and backtrace,
  **Download report** gives the ELF core file (read it with
  `idf.py coredump-info -c espdomo-coredump.elf` against the same build),
  **Delete report** clears it.
- **Tasks**: CPU share since the last look and the stack left per task (red
  under 512 bytes).
- **Recent log**: the last 400 log lines (what the serial console shows),
  updated every 3 s while open, with a filter and "warnings and errors only".
- **Restart**.

```
GET  /api/diag/health                 {internal,psram:{total,free,min_free,largest},storage,nvs,tasks:[{name,prio,
                                       stack_free,cpu?}],internal_lows:[{uptime_s,min,free,largest}],crash_report}
                                       (internal_lows: each step down of internal RAM's low point, to match with the log)
GET  /api/diag/lowmark?reset=1        start measuring internal RAM's low point; without reset: {min,free} since then
                                       (what one request or action costs)
GET  /api/diag/log?since=N            {"seq":N,"lines":[[seq, unix time or 0, "I (1234) tag: text"], ...]}
GET  /api/diag/coredump               {"present",task,pc,backtrace:[...],exc_cause?,app_sha}
GET  /api/diag/coredump.elf           the crash report file
POST /api/diag/coredump/erase
GET  /api/diag/probes                 {"probes":[{ip,user_agent,first_path,last_path,count,first,seen}]}: other devices
                                       asking for pages the hub does not have (camera/router scanners)
```

### Batteries and attention

A **Needs attention** banner tops the dashboard when a battery is at 20 % or
less (or the device says it is low), or when a device stops responding (all
its entities unavailable: a dead Z-Wave node, a battery sensor that missed
two wake-ups, an offline camera, plug or light), with when it was last heard;
the device's card says the same. On Devices, the **Batteries** chip lists every battery device,
lowest first.

The hub also sends these as **notifications** by itself (🔔 › *Tell me about*):
once when a battery goes low (at or below 20 %, or the device says so), once
when it is back above 30 % (a new battery), once when a device has not been
responding for 10 minutes and once when it answers again. The threshold and
the wait can be changed there, and each kind turned off. It checks once a
minute, from three minutes after a start, and remembers what it has already
said across restarts.

```
GET  /api/hub/alerts   {"battery","offline","low_pct","grace_s","active":[{id,low,down}]}
POST /api/hub/alerts   {"battery"?: bool, "offline"?: bool, "low_pct"?: 5..80, "grace_s"?: 60..86400}
```

### Notifications (the 🔔 in the header, or Activity › Notifications)

An automation's **notify** action (Home Assistant's `notify.notify`) leaves a
notification on the hub: the bell counts unread ones and a new one pops up on
open dashboards. The last 30 are kept (in NVS). In the text, `{{entity}}`
(the device that set it off, by name), `{{state}}` (its new state in words:
"open", "detected", "away"), `{{time}}` and `{{automation}}` are filled in:
*"{{entity}} is {{state}} at {{time}}"* → "Back door is open at 21:14".

To get them on a phone, install the free [ntfy](https://ntfy.sh) app,
subscribe to a topic name only you know (it works like a password) and put
`https://ntfy.sh/<that name>` under **Send to my phone** (a self-hosted ntfy
works too); or give any web hook, which gets `{"title","message","time"}`.
The address is never shown back. With MQTT set up they also go to
`<prefix>/notify` as `{"event_type","title","message","time","device"?}`,
where `event_type` is `notification` (automations, tests), `low_battery`,
`battery_ok`, `not_responding` or `responding`; with discovery on, Home
Assistant shows them as the *EspDomo controller*'s **Notification** event
entity. To get them on a phone through the Home Assistant companion app
(replace `mobile_app_my_phone` with your phone's notify service, listed under
Developer tools › Actions once the app is signed in):

```yaml
automation:
  - alias: EspDomo notifications to my phone
    triggers:
      - trigger: state
        entity_id: event.espdomo_controller_notification
        not_from: unavailable
    actions:
      - action: notify.mobile_app_my_phone
        data:
          title: "{{ trigger.to_state.attributes.title }}"
          message: "{{ trigger.to_state.attributes.message }}"
```

```
GET  /api/notify                     {"seq","unread","notifications":[{id,t,title,message,read}],"push":{kind,target,error?,last_ok?}}
POST /api/notify                     {"kind":"ntfy"|"webhook"|"", "url"?}   push settings (no url = keep)
POST /api/notify/test | read | clear | {id}/dismiss
POST /api/hub/services/notify/notify {"title"?, "message"}   (no entity_id)
```

### History (Activity › Logbook, and each device's settings)

Every state change and button press is recorded (like Home Assistant's
history and logbook): about 30 000 records in PSRAM, appended once a minute
to files in the storage partition (8 × 256 KB, oldest dropped), so they
survive a restart. **Logbook** lists what happened, newest first, by day; its filter box keeps the lines with every word typed (a device, a room, "open").
Each card says how long ago its state changed; tapping a name shows the last
24 hours or 7 days (a line chart for numbers, an on/off bar otherwise) and the
latest changes, with the settings folded underneath. Attribute-only changes (a light's brightness) aren't recorded.

**Long-term statistics** (like Home Assistant's): every number sensor that
measures something (temperature, humidity, power, the weather) is also
summed into an hourly mean, low and high (31 days kept) and a daily one
(400 days), saved to the storage partition once a minute. A sensor's chart
has **30 days** and **1 year** buttons for these: the mean as a line, the low–high
range shaded around it.

```
GET  /api/hub/logbook?limit=100&before=T   {"entries":[[unix time, entity_id, state, "s"|"e"], ...]} newest first
GET  /api/hub/history/{entity_id}?since=T&limit=500
                                      {"entity_id","before": state at T,"changes":[[t, state(, "event")], ...]}
GET  /api/hub/statistics/{entity_id}?period=hour|day&since=T
                                      {"entity_id","unit","period","points":[[t, mean, min, max(, kWh)], ...]}
```

### Energy (Activity › Energy)

What the house uses, in kWh by day, now in watts, and in money with a price
per kWh. Two sources count:

- **Measured**: a plug or meter that reports energy (kWh, the meter's own
  total) or power (W, summed over time when there's no meter on the device).
- **Estimated**: for a lamp, plug or switch that doesn't measure, give its
  wattage; the hub counts the time it is on (a dimmed light by its
  brightness). Good enough to see what a heater or a lamp left on costs.

The page has a tile row (now, today, yesterday, the last 31 days, each with
its cost), a bar a day, and a table per source, largest first.

```
GET  /api/hub/energy?days=31          {"sources":[{entity_id,kind:"meter"|"power"|"estimate",now_w,today,yesterday,
                                       days:[[t,kWh],...]}],"days":[[t,kWh],...],"price","currency","watts":{id:W},"clock"}
POST /api/hub/energy                  {"price":0.15|null,"currency":"$","watts":{"<entity_id>":60, ...}}  (0 removes one)
```

### Groups (Devices › Groups)

Several devices shown and used as one, like Home Assistant's groups:
**Sensors** ("All doors" is open when any door is, or only when all are),
**Switches** (turn a mix of switches, lights, sirens and fans on or off
together), **Lights** (with brightness), **Blinds** and **People** (phones
tracked for presence: "Everyone" is home when anyone is, or only when all
are, so "when Everyone becomes Away → arm, lights off"). A group is a device
of its own with one entity, so it gets a tile, a room and a place in
automations ("All doors becomes Open → ..."). Groups can't hold groups. Kept
on the device and in the one-file backup.

```
GET  /api/hub/groups                  {"groups":[{id,name,type,mode,device_class?,members,entity_id,state}]}
POST /api/hub/groups                  {"name","type":"binary_sensor|switch|light|cover|presence","mode":"any|all",
                                       "device_class"?,"members":[entity ids]}; with "id" replaces it
POST /api/hub/groups/{id}/delete
```

### Alarm (Automations › Alarm)

An alarm panel like Home Assistant's manual one. Turn it on under **Alarm**,
set a PIN (4 to 10 digits), and tick which sensors set it off in each mode:

- **Away**: everything (doors, windows, motion).
- **Home**: the outside doors and windows, not the motion sensors inside.
- **Night**: the doors, at once (no entry delay).

Arming starts the exit delay (60 s by default) to get out. When a ticked
sensor opens, the entry delay (30 s) gives you time to disarm with the PIN;
then the chosen sirens sound for "Sound for" seconds (180 s), and the panel
goes back to armed. Five wrong PINs lock the keypad for a minute. Before
arming, the tile warns about ticked sensors that are already open. The armed
state survives a restart; one that was going off comes back armed, quiet.

Automations can arm and disarm it (`alarm_control_panel.alarm_arm_away`, ...,
with `{"code"}` to disarm) and react to it: "Alarm becomes Triggered →
notify", "Everyone becomes Away → arm away". The tile shows what changed it
last (the keypad, an automation, a sensor).

```
GET  /api/hub/alarm                   settings (no PIN: "has_pin") + state, armed, remaining_s, changed_by
POST /api/hub/alarm                   {"enabled","name","pin","code_arm_required","arm_delay_s",
                                       "entry_delay_s","trigger_s","sirens":[..4],"sensors":{"armed_away":[..],
                                       "armed_home":[..],"armed_night":[..]}} (any part of it; "pin":"" = none)
Services: alarm_control_panel.alarm_arm_away|alarm_arm_home|alarm_arm_night|alarm_disarm|alarm_trigger {"code"?}
```

### Scenes (Automations → Scenes)

A scene sets several devices at once, like Home Assistant's: "Movie night"
dims the lamps to 20 %, closes the blinds and sets the House mode to Night.
Set things up the way you want them, open **Automations → Scenes → + New scene**, tick the
devices and the editor fills in how they are now (change any of it before
saving: on / off, brightness, position, temperature, a choice). Each scene
gets a tile with **Activate**, and automations can turn it on
(`scene.turn_on`). A device that doesn't answer doesn't stop the rest.
Lights (brightness, warm / cool white), switches, sirens, fans, blinds,
thermostats, locks, numbers and helpers can be in a scene; up to 24 scenes of
32 devices. Kept in the one-file backup.

```
GET  /api/hub/scenes                  {"scenes":[{id,name,entities:[{entity_id,domain,state,brightness?,
                                       color_temp_kelvin?,position?,percentage?,temperature?}],entity_id,
                                       last_activated?}]}
POST /api/hub/scenes                  {"name","entities":[...]}; with "id" replaces it
POST /api/hub/scenes/{id}/activate    {"result":"ok","failed":n} (or scene.turn_on on its entity)
POST /api/hub/scenes/{id}/delete
```

### Helpers (Automations › Helpers)

Home Assistant's helpers: entities that hold a bit of state for
automations and the dashboard, each with its own tile.

- **Toggle** (`input_boolean`): "Guest mode" on / off.
- **Choice** (`input_select`): "House mode" Home / Away / Night / Vacation.
  Set it from its tile or an automation; use it as a trigger ("House mode
  becomes Night → lights off") or a condition ("only when House mode is
  Away").
- **Timer** (`timer`): "Porch light", 5:00. Start, pause, resume or cancel it
  from the tile or an automation (`timer.start` takes an optional duration);
  when it runs out it fires **finished**, an event trigger ("Porch light
  finished → porch lamp off"). Cancelling doesn't fire it.

States and running timers survive a restart; a timer that ran out while the
hub was off finishes when it starts again. Kept in the one-file backup.

```
GET  /api/hub/helpers                 {"helpers":[{id,name,type,state,options?,duration_s?,finishes_at?,entity_id}]}
POST /api/hub/helpers                 {"name","type":"input_boolean|input_select|timer","options"?:[2..10],
                                       "duration_s"?}; with "id" replaces it (the state is kept when it fits)
POST /api/hub/helpers/{id}/delete
Services: input_boolean.turn_on|turn_off|toggle, input_select.select_option {"option"}|select_next|
          select_previous|select_first|select_last, timer.start {"duration"?}|pause|cancel|finish
```

### Add device (＋ Add device, top right of every page)

One place to add anything, with no addresses to type:

- It looks around the house (home network and Bluetooth, about a minute) and
  lists what the hub can add: **TP-Link Kasa plugs** and **Tasmota / Shelly
  switches** (one tap; asks for a password only if the device has one), **cameras**
  (asks for the camera's password and checks it), **Bluetooth Mesh lights**
  ("Set up" turns Bluetooth Mesh on, then Add), and **phones** for "who's home"
  (type whose phone it is). Devices already in EspDomo are left out.
- **Z-Wave**: press Start, then the button on the device. It explains what to
  do when nothing answers.
- Right after adding, it asks for a **name and a room**.
- A Tasmota or Shelly switch it didn't find can be added by its address.
- **Tuya / Smart Life devices** that announce themselves (a Sunbeam heated
  mattress pad, Tuya plugs): Add asks for the device's local key (below).
- Things it recognises but can't control yet (ESPHome, Hue, Matter devices,
  Tuya devices not heard announcing themselves) are listed with a short reason, so nobody
  wonders why their plug isn't there.

**By itself**, the hub looks at the home network 2 minutes after it starts and
then every 6 hours (task `autoscan`, stack in PSRAM). When it finds a plug,
switch, camera or Bluetooth light it can add and hasn't mentioned before, it sends one
notification (🔔, and push if set up), and the ＋ Add device button shows how
many are waiting. It remembers the last 64 hardware addresses it told you about
(NVS `disc`), so each device is mentioned once.

### Cameras (Cameras page)

IP cameras that speak the Sercomm / VistaCam HTTP API (VistaCam 700 = Sercomm
RC8110) are a second provider next to Z-Wave. Add one with its address and
login (**Test** checks it first). Each shows as a tile with a picture
refreshed every few seconds; click it for a live view (about 1.5 pictures a
second). The hub fetches the pictures itself (task `cam`, kept in PSRAM), so
the browser never needs the camera's password and a slow camera never holds
up the web server. A camera nobody is looking at is checked once a minute; it
goes `unavailable` when it stops answering. These cameras sometimes hang
their picture service while the rest of the camera still answers (snapshots
come back "503 Service Not Available"); after 3 minutes of that the hub
restarts the camera itself, at most once every 30 minutes. Cameras get names and rooms like
any other device, and are in the one-file backup (with their logins, like the
MQTT settings). The ESP can't record or decode H.264, so only JPEG snapshots
are used.

```
GET  /api/cams                        {"cameras":[{id,name,host,user,has_pass,online,model,mac,error?}]}
POST /api/cams                        {"name","host","user","pass"} adds; with "id" changes (no "pass" = keep it)
POST /api/cams/test                   the same body (or {"id"}): {"ok":true,"model"} or {"ok":false,"error"}
POST /api/cams/{id}/delete
GET  /api/cams/{id}/snapshot[?live=1] the newest JPEG (header X-Frame counts pictures); live=1 fetches back to back
POST /api/cams/{id}/motion            {"enable":true}: point the camera's motion notification at the hub
                                      ({"previous_address"} says where it went before); false stops listening
GET  /api/cams/{id}/motion?key=K      called by the camera on motion (no web password; K is per camera)
```

**Motion.** The camera pushes motion events to one web address (its
HTTP_NOTIFY setting; a Vera points it at itself). **Motion** in the camera
list points it at the hub instead, which adds a `cam_N_motion` motion sensor
that turns off 30 s after the last event. The camera must already have a
motion event that notifies (Vera sets one up). After a restart the hub checks
the address and fixes it if its own IP changed.

**Set up over Wi-Fi (no router, no cable).** A camera that was on another
network (such as a Vera's own Wi-Fi) can be moved to the home network from
the hub alone: reset the camera (hold reset ~10 s) and press **Set up over
Wi-Fi** in the camera list. A reset Sercomm camera looks for an open network
named `ANY` (its factory setting; seen in its probe requests), so the hub opens
exactly that, on the home network's channel next to its normal connection.
(The other way, "use the camera's WPS button", opens `EspDomo-XXXX-cam` with a
WPS push-button window; the VistaCam 700's WPS 1.0 didn't pair with the
ESP32's registrar.) The camera joins, the hub logs in (`administrator`, no password
after a reset), writes the home network's name and password into the camera's
`WIRELESS` settings (`wlan_type=1`, `wlan_essid`, `wlan_security=2`
WPA/WPA2-PSK, `wpa_ascii`, `wlan_channel=0`), restarts it, closes the hotspot, finds the camera on the home network
by its MAC and adds it, or puts it in place of the entry picked ("replacing
…"). Cameras' MACs are saved, so a camera is known again at a new address.
While the WPS window is open the ESP32's radio stops the hub's own traffic on
the home network, so the window closes the moment the camera has the details
(or after 2 minutes); the page catches up.

```
GET  /api/cams/setup                  {"state":"idle|waiting|joined|hold|configuring|moving|done|failed","step","error"?,"mac"?,"ip"?,"id"?}
POST /api/cams/setup                  {"replace"?:"cam_N","open_ssid"?:"ANY","pin"?,"pass"?,"hold"?}: open the hotspot
                                      (open_ssid: an open one with that name, no WPS; pin: WPS PIN mode; "hold" stops once the camera is on it)
POST /api/cams/setup/listen           {"secs"}: the hotspot without WPS, recording who asks for WPS (GET shows "heard")
POST /api/cams/setup/continue         go on from hold, or try writing the camera's Wi-Fi again after a failure
POST /api/cams/setup/cancel           stop and close the hotspot
POST /api/cams/setup/raw              {"path"}: GET a page of the camera while it is on the hotspot
```

A reset camera has no password and loses its motion notification: set one under
**Picture** (below) and press **Motion** again.

**Picture** on a camera's card:

- **Picture size and quality**, kept by the hub. The default is 1280 × 720 at
  the best quality (about 130 KB a frame). That is the camera's full, widest
  view: 640 × 480 and 320 × 240 are crops of its middle. Live view uses these;
  dashboard pictures use the same size at low quality (about 50 KB) so the page
  stays quick.
- **The camera's own settings**, read from it and written back to it: night
  vision (automatic, always day, always night), infrared light level, lighting
  type, brightness, sharpness, contrast, colour, mains frequency, upside down,
  mirror, date and time on the picture, and the status light.
- **Camera password**: sets the camera's administrator password and has the hub
  log in with it from then on.

```
GET  /api/cams/<id>/settings   {"size","quality","camera":{...}} ("camera_error" if unreadable)
POST /api/cams/<id>/settings   {"size"?,"quality"?,"night"?,"flip"?,...}: only what changes
POST /api/cams/<id>/password   {"pass"}: "protected" says whether the camera now asks for it
```

Camera pictures are sent by two worker tasks, not the web server's own task, so
a large picture (or waiting for one from a camera that is offline) doesn't hold
up the rest of the page.

### Kasa plugs (＋ Add device, or Devices › Nearby → Add)

TP-Link Kasa Wi-Fi plugs and switches (HS100, HS103, HS105, HS110, KP115,
HS200 …) are a third provider, controlled on the home network with no cloud
account: JSON over TCP port 9999 (the Kasa local protocol). Run a scan and
press **Add** next to a "TP-Link Kasa device"; the hub checks that a plug
answers there and takes its name. Each plug is a switch (device `kasa_<n>`,
entity `kasa_<n>_switch`); plugs with energy monitoring also get Power (W)
and Energy (kWh). The `kasa` task reads every plug every 10 s and sends on /
off as soon as it is asked. They work in rooms, groups, automations and
history like any other switch, and are in the one-file backup and
published over MQTT like every other hub device. Power strips
(HS300, KP303) and Kasa bulbs are not handled yet, nor plugs on the newer
"KLAP" firmware that turned the local protocol off.

```
GET  /api/kasa                 {"plugs":[{id,name,host,online,alias,model,mac,on,energy,error?}]}
POST /api/kasa                 {"host","name"?} adds (checks it first); {"id","name"} renames
POST /api/kasa/{id}/delete
```

### Tuya / Smart Life devices: Sunbeam heated mattress pad (＋ Add device)

Tuya devices announce themselves every few seconds on UDP 6666 / 6667 (their
device id, product and protocol version, no key needed); the hub listens all
the time (task `tuya_udp`) and **Scan** shows what each one said. Controlling
one takes its **local key**, a 16-character secret the Tuya cloud gives the
device when it is set up in the Smart Life / Tuya Smart app. The hub then
talks to it directly on TCP 6668 (protocol 3.3, AES), with no cloud: task
`tuya` reads each device every 20 s and sends a change right away. Devices are
`tuya_<n>`, entities `tuya_<n>_dp<data point>`, and they are in the one-file
backup with their keys. Protocol 3.4 / 3.5 devices are listed but not
controlled yet.

What a device shows follows from the data points it reports:

- **Sunbeam heated mattress pad** (Wi-Fi module WBR3): Heat (switch), Heat
  level (select 1–10), Preheat (switch), Auto off (select 30 min … 10 h, Stay
  on), Turns off in (minutes), Preheat time left (minutes), Safety hold
  (diagnostic). A dual pad has each of these per side (Side A / Side B) plus a
  master Power, level and preheat. The pad's own safety rules still apply:
  after being switched on remotely it holds the heat at level 4 or lower until
  someone presses a button on its controller.
- **Plugs**: one switch per outlet, Power (W) and Voltage (V) when reported.

**Getting the local key** (once per device; the key changes if the device is
reset and set up again):

1. Set the device up in the **Smart Life** app (if it is in another app now,
   remove it there first).
2. Make a free developer account at iot.tuya.com, create a Cloud project in
   your region, and under *Devices → Link Tuya App Account* scan the QR code
   with the Smart Life app.
3. On a computer: `pip install tinytuya`, then `python -m tinytuya wizard` with
   the project's Access ID and Secret. It writes `devices.json`, which has each
   device's `id` and `key`.
4. In EspDomo: ＋ Add device → the device → paste the key → Add. The hub checks
   the key with the device before saving it ("That key doesn't work for this
   device" otherwise). To change a key later, open the device (Devices, or its
   tile's ⋯) → **Change key**; **Remove device** is next to it.

The key is a secret like a camera password: the API never returns it (only the
backup holds it).

```
GET  /api/tuya                 {"heard":[{ip,dev_id,product,version,name?,heard_s,added?}],
                                "devices":[{id,name?,dev_id,ip,product,version,online,error?,kind,dps}]}
POST /api/tuya                 {"dev_id","key","name"?,"ip"?} adds (checks the key with the device first);
                               {"id","name"?,"key"?,"ip"?} changes one
POST /api/tuya/{id}/delete
```

### Tasmota and Shelly switches (＋ Add device)

Wi-Fi relays with an open local web API, no cloud and no keys (task
`netplug`, plain HTTP on port 80, stack in PSRAM):

- **Tasmota**, any brand: the usual way to free a Tuya / Smart Life plug from
  the cloud is to flash it with Tasmota (tuya-convert on older plugs, or a
  serial adapter), after which the hub adds it in one tap. Read with
  `Status 0`, switched with `Power<n> On|Off`. A web password (Tasmota's
  `WebPassword`, user `admin`) is sent in the query.
- **Shelly** Gen1 (`/status`, `/relay/<n>`; a login is sent as basic auth,
  user `admin`) and Gen2 / Plus / Pro / Gen3 (`/rpc/Shelly.GetStatus`,
  `Switch.Set`). Gen2 devices with their password turned on aren't handled
  yet (they need digest login): turn it off in the Shelly app.

Each relay is a switch (device `plug_<n>`, entity `plug_<n>_switch`, then
`_switch_2` …); devices that measure also get Power (W) and Energy (kWh)
(`plug_<n>_power`, `plug_<n>_energy`). The hub reads each one every 10 s and
switches as soon as it is asked. The network scan asks every device with a
web page and nothing else that says what it is (`/shelly`, then Tasmota's
`/cm`), so they're found without mDNS. In the one-file backup as
`platform.plugs` (with passwords). Shelly dimmers, covers and sensors aren't
handled.

```
GET  /api/plugs                {"plugs":[{id,name,host,kind,channels,meter,label,model,sw,mac,has_pass,online,on:[bool…],error?}]}
POST /api/plugs                {"host","name"?,"pass"?} adds (asks the device what it is first; a device with a
                               password answers {"error","needs_pass":true}); {"id","name"?,"pass"?,"host"?} changes
POST /api/plugs/{id}/delete
```

### Presence (＋ Add device → phones, or Devices › Nearby → Track)

Shows whether a phone (or anything else on the home network) is home or
away, with nothing to install on it. Run a scan and press **Track** on the
device's row. Every 15 s the `presence` task flushes the hub's ARP table and
asks the device's last address, twice; anything answering from the device's
hardware (MAC) address is home. A device that has not answered for 2 min, or
whose address is unknown, is looked for across the whole network (at most
every 5 min), so a new address from the router is found. Silence for
`away_after` seconds (default 600) means away. Each device is a
`device_tracker` entity (`presence_<n>_tracker`, states `home` / `not_home`,
attributes `source_type: router`, `mac`, `ip`, `last_seen`) for rooms,
automations ("when everyone is away") and history, and the list is in the
one-file backup.

Phones use a private Wi-Fi address per network. It stays the same on one
network unless the phone rotates it (iPhone: Settings → Wi-Fi → (i) →
Private Wi-Fi Address → "Fixed" or "Off", not "Rotating"; Android:
"Use randomized MAC" is per network and fixed by default). A sleeping phone
may skip a check now and then, which is why away takes minutes.

```
GET  /api/presence             {"devices":[{id,name,mac,away_after,ip?,state,seen?}]}
POST /api/presence             {"name","mac","ip"?,"away_after"?} adds; with "id" changes
POST /api/presence/{id}/delete
```

### Bluetooth Mesh lights (＋ Add device, or Devices › Nearby → Find new lights)

Bulbs sold as "Bluetooth Mesh" that normally join an Amazon Echo (Sengled
and others) speak the Bluetooth SIG Mesh lighting models, so the hub can be
their mesh instead: it is the provisioner (it joins each bulb to its own mesh,
with keys it makes and keeps) and switches them, sets brightness, colour (HSL)
and white warmth (CTL) with no cloud and no Echo. Press **Find new lights**:
a bulb that has never been set up, or has been reset, shows up as "New
light"; **Add** joins it, reads what it can do, gives it the key and binds
its models, and it appears as a `light` (`mesh_<n>_light`, colour modes
`hs` / `color_temp` / `brightness` as the bulb has them). The `mesh` task
reads every light every 30 s. **Remove** resets the bulb (it can then be
added to the hub or to Alexa again).

A bulb belongs to one mesh: one already set up with an Echo must be reset
first (usually by switching the power off and on several times quickly:
see the maker's instructions), and is then no longer in Alexa. Bluetooth comes on with the first
**Find** (or at start when there are lights) and stays on: it takes about
50 KB of internal RAM, which is why Wi-Fi / lwIP buffers, mDNS and all JSON
live in PSRAM. The Bluetooth part of a scan then listens through the mesh
stack. The mesh keys are kept by the Bluetooth stack in the `nvs` partition
and are not in the one-file backup.

```
GET  /api/mesh                 {"running","starting","error"?,"lights":[...],"found":[{uuid,rssi,gatt,oob,age}],"adding"?}
POST /api/mesh/find            turns Bluetooth Mesh on and listens for new lights
POST /api/mesh                 {"uuid","name"?} adds a light that was heard
POST /api/mesh/{id}            {"name"} renames
POST /api/mesh/{id}/delete     resets the bulb and forgets it
```

### 433 MHz sensors (CC1101 radio, optional)

A CC1101 radio module wired to the S3 lets the hub hear 433.92 MHz sensors
directly. Wiring (3.3 V only): CSN GPIO10, MOSI GPIO11, SCK GPIO12, MISO
GPIO13, GDO0 GPIO4 (the received signal), GDO2 GPIO5. At start the hub
looks for the chip; with none it carries on without it. When it is there,
the `rf433` task listens all the time: GDO0 edges are timed by an interrupt,
each burst is cut into pulses and gaps, and bursts that look like a real
code (regular pulse widths, at least 16 bits, repeated) are kept; noise is
counted and dropped.

**Govee water leak sensors** (H5054 and the like, 433 MHz) are decoded, both
the older parity format and the newer CRC format. A sensor appears as a hub
device the first time it sends (press its button, or it sends on a leak or
a battery change: newer ones send nothing in between) as `rf433_govee_<id>`,
with a `moisture` binary sensor (or `door` for Govee door sensors), battery
and signal. They are remembered across restarts and show up in Home
Assistant like every other device. Govee's 900 MHz sensors (H5059) can't be
heard by a 433 MHz radio.

Signals are read as pulse width (PWM), pulse position (PPM) or Manchester
(pulses and gaps of one and two half-bits; decoded as rtl_433 does, a fall
mid-bit = 1), so an unknown sensor's hex is its real bits.

**Cotech FT0203 / 18-3676 anemometer** (wind only, Manchester, a frame every
16 s; checked against a real frame by its CRC). The first one heard appears as
`rf433_wind_<id>` "Anemometer": wind speed and gust (mph), direction, a
low-battery sensor and signal. Its id changes with its batteries, so another
id replaces it once the old one has been quiet for a day.

```
GET  /api/diag/rf433[?raw]      {"running","rssi_dbm","noise_floor_dbm","state","signals_total","noise_bursts",
                                 "signals":[{modulation,bits,hex,rssi,pulses,repeats,short,long,gap}],"govee":[...],
                                 "anemometer"?, with ?raw: "latest_pulses_us" and "recent_bursts" (the last
                                 six whole bursts that held a signal, as heard: for working out new sensors)}
POST /api/diag/rfprobe          looks for a CC1101 on the free pins and reports where it is (409 while listening)
```

**Davis weather station** (Vantage Vue / Vantage Pro2 outdoor unit, North
American 915 MHz). The same CC1101 shares its time between the bands
(`rf_share.c`): the station sends one packet every (40 + id) / 16 s, each on
the next of 51 channels, so once the hub has heard one it knows when and
where the next comes. It leaves 433.92 MHz only for a short window around each
(a few percent of the time), and gives a window up to a 433 MHz signal that is
arriving at that moment (never more than three in a row). Until it has heard
the station (after a restart, or when the station went quiet for about two
minutes) it searches in bursts whose channels are chosen so that together
they cover every timing the station could have: two thirds of the time on
915 MHz for the first ten minutes (found in about two minutes on average),
then a sixth. Sensors that send at random times (leak, door) are heard only on
433 MHz, so they stay on the band the radio comes back to.

The first station a search finds is remembered and appears as a hub device,
`rf433_davis_<id>` "Weather station": temperature, humidity, wind speed, gust
and direction, rain (inches since the hub started; Home Assistant's
`total_increasing` handles the restarts), rain rate, a low-battery sensor and
signal. A CC1101 board made for 433 MHz hears the station much more weakly
than a 915 MHz one would (about -95 dBm here, still decoded).

```
GET  /api/diag/davis            {"sharing","station","mode","band_now","percent_on_915","windows","caught","missed",
                                 "given_to_433","searches","packets","good","stations":[...],"recent":[...]}
POST /api/diag/davis/share?on=1 share the radio with the station (on=0: 433 MHz only)
POST /api/diag/davis?minutes=N[&channel=C][&loose=1]  search by hand: 915 MHz only for N minutes
POST /api/diag/davis/stop       end a search by hand
```

### 802.15.4 radio (ESP32-C6, optional, on the USB hub)

An ESP32-C6 plugged into the USB hub next to the Z-Wave stick gives the hub
an 802.15.4 radio, the one Zigbee and Thread use. For now it runs a
**survey** firmware (`c6/`): it sweeps channels 11-26, measures the energy on
each, counts the Zigbee, Thread and other frames it hears, and sends a beacon
request on each channel to list the networks that answer. The hub reads its
reports over USB (one JSON line each) and keeps the latest per channel. Zigbee
or Thread device support comes next, once there is a device to pair.

The hub programs the C6 itself: post a merged image (`esptool.py --chip
esp32c6 merge_bin` of the `c6/` build, starting with the bootloader). The
hub puts the C6 in its boot loader over USB, writes the image and restarts
it; no button presses. A blank C6 (it restarts over and over) can be
programmed the same way.

The S3's USB host has 8 channels and the hub, the stick and the C6 use all
of them: another USB device on the hub won't open. USB buffers have to be in
internal RAM, so the C6's are one packet each way (512 bytes out while
programming); when the C6 restarts and opening it fails for want of RAM, the
hub tries again every 1.5 s and counts it (`open_failures`).

```
GET  /api/c6[?log]        {"state","firmware":{t:"hello",fw,ieee,dwell_ms,only},"lines","last_line_s_ago",
                           "sweeps","open_failures"?,"last_open_error"?,"channels":[{ch,ed,frames,rssi_max,zigbee,thread,other}],
                           "networks":[...],"programming"?:{percent,done,failed,message},"log"? (with ?log)}
POST /api/c6/cmd          {"line":"dwell 30000" | "only 15" | "only 0" | "hello"}: time per channel (ms),
                          one channel or all; 409 when the C6 isn't connected
POST /api/c6/flash        merged image (application/octet-stream): 202 programming; watch /api/c6
GET  /api/diag/usb        [{addr,id:"vid:pid",class,speed,hub_port?,maker?,product?,kind?}]: what is on the USB hub
```

### Signal strength (Devices › Signal)

How well the hub hears each device, to find the ones with a weak link. A map puts the hub
in the middle and each device as far out as its signal is weak (rings: Strong, OK, Weak);
a Z-Wave device that reaches the hub through another one is drawn through it. Below it, a
list puts the weakest first, each with a bar, its reading and what to try. Tap a device for
its settings. It refreshes every 20 s while open.

- **Z-Wave**: the signal of its messages (a running average, with the lowest and highest
  since the hub started), judged by the room it has to spare above the background noise the stick measures (asked
  every 5 minutes) or above about −100 dBm, the weakest the stick hears at all, whichever is
  higher: 20 dB or more is strong, 10–20 OK, under 10 weak. From the
  stick's report after each message the hub sends: the route (direct or through which
  devices), speed and attempts. When 1 in 5 messages to a device fail, it's rated a step lower.
  Readings are kept across restarts (saved a minute after the first, then every 6 hours) and
  shown dimmed with their age once they're older than 15 minutes. A sleeping device gets a
  fresh reading each time it wakes up (the hub's "go back to sleep" message is reported too).
  Every hour the hub also asks the stick which devices each one hears directly (its
  neighbours, `GetRoutingInfo`, one device every 20 s), shown as "hears …".
- **Wi-Fi**: Kasa plugs report their signal (−65 dBm or better strong, to −75 OK), and so
  does the hub's own link to the router. Cameras report theirs in percent
  (`/adm/wireless_status.cgi`, every 5 minutes; 60 % or better strong, to 35 OK).
- **Wi-Fi, as the hub hears it**: devices that don't tell their signal (Tuya, Tasmota / Shelly,
  cameras that don't support it, Tuya devices not added yet) are measured by listening: every
  5 minutes the hub's Wi-Fi takes 6 s to note how strongly it hears each device sending to the
  same router (promiscuous mode, data frames to the router only; nothing is sent and the hub
  stays connected). That's the hub's view, not the router's. A device is matched by its address
  (from the last network scan or the hub's ARP table). `GET /api/wifi/heard` lists them.
  Skipped while a scan runs or a hotspot of the hub's own is up.
- **Bluetooth**: the bulb's last reply as the hub heard it, or its own "I'm here" broadcasts
  (mesh proxy adverts for the hub's network, heard without asking it anything), whichever is
  newer (−75 dBm or better strong, to −88 OK). The bulb's Bluetooth address is learnt from
  them when only one bulb could be sending.
- Devices still without a reading are named under the list, with why.

### Scan (Devices › Nearby)

Finds what is around the hub and guesses what each thing is and how it talks:

- **Home network**: every device that answers on the hub's /24 (an ARP sweep,
  twice, so sleeping phones get a second chance), its maker from the first half
  of its hardware address (a home-device subset of the IEEE registry, made by
  `tools/gen_oui.py`), names from mDNS (AirPlay, Cast, printers, HomeKit …) and
  a check of 15 telling TCP ports: Tuya 6668, TP-Link Kasa 9999, Vera 3480,
  Echo 4070 + 55443, Cast 8009, AirPlay 7000, iPhone 62078, cameras 554,
  printers 631 / 9100, MQTT 1883, Home Assistant 8123, web 80 / 443. A
  device with only a web page is asked whether it's a Shelly or Tasmota.
- **Nearby Wi-Fi**: networks in range (2.4 GHz), signal, channel, security, maker.
- **Bluetooth**: Bluetooth LE devices advertising nearby (10 s), named by their
  manufacturer data and services: Apple (iPhone, AirPods, Find My beacons),
  Matter devices waiting to be set up, Tile, BTHome, Xiaomi, Google Fast Pair …

Above the results, the same map as **Signal strength** shows the ten strongest
Wi-Fi networks (■) and ten strongest Bluetooth devices (◆): closer to the hub
means a stronger signal, and weak ones are drawn dashed. The Wi-Fi and
Bluetooth tables give each one bars and Strong / OK / Weak next to its dBm.

Bluetooth (NimBLE, observer only) is switched on only for the scan and off
after. A full scan takes a minute or two; the lowest free internal RAM seen
during one is about 27 KB. Zigbee and Thread need the 802.15.4 radio (the
ESP32-C6, below).

```
POST /api/scan   {"network","wifi","bluetooth": true|false (default true)}   starts one (409 while one runs)
                 hosts and bluetooth entries EspDomo could take have "add": kasa | tasmota | shelly | camera |
                 presence | mesh_light | tuya (or esphome | hue | matter: recognised, not handled yet); hosts already
                 in EspDomo also have "known": true; a Tuya device heard announcing itself also has
                 "tuya": {id, product, version}
GET  /api/scan   {"running","phase","started","finished","hosts":[{ip,mac,vendor,name,kind,protocol,ports,services}],
                  "wifi":[{ssid,bssid,vendor,rssi,channel,security,connected}],
                  "bluetooth":[{address,random,rssi,name,maker,kind,protocol,uuids}],"errors":{network,wifi,bluetooth}}
```

### 4. Z-Wave page rules (/zwave)

Under **Automations**, click **+ Add**. Pick a device and one of its values,
a condition, and what to set. Examples:

- When *Front door · Access Control* is *22* (open) → set *Hall light* to *1*
- When *Bedroom sensor · Temperature* is above *25* for *300* s → set *Fan* to *1*
- When *Remote · Scene 1* is *0* (pressed) → set *Lamp · Dimmer* to *99*

Conditions compare numbers. For values shown as words, the hint next to the
value gives the numbers, e.g. *now: door closed (23) · 22 = door open,
23 = door closed, 0 = idle*.

A condition fires once, when it becomes true; it fires again only after it
has been false. A new, edited or re-enabled automation starts from the
current reading: one whose condition already holds waits for it to become
false and then true again. After a reboot, the first readings only tell the
rules the current state: an automation doesn't fire again just because the
ESP32 restarted. Editing a disabled automation keeps it disabled. "For N seconds" means the condition must stay true that
long (at most 7 days). A meter's readings (W, V, A, kWh) are separate
values: a rule on *Power W* ignores the voltage reports. Rules run on the ESP32, so they keep working without the browser,
and they're saved per Z-Wave network.

Choose **Trigger: a time of day** for schedules (e.g. *At 07:00 on weekdays
→ set Kitchen light to 1*). Set your time zone under **Settings →
General → Time zone** (a preset, or a POSIX TZ string such as `CET-1CEST,M3.5.0,M10.5.0/3`;
names like `Europe/Berlin` are turned into that for the common zones, others
are refused because the ESP32 would silently stay on UTC). The clock comes from internet time (pool.ntp.org). If the network
has no internet, opening the web UI lends the device the browser's clock.
A reboot loses that, so open the UI once afterwards. If the Z-Wave stick is
restarting at a rule's time (automatic recovery, a region change), the rule
runs as soon as the stick is ready again (up to 90 minutes late).

**+ Also set another device** adds up to three more devices to the same
automation (e.g. *At 23:00 → turn off the porch, hall and kitchen lights*).

Tick **Only between** to limit any rule to a time window, e.g. *When Hall
motion is 255 → set Hall light to 30, only between 22:00 and 06:00*. A
window may cross midnight. If the device doesn't know the time yet, it
ignores the window and the rule fires. **Run** ignores the window.

### 5. MQTT / Home Assistant

Settings → Home Assistant (MQTT), or on the console: `mqtt mqtt://192.168.1.10:1883 user password`.
Devices then appear in Home Assistant automatically, through MQTT discovery.

**No broker yet?** Tick **Run the broker on this hub**: the hub runs Mosquitto itself on port
1883 (user `espdomo`, a password it makes up once and shows there) and connects to it. In Home
Assistant add the MQTT integration with the hub's address (or its Tailscale address), port 1883
and that login. Clients without the login are refused. It's in the one-file backup, password
included, so a restored hub keeps working with Home Assistant. Costs about 80 KB of flash; its
data stays in PSRAM.

Names and rooms given in the hub (device settings) are what Home Assistant shows, and a rename
is sent again. A thermostat's target follows its mode, as Home Assistant expects: one target
(the heating or cooling setpoint) in heat or cool, a low / high range in auto
(`<prefix>/node<id>/climate<ep>/target|low|high`, with `/set`).
`mqtts://` works with brokers whose certificate is signed by a public CA (it
is checked against the built-in CA bundle); a self-signed broker certificate
is refused. If the client can't connect, the MQTT tab shows why.
Turning MQTT off or changing the topic prefix publishes `offline` on the old
`<prefix>/status`, so Home Assistant marks the old entities unavailable.
Binary sensors get their Home Assistant class (door, motion, moisture, smoke…).
Notification sensors turn on only for the matching events: a motion sensor's
tamper (cover opened) event is not motion, and a smoke alarm's test is not smoke.

How devices appear in Home Assistant:

| Z-Wave | Home Assistant |
|---|---|
| Binary Switch | switch; siren for devices whose class is Siren (e.g. Aeotec Siren Gen5: also tones 1–5 and volume, through its parameter 37) |
| Multilevel Switch | light (dimmer); cover for shade/blind motors; fan for fan controllers (from the device class) |
| Thermostat Mode + Setpoint + Operating State (+ Fan Mode, Fan State) | one climate entity (mode, target temperature, heat/cool range, current temperature, heating/cooling, fan auto/on and whether the fan runs) plus a number per setpoint. Only the modes and fan modes the thermostat says it supports are offered |
| Multilevel Sensor, Meter, Battery | sensor (energy as total_increasing) |
| Binary Sensor, Notification | binary_sensor with its class (from the sensor type, or a table of known models such as the Aeotec Recessed Door Sensor Gen5) |
| Basic Set from a sensor with Binary Sensor | updates that binary sensor (many door sensors report only this way) |
| Basic Set from older sensors | binary_sensor (only for sensor devices with no Notification / Binary Sensor) |
| Central Scene, Scene Activation | event (button presses / "scene N activated") |
| every device | diagnostics: node status (alive / asleep / dead) and signal strength; Refresh values button |
| devices with Indicator | Identify button (the device blinks) |
| battery devices | Battery low binary sensor |

```
zwave/status                          online / offline
zwave/node5/status                    online / offline (offline = dead device)
zwave/node5/0_37_0_0                  value of node 5, endpoint 0, CC 0x25 (decimal), prop 0
zwave/node5/0_37_0_0/set              ON / OFF / number   (setpoints in degrees, modes by name or number)
zwave/node5/diag                      {"status":"alive","rssi":-62}
zwave/node5/identify/set              identify / refresh (any payload)
homeassistant/<type>/espdomo_<home>_<node>/<key>/config
zwave/gateway/state                   {"nodes","inclusion","healing","uptime_s","heap_kb","rssi"} every minute
zwave/gateway/<cmd>/set               include / exclude / stop / heal / backup (any payload)
```

Publish `/set` commands without the retain flag: a retained command would be
replayed by the broker on every reconnect, so the controller ignores it (and
logs a warning). A command that can't be handed to the controller within
250 ms is dropped with a warning and counted as `sets_dropped` in
`/api/status`.

Home Assistant also gets an **EspDomo controller** device. It has buttons for
Add device, Remove device, Stop add/remove, Heal network and Back up
controller, and diagnostic sensors (uptime, free memory, WiFi signal, device
count, inclusion state). Z-Wave devices are listed as connected through it.

When a device is removed (excluded, removed as failed), its entities are
removed from Home Assistant too. This only happens if MQTT is connected at
the time.

**Everything else, too.** The hub's other devices go to Home Assistant the same way, with the
names and rooms given in the hub: Kasa, Tuya, Tasmota and Shelly plugs (switch), the Bluetooth
Mesh bulb (light with brightness, colour and white temperature), cameras' motion
(binary_sensor; the pictures stay in the hub), phones (device_tracker home / away), groups,
helpers (toggle → switch, dropdown → select, timer → sensor), scenes (activate from HA) and
the alarm panel (arm / disarm from HA; with a PIN set, HA asks for it and the hub checks it).
New, renamed or deleted ones are sent within a minute.

```
zwave/hub/<entity>/state              {"state":"on","attrs":{...},"avail":"online"} (a light: HA's JSON light form)
zwave/hub/<entity>/where              home / not_home (phones)
zwave/hub/<entity>/set                ON / OFF, a JSON light command, an option, a number, PRESS,
                                      {"action":"ARM_AWAY","code":"1234"}
homeassistant/<type>/espdomo_<home>_<device>/<entity>/config
```

### Tailscale remote access (Settings → Remote access)

The hub can join your [Tailscale](https://tailscale.com) tailnet, so its web
page and API are reachable at its tailnet address (`http://100.x.y.z/`) from
your phone or laptop anywhere, without opening ports on your router. It uses
[MicroLink](https://github.com/CamM2325/microlink), a Tailscale-compatible
WireGuard client for the ESP32.

1. Tick **Join my tailnet** and save. Without an auth key, the section shows a
   **log in to Tailscale** link: open it and approve the hub. This is needed
   once; the hub keeps its keys.
   Or paste an auth key (`tskey-auth-…`, from the Tailscale admin console →
   Settings → Keys) before saving.
2. Once connected, the section shows the hub's address and which of your
   devices are online ("relayed" means traffic goes through Tailscale's relay
   servers rather than directly; it works, just slower).

**Log out** makes the hub forget its tailnet identity (remove the old machine in
the admin console). The web password still applies over the tailnet. Your
tailnet's access rules decide which devices may connect.

Memory: MicroLink's tasks keep their stacks in PSRAM, except the one that
writes flash, so running it costs about 18 KB of internal RAM
(`components/microlink/ESPDOMO.md` lists the changes made to it).

### 6. Serial console

Type `help` at the `zwave>` prompt for the full list. Useful commands:

| Command | What it does |
|---|---|
| `status`, `nodes`, `node 5` | Overview, node table, node details |
| `include` / `exclude` / `stop` | Pairing |
| `on 5`, `off 5`, `dim 5 40` | Control a switch or dimmer (add an endpoint: `on 5 2`) |
| `set <node> <cc> <value> [ep] [prop] [size]` | Generic set, e.g. thermostat heating setpoint 70.5°: `set 7 0x43 705 0 1` |
| `config 5 3 1 1` | Configuration parameter 3 = 1 (1 byte) |
| `raw 5 2501FF` | Send raw command bytes |
| `api GET /api/nodes` | Call the REST API. Escape quotes in JSON bodies: `api POST /api/nodes/5/name {\"name\":\"Lamp\"}` |
| `heal [node]` | Rediscover neighbors (after moving devices) |
| `selftest-ota [web password]` | Reinstall the running firmware through the OTA endpoint (reboots into the other slot) |
| `selftest-mqtt` | Run the MQTT client against a throwaway broker on the board (settings are restored) |
| `selftest [web password]` | Request the web UI and API over loopback (checks the web server without WiFi) |
| `trace on` | Log every Serial API frame |
| `mqtt [uri user pass]` / `mqtt off` | MQTT broker |
| `backup` | Read the stick's NVM (then download it from the web UI; also saved on flash) |
| `backups` | List the backups saved on the ESP32 flash, with hashes |
| `webpass secret` | Password-protect the web UI |
| `region 9` | RF region (0 EU, 1 US, 9 US Long Range…) |

### REST API

Everything the UI does goes through JSON endpoints:

```
GET  /api/status                      controller + system
GET  /api/nodes                       all nodes with values; radio: {tx_ok, tx_failed, rx,
                                       rssi_dbm, rssi_avg_dbm, rssi_min_dbm, rssi_max_dbm,
                                       ack_rssi_dbm, noise_dbm, route:{via:[ids], speed, attempts},
                                       rx_at, tx_at, restored, neighbours:[ids], neighbours_at}
                                       (status: controller.noise_dbm = background noise per channel)
GET  /api/nodes/{id}                  details
POST /api/nodes/{id}/set              {"cc":37,"value":1,"ep":0,"prop":0}
POST /api/nodes/{id}/refresh|interview|ping|remove-failed|heal|identify
GET  /api/nodes/{id}/associations    groups (after a refresh), names, members
POST /api/nodes/{id}/associations/refresh
POST /api/nodes/{id}/associations/add|remove  {"group":2,"node":4,"ep":0}
GET  /api/export                      names, rooms, automations (JSON file)
POST /api/import                      that file back {"force":true} for another network
POST /api/controller/nvm-restore     raw backup file (application/octet-stream)
POST /api/system/time                {"tz":"EST5EDT,M3.2.0,M11.1.0"} or {"epoch":...} or {"lat":40.71,"lon":-74.01}
                                       (location for sunrise / sunset; nulls forget it)
POST /api/network/heal
POST /api/nodes/{id}/name             {"name":"Lamp","location":"Den"}
POST /api/nodes/{id}/raw              {"data":"2501FF","ep":0}
POST /api/inclusion/start|stop        POST /api/exclusion/start|stop
                                       start takes an optional {"code": PIN, DSK or QR text}
POST /api/inclusion/pin               {"pin":"12345"} while controller.security.bootstrap = "pin"
POST /api/inclusion/security/cancel   stop the key exchange (the device stays, unencrypted)
                                       status: controller.security {keys, bootstrap, node, left_s,
                                       requested, granting, dsk_hint, last:{ok,node,granted,why},
                                       smartstart:{listening, entries, waiting}}
                                       nodes: security {level, secure, classes, dsk,
                                       secure_command_classes, decrypt_failures, plain_dropped}
GET  /api/smartstart                  the SmartStart list
POST /api/smartstart                  {"code": QR text or DSK, "name"?, "protocol"?: "mesh"|"long_range"}
POST /api/smartstart/active|remove    {"dsk": "...", "active": false}
GET  /api/security/selftest           {"ok":true}: CMAC and X25519 known answers, run on the chip
POST /api/controller/soft-reset       POST /api/controller/region {"region":9}
POST /api/controller/nvm-backup       then GET /api/controller/nvm-backup.bin
GET  /api/backups                     backups saved on the ESP32 flash
GET  /api/backups/{name}              download one; POST .../{name}/restore | .../{name}/delete
GET  /api/backup/full                 everything in one JSON file (see "One-file backup"); header X-Backup-Kind
                                      full | settings; 409 {"error","need":"controller_backup"} when the saved
                                      controller backup is out of date
POST /api/backup/full/restore[?replace=1]  that file back (application/json): 200 {"result":"ok","zwave":
                                      "reloaded"|"replaced"|"skipped"}; 409 {"need":"replace_stick"} when the stick
                                      has another network and replace=1 wasn't given
GET  /api/events?since=N              activity log
GET  /api/rules                       automations
POST /api/rules                       {"name","trigger":{"node","ep","cc","prop","prop2","op","value","for_s"},
                                       "action":{"node","ep","cc","prop","value"} or "actions":[up to 4 of them],
                                       "only_between":["22:00","06:00"]}  (optional window)
                                       (op: eq ne gt lt ge le changes, or time: {"op":"time","at":"07:30","days":[1..5]})
                                       (prop2: e.g. the meter scale; left out = any; for_s up to 604800)
                                       409 until the stick has reported its Home ID (rules are saved per network)
POST /api/rules/{id}/run|enable|disable|delete
POST /api/system/tailscale           {"enabled":true,"name":"espdomo","auth_key":"tskey-auth-..."} or {"logout":true}
                                       status: /api/status → system.tailscale {enabled,name,has_key,state,ip,
                                       peers:[{name,ip,online,direct}],login_url?,error?}
POST /api/system/reboot|wifi|password POST /api/system/ota (raw .bin body)
                                      (reboot and wifi: 409 while a controller backup/restore runs)
```

`GET /api/status` has `controller.inclusion_left_s` while adding or removing.

#### Hub model (for the hub app, any radio)

The same network as devices and entities in Home Assistant's terms, so a hub
app does not need to know Z-Wave. A Thread/Zigbee co-processor would answer
the same calls with `"provider"` set to its own name.

```
GET  /api/hub/devices                 {"provider":"zwave","seq":N,"devices":[{id,name,manufacturer,model,
                                       sw_version,area,via_device,entities:[{entity_id,domain,name,
                                       device_class,state_class,unit,entity_category,
                                       supported_features,state,attributes}]}]}
                                       seq = the change feed's position as the list was made:
                                       follow /api/hub/changes?since=seq from there
GET  /api/hub/states/{entity_id}      {"entity_id","state","attributes"}
GET  /api/hub/changes?since=N         {"seq","resync","changes":[{seq,type:"state",entity_id,state,attributes} |
                                       {seq,type:"event",entity_id,event_type,data} |
                                       {seq,type:"device"|"device_removed",device_id}]}
                                       keeps the last 128; resync = some were missed or the
                                       hub restarted: read /api/hub/devices again
POST /api/hub/services/{domain}/{service}  {"entity_id":"...", ...service data}
                                       switch, siren: turn_on turn_off toggle
                                       siren (Aeotec Siren Gen5): turn_on {tone 1-5, volume_level 0-1}
                                       light: turn_on {brightness 0-255 | brightness_pct} turn_off toggle
                                       cover: open_cover close_cover set_cover_position {position} toggle
                                       fan: turn_on|set_percentage {percentage} turn_off toggle
                                       climate: set_hvac_mode {hvac_mode} set_temperature {temperature |
                                                target_temp_low + target_temp_high} turn_on turn_off
                                       number: set_value {value}    button: press
                                       homeassistant.turn_on etc. go to the entity's own domain
                                       404 unknown entity, 400 wrong service or data, 409 busy
```

Settings (names, rooms, hidden; kept on the device and in the one-file backup):

```
GET  /api/hub/areas                   {"areas":["Kitchen",...]}  (yours, then devices' own locations)
POST /api/hub/areas                   {"name":"Kitchen"}
POST /api/hub/areas/rename            {"from":"Kitchen","to":"Cook room"}   (merges into an existing one)
POST /api/hub/areas/delete            {"name":"Kitchen"}   (its devices / entities lose the room)
POST /api/hub/areas/order             {"areas":["Hall","Kitchen",...]}   (the dashboard's room order)
POST /api/hub/entities/{entity_id}    {"name","area","device_class","hidden","favorite"}  null or "" = back to the device's own
POST /api/hub/devices/{device_id}     {"name","area"}
```

`/api/hub/devices` then gives `name`, `area`, `device_class`, `hidden` with the
settings applied, and `original_name`, `original_device_class`,
`suggested_area` as the device reports them (`own_area` = the entity's own room).

Ids: device `zwave_<home>_<node>` (the controller is `zwave_<home>`),
entity `zwave_<home>_<node>_<ep>_<cc>_<prop>_<prop2>`, node extras
`..._<node>_x_status|rssi|battery_low|identify|refresh`, controller
buttons and sensors `zwave_<home>_gw_include|exclude|stop|heal|backup|nodes|inclusion`.
States are HA's: `on`/`off`, `open`/`closed`, hvac modes, sensor values,
`unavailable` while the node is dead. For changes, poll `/api/hub/changes`
with the last `seq` you saw. A state that didn't change is not listed again. Central Scene and Scene Activation are
`event` entities (no state). The C contract is
`components/hub/include/hub_provider.h`. The Z-Wave side is `zw_entity.c`.

Every POST must have `Content-Type: application/json` (even with no body).
The two uploads (`/api/system/ota`, `/api/controller/nvm-restore`) need
`application/octet-stream`. Other POSTs get 415. This stops other web pages
open in your browser from sending commands to the device.

Thermostat setpoints are set in tenths (`705` = 70.5). The device's own
unit (°C or °F) is kept.

Firmware update from the PC: `tools/remote.py upload` (below), or
`curl -H 'Content-Type: application/octet-stream' --data-binary @build/espdomo.bin http://espdomo.local/api/system/ota`.
The hub refuses an image for another chip or another project, and refuses
updates while a camera is being set up. A new image is kept once it has been
on the home network for a minute in a row. If it crashes or reboots before then,
or isn't on the network within 10 minutes, the previous firmware comes back
automatically.

### Remote debugging and updates (`tools/remote.py`)

Everything over the network (home Wi-Fi or Tailscale), no USB cable:

```
tools/remote.py info                 firmware, build, uptime, last reset, memory, update state
tools/remote.py log [-f]             the hub's log; -f follows it (and notices a restart)
tools/remote.py upload [image.bin]   update (default build/espdomo.bin), then check the hub
                                     restarted into that build and confirmed it
tools/remote.py crash [--full] [--erase]
                                     the last crash's backtrace with function names
tools/remote.py reboot
```

The hub is `espdomo.local`, or `--host` / `$ESPDOMO_HOST` (a Tailscale address
works); a web password goes in `$ESPDOMO_PASSWORD`. `upload` won't send while
the hub is busy (Z-Wave inclusion, a stick backup, a camera setup) unless
`--force`.

- **Which build runs**: `/api/status` reports `elf_sha` (the start of the
  build's ELF SHA-256), `boot_id` (new each boot) and `ota_state` (`pending`
  until the new image confirms itself, then `valid`).
- **Every build's ELF is kept** as `elf-archive/<elf_sha>.elf` (a post-build
  step in `CMakeLists.txt`), so a crash report from any earlier build can still
  be decoded: `crash` finds the ELF by the crashed build's SHA and names each
  backtrace address with addr2line; `--full` decodes the whole core dump with
  `esp_coredump`.
- **The log survives a restart**: its last 3 KB are kept in RTC memory (kept
  through a crash, a watchdog or a restart, not a power cut), and the next
  boot's log starts with "the end of the previous boot's log". So after a crash
  `log` shows what led up to it.

## Architecture

```
components/zwave_core/   portable C, no ESP-IDF dependency (builds on Linux)
  zw_frame      Serial API framing + parser
  zw_serialapi  request engine: ACK/retransmit/response/callback, timeouts
  zw_ctrl       controller: startup, inclusion/exclusion, recovery, registry
  zw_node       per-node command queues, sleeping nodes, dead detection
  zw_interview  interview stage machine, lifeline, value reads
  zw_cc         command class encode/decode, encapsulation, user operations
  zw_entity     hub model: Z-Wave nodes as provider-neutral devices/entities/services
  zw_mqtt       Home Assistant MQTT discovery (uses zw_entity's mapping)
  zw_api        JSON REST API + event log
components/hub/          hub_provider.h: the contract every radio provider implements;
                         hub_registry: user settings (names, rooms, hidden) for any provider
                         hub_auto: entity automations (triggers / conditions / actions) for any provider
main/
  zw_driver     owns the controller on one task; USB CDC host; reconnects
  storage       node registry, values, rules in its own NVS partition "zwreg", bound to the Home ID
  wifi, web, console, main
test/host/       gcc + ASan/UBSan tests with a simulated stick and devices
```

The controller is single-threaded. The web server and the console never
touch it directly: they call `zw_driver_api()`, which runs the request on
the driver task. Large buffers are in PSRAM.

The web pages are gzip'd at build time (`main/gzip_page.py`; the dashboard is
about 50 KB on the wire instead of 180 KB) and sent with an ETag, so a browser
that already has the page gets a `304` instead of downloading it again. In the
dashboard, anything clicked that sends a request shows a spinner (and a bar at
the top of the page) until the hub answers.

## Tests

```bash
make -C test/host            # builds and runs everything
test/host/build/tests ctrl_  # only tests whose name starts with ctrl_
```

The simulated stick reproduces the real ZST39's capability replies (see
`test/fixtures/`). The simulated devices are a switch, a dimmer, a sleeping
sensor, a two-endpoint power strip and a thermostat. Any of them can do
Security 2 (the joining side of the key exchange, then encrypted traffic),
SmartStart and Long Range. The crypto is checked against FIPS-197, SP 800-38A,
RFC 4493, RFC 3610, NIST CTR_DRBG and RFC 7748 vectors. `TEST_TRACE=1` prints
each test's name as it starts.

The web UI has its own check. It runs the page's JavaScript in V8, with a
minimal DOM, against API responses from the simulator, and clicks the main
controls. It also reads generated Z-Wave QR codes (turned, small, dim,
light-on-dark) with the bundled QR scanner:

```bash
pip install mini-racer qrcode
make -C test/ui
```

## Brand

The logo, icons, colours and their use are in [docs/brand](docs/brand)
([colours and sizes](docs/brand/espdomo-colours.md)): navy `#14284B`, ink
`#F3F5F7`, steel `#8FA9C4` (on navy) / `#3E6A9A` (on light), IBM Plex Sans.
`tools/gen_brand.py` makes the web UI's copies in `main/web/brand/` (favicon on
its navy ground, header logo, app icons for phones); the hub serves them at
`/brand/…` and `/manifest.webmanifest`, so **Add to Home screen** opens the
dashboard like an app with the EspDomo icon.

## License and credits

EspDomo is released under the [MIT License](LICENSE).

It builds on, without including their source in this repository:

- [ESP-IDF](https://github.com/espressif/esp-idf) (Apache-2.0), with its
  bundled [cJSON](https://github.com/DaveGamble/cJSON) (MIT).
- Espressif components `usb_host_cdc_acm` and `mdns` (Apache-2.0), fetched by
  the IDF component manager at build time.
- Apache NimBLE (Apache-2.0), the Bluetooth stack inside ESP-IDF, for the scan.

The weather and place search come from [Open-Meteo](https://open-meteo.com)'s free API
(data CC BY 4.0), fetched by the hub at run time.

It includes, in `components/mosquitto`, the Espressif port of
[Eclipse Mosquitto](https://mosquitto.org) (EPL-2.0 / EDL-1.0; port files Apache-2.0), the MQTT
broker the hub can run for Home Assistant, with a login check and PSRAM use added (listed in
`components/mosquitto/ESPDOMO.md`).

It includes, in `components/microlink`, [MicroLink](https://github.com/CamM2325/microlink)
(MIT) with its bundled [wireguard-lwip](https://github.com/smartalock/wireguard-lwip)
(BSD-3-Clause), with small memory changes listed in `components/microlink/ESPDOMO.md`.

The wordmark in the logo files is IBM Plex Sans (SIL Open Font License 1.1),
converted to outlines; no font files are included.

`components/netscan/src/oui_table.c` is generated from the public IEEE MA-L
registry (manufacturer prefixes of hardware addresses), keeping only makers of
home devices.

Apart from `components/microlink` and `components/mosquitto`, all code here was written for this project. [Z-Wave JS](https://github.com/zwave-js/zwave-js)
(MIT) and the public Z-Wave specifications were used as behavioural references
only; no Silicon Labs SDK code (MSLA) is included.

Z-Wave is a trademark of Silicon Labs. Zooz, Aeotec, VistaCam, Vera, Sercomm
and Home Assistant are trademarks of their owners; they are named only to say
what this works with. This project is not affiliated with any of them.
