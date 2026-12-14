# MicroLink in EspDomo

Vendored from https://github.com/CamM2325/microlink (component `components/microlink`,
v2.3.0, commit ebfd26a, Nov 2026). MIT; the bundled wireguard-lwip is BSD-3-Clause (see
LICENSE files). Used by `main/tailscale.c`.

## Local changes (search for "EspDomo")

The hub runs Z-Wave, WiFi, Bluetooth Mesh and a web server, so internal RAM is scarce. These
changes move MicroLink's memory into PSRAM:

- `src/microlink.c`: the net_io, derp_tx and coord tasks (34 KB of stack) are created with
  `xTaskCreatePinnedToCoreWithCaps(..., MALLOC_CAP_SPIRAM)`, and `ml_task_exit()` deletes them
  with `vTaskDeleteWithCaps()`. wg_mgr keeps an internal stack: it writes the peer cache to
  NVS, and a flash write turns the cache off, which a PSRAM stack can't survive.
- `src/ml_derp.c`: packet copies on the DERP (relayed) path, the frame sent, the payload
  received and the handshake buffers, come from PSRAM (`ml_psram_malloc`), not `malloc`: each
  is under 4 KB, so `malloc` put them in internal RAM, about 180 KB per page load when relayed.
- `include/microlink_internal.h`: wg_mgr's stack is 5.5 KB, not 8 KB (it used under 3 KB).
- `src/ml_wg_mgr.c` (`pending_probes`), `src/ml_filter.c` (`s_sets`, `s_flows`),
  `src/nacl_box.c` (`s_shared_cache`): `EXT_RAM_BSS_ATTR`, about 7 KB.

Before updating MicroLink, check that only wg_mgr writes flash
(`grep -n "nvs_set\|nvs_commit\|nvs_erase" src/*.c`), then redo these changes.
