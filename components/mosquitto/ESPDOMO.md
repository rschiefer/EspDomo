# Mosquitto in EspDomo

Vendored from the Espressif component `espressif/mosquitto` 2.0.28
(https://github.com/espressif/esp-protocols, `components/mosquitto`, commit 73b3293), the ESP32
port of the [Eclipse Mosquitto](https://mosquitto.org) MQTT broker. Dual licensed EPL-2.0 /
EDL-1.0 (`LICENSE.txt`, `edl-v10`, `epl-v20`); the port files are Apache-2.0. Only what the
firmware build uses is kept (the upstream docs, tests, apps, plugins and web pages are left out).
Used by `main/mqtt.c` (Settings → Home Assistant → Run the broker on this hub).

## Local changes (search for "EspDomo")

- `port/broker.c`, `port/include/mosq_broker.h`: `mosq_broker_set_login()` and
  `mosq_broker_login_check()`: one username and password for every client (compared in constant
  time); with a login set, anonymous clients are refused. Upstream allows anyone.
- `mosquitto/src/security.c`: `mosquitto_unpwd_check()` asks `mosq_broker_login_check()` first.
- `mosquitto/lib/memory_mosq.c`: the broker's allocations prefer PSRAM (internal RAM is scarce
  on the hub), falling back to internal RAM.
