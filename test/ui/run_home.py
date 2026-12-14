"""Run main/web/home.html's script in V8 against real hub API responses.

    python run_home.py build/api.json ../../main/web/home.html

Same fake DOM as run_ui.py. Checks the rooms, the tiles, the controls' service calls,
hidden entities, the settings dialog and the live change feed. Exit code 1 on any failed check.
"""
import json
import os
import re
import sys

from py_mini_racer import MiniRacer

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from run_ui import DOM  # noqa: E402


def main():
    api = json.load(open(sys.argv[1]))
    html = open(sys.argv[2]).read()
    script = re.search(r"<script>(.*)</script>", html, re.S).group(1)
    ids = set(re.findall(r'id="([\w-]+)"', html))
    home = api["/api/status"]["controller"]["home_id"]
    seq = api["/api/hub/changes?since=0"]["seq"]
    # the feed after the first poll: nothing new
    api[f"/api/hub/changes?since={seq}"] = {"seq": seq, "resync": False, "changes": []}
    ctx = MiniRacer()
    ctx.eval(DOM.replace("__API__", json.dumps(api)))
    ctx.eval(script)
    for _ in range(6):
        ctx.eval("0")
    failures = []

    def check(cond, msg):
        print(("ok   " if cond else "FAIL ") + msg)
        if not cond:
            failures.append(msg)

    def errors():
        e = json.loads(ctx.eval("JSON.stringify(__errors.splice(0))"))
        return [x for x in e if not x.startswith("log:")]

    def posts():
        return json.loads(ctx.eval("JSON.stringify(__posts.splice(0))"))

    def settle():
        for _ in range(6):
            ctx.eval("0")

    used = set(json.loads(ctx.eval("JSON.stringify(Object.keys(__ids))")))
    check(used <= ids, f"all element ids used by the script exist in the HTML {sorted(used - ids)}")
    print(ctx.eval('__dump(document.getElementById("rooms"))'))
    check(errors() == [], "no errors while loading")

    rooms = ctx.eval('__find(document.getElementById("rooms"), (e) => e.tagName === "H2").map((e) => e.textContent).join("|")')
    check(rooms == "Hall|Living room|No room", f"rooms in order, no-room last ({rooms})")
    text = ctx.eval('document.getElementById("rooms").textContent')
    check("Desk lamp" not in text, "hidden entity not shown")
    check("Add device" not in text and "Inclusion" not in text, "controller's own entities stay on the Z-Wave page")
    check("Node status" not in text and "Signal strength" not in text, "diagnostic entities not on the dashboard")

    def tile(name):
        return (f'__find(document.getElementById("rooms"), (e) => e.className.split(" ").includes("tile") && '
                f'__find(e, (x) => x.className === "name" && x.textContent === {json.dumps(name)}).length)[0]')

    # switch tile -> switch.turn_on / turn_off
    ctx.eval(f'(() => {{ const i = __find({tile("Switch")}, (e) => e.attrs.type === "checkbox")[0]; i.checked = true; i.fire("change"); }})()')
    settle()
    p = posts()
    sw = f"zwave_{home}_2_0_37_0_0"
    check(p and p[0]["path"] == "/api/hub/services/switch/turn_on" and p[0]["body"] == {"entity_id": sw}
          and p[0]["ctype"] == "application/json", f"switch on -> {p}")

    # a colour light: colour picker sends rgb, the warm/cool slider a colour temperature
    cb = tile("Colour bulb")
    check(ctx.eval(f'__find({cb}, (e) => e.attrs.type === "color")[0].value') == "#ff0000", "colour picker shows the bulb's colour")
    ctx.eval(f'(() => {{ const c = __find({cb}, (e) => e.attrs.type === "color")[0]; c.value = "#00ff80"; c.fire("change"); }})()')
    settle()
    p = posts()
    check(p and p[0]["path"] == "/api/hub/services/light/turn_on" and p[0]["body"] == {"entity_id": "mesh_1_light", "rgb_color": [0, 255, 128]},
          f"colour -> {p}")
    ctx.eval(f'(() => {{ const r = __find({cb}, (e) => e.attrs.type === "range"); r[1].value = "3000"; r[1].fire("input"); r[1].fire("change"); }})()')
    settle()
    p = posts()
    check(p and p[0]["body"] == {"entity_id": "mesh_1_light", "color_temp_kelvin": 3000}, f"white warmth -> {p}")
    check(ctx.eval(f'__find({tile("Dimmer")}, (e) => e.attrs.type === "color").length') == 0, "no colour on a plain dimmer")

    # maker and model under the name, only for devices that name a maker
    def make(name):
        return ctx.eval(f'(__find({tile(name)}, (e) => e.className === "dev make")[0] || {{}}).textContent || ""')
    check(make("Colour bulb") == "Sengled · Colour bulb (Bluetooth Mesh)", f"bulb maker and model ({make('Colour bulb')!r})")
    check(make("Switch").startswith("0x") or " · " in make("Switch"), f"Z-Wave maker and model ({make('Switch')!r})")

    # not responding: a line on the card with when it was last heard; nothing on a working device
    def down(name):
        return ctx.eval(f'(__find({tile(name)}, (e) => e.className === "down")[0] || {{}}).textContent || ""')
    check(down("Colour bulb") == "", f"working bulb shows no warning ({down('Colour bulb')!r})")
    gd = ctx.eval('JSON.stringify(devices.find((d) => d.id === "cam_2") || null)')
    check('"responding":false' in gd, f"offline camera reported as not responding ({gd[:120]})")
    mb = ctx.eval('JSON.stringify(devices.find((d) => d.id === "mesh_1") || null)')
    check('"responding":true' in mb and '"last_seen"' in mb, f"bulb responding with last heard ({mb[:160]})")

    # siren with sounds: the chosen sound and volume go with turn_on
    ctx.eval(f'(() => {{ const t = {tile("Siren")}; const s = __find(t, (e) => e.tagName === "SELECT");'
             f' s[0].value = "4"; s[1].value = "0.33"; const i = __find(t, (e) => e.attrs.type === "checkbox")[0];'
             f' i.checked = true; i.fire("change"); }})()')
    settle()
    p = posts()
    check(p and p[0]["path"] == "/api/hub/services/siren/turn_on"
          and p[0]["body"] == {"entity_id": f"zwave_{home}_9_0_37_0_0", "tone": 4, "volume_level": 0.33}, f"siren on with sound 4, low -> {p}")
    ctx.eval(f'(() => {{ const i = __find({tile("Siren")}, (e) => e.attrs.type === "checkbox")[0]; i.checked = false; i.fire("change"); }})()')
    settle()
    p = posts()
    check(p and p[0]["path"] == "/api/hub/services/siren/turn_off" and p[0]["body"] == {"entity_id": f"zwave_{home}_9_0_37_0_0"},
          f"siren off sends no sound -> {p}")

    # light slider -> light.turn_on brightness_pct
    ctx.eval(f'(() => {{ const r = __find({tile("Dimmer")}, (e) => e.attrs.type === "range")[0]; r.value = "40"; r.fire("input"); r.fire("change"); }})()')
    settle()
    p = posts()
    check(p and p[0]["path"] == "/api/hub/services/light/turn_on" and p[0]["body"].get("brightness_pct") == 40, f"dimmer 40% -> {p}")

    # thermostat: mode select and setpoint +
    ctx.eval(f'(() => {{ const s = __find({tile("Thermostat")}, (e) => e.tagName === "SELECT")[0]; s.value = "cool"; s.fire("change"); }})()')
    settle()
    p = posts()
    check(p and p[0]["path"] == "/api/hub/services/climate/set_hvac_mode" and p[0]["body"].get("hvac_mode") == "cool", f"mode -> {p}")
    ctx.eval(f'(() => {{ const b = __find({tile("Thermostat")}, (e) => e.tagName === "BUTTON" && e.textContent === "+")[0]; b.click(); b.click(); }})()')
    ctx.eval("__runTimers()")
    settle()
    p = posts()
    check(p and p[0]["path"] == "/api/hub/services/climate/set_temperature" and p[0]["body"].get("temperature") == 69,
          f"setpoint 68 + 2 x 0.5 -> {p}")

    # thermostat fan: its own select, only the modes the thermostat has
    fans = json.loads(ctx.eval(f'JSON.stringify(__find({tile("Thermostat")}, (e) => e.tagName === "SELECT")[1].children.map((o) => o.textContent))'))
    check(fans == ["Fan auto", "Fan on"], f"fan choices {fans}")
    modes = json.loads(ctx.eval(f'JSON.stringify(__find({tile("Thermostat")}, (e) => e.tagName === "SELECT")[0].children.map((o) => o.value))'))
    check("fan_only" not in modes and "heat" in modes, f"only supported modes {modes}")
    ctx.eval(f'(() => {{ const s = __find({tile("Thermostat")}, (e) => e.tagName === "SELECT")[1]; s.value = "on"; s.fire("change"); }})()')
    settle()
    p = posts()
    check(p and p[0]["path"] == "/api/hub/services/climate/set_fan_mode" and p[0]["body"].get("fan_mode") == "on", f"fan on -> {p}")

    # a thermostat is one card: its temperature and humidity aren't tiles; its details list them and the setpoints
    sep = ctx.eval('__find(document.getElementById("rooms"), (e) => e.attrs && (e.attrs["data-entity"] === "zwave_1a2b3c4d_7_0_49_1_0" || e.attrs["data-entity"] === "zwave_1a2b3c4d_7_0_49_5_0")).length')
    check(sep == 0, f"thermostat's temperature/humidity folded into its card ({sep} separate tiles)")
    ctx.eval(f'__find({tile("Thermostat")}, (e) => e.className === "name")[0].click()')
    rows = json.loads(ctx.eval('JSON.stringify(document.getElementById("edParts").children.map((r) => r.textContent))'))
    check(any(r.startswith("Temperature") for r in rows) and any(r.startswith("Humidity") for r in rows) and
          any(r.startswith("Heating setpoint") for r in rows), f"thermostat details list readings and setpoints ({rows})")
    ctx.eval('(() => { const r = __find(document.getElementById("edParts"), (e) => e.tagName === "TR" && e.textContent.startsWith("Heating setpoint"))[0];'
             ' const i = __find(r, (e) => e.tagName === "INPUT")[0]; i.value = "66"; __find(r, (e) => e.tagName === "BUTTON")[0].click(); })()')
    settle()
    p = posts()
    check(p and p[0]["path"] == "/api/hub/services/number/set_value" and p[0]["body"].get("value") == 66 and
          p[0]["body"].get("entity_id") == "zwave_1a2b3c4d_7_0_67_1_0", f"setpoint from the details -> {p}")
    ctx.eval('document.getElementById("entityDlg").classList.remove("show"); editing = null')

    # show hidden: the hidden entity appears with a badge
    ctx.eval('(() => { const c = document.getElementById("showHidden"); c.checked = true; c.fire("change"); })()')
    text = ctx.eval('document.getElementById("rooms").textContent')
    check("Desk lamp" in text and "hidden" in text, "show hidden lists it with a badge")
    ctx.eval('(() => { const c = document.getElementById("showHidden"); c.checked = false; c.fire("change"); })()')

    # settings: rename the switch, move it, save -> entity + device POSTs
    ctx.eval(f'{tile("Switch")} && __find({tile("Switch")}, (e) => e.className === "name")[0].click()')
    check(ctx.eval('document.getElementById("entityDlg").classList.contains("show")'), "clicking a name opens its settings")
    ctx.eval('document.getElementById("edName").value = "Floor lamp"; document.getElementById("edArea").value = "Hall";'
             'document.getElementById("edSave").click()')
    settle()
    p = posts()
    check(len(p) == 2 and p[0]["path"] == f"/api/hub/entities/{sw}"
          and p[0]["body"] == {"name": "Floor lamp", "area": "Hall", "hidden": False, "favorite": None}
          and p[1]["path"] == f"/api/hub/devices/zwave_{home}_2" and p[1]["body"] == {"name": None, "area": None},
          f"settings saved -> {p}")
    check(not ctx.eval('document.getElementById("entityDlg").classList.contains("show")'), "dialog closes after saving")

    # binary sensor type choice is offered for binary sensors only
    ctx.eval(f'__find({tile("Temperature")}, (e) => e.className === "name")[0].click()')
    check(ctx.eval('document.getElementById("edClassWrap").style.display') == "none", "no type choice for a sensor")
    ctx.eval('document.getElementById("edCancel").click()')

    # live feed: a state change redraws the tile
    ctx.eval(f'__api["/api/hub/changes?since={seq}"] = {{seq: {seq + 1}, resync: false, changes: '
             f'[{{seq: {seq + 1}, type: "state", entity_id: "{sw}", state: "on", attributes: {{}}}}]}};')
    ctx.eval(f'__api["/api/hub/changes?since={seq + 1}"] = {{seq: {seq + 1}, resync: false, changes: []}};')
    ctx.eval("__runTimers()")
    settle()
    on = ctx.eval(f'(() => {{ const t = {tile("Switch")}; return t.className.includes("on") && t.textContent.includes("On"); }})()')
    check(on, "a state change from the feed turns the tile on")

    # rooms dialog: add
    ctx.eval('document.getElementById("btnRooms").click(); document.getElementById("newRoom").value = "Garage";'
             'document.getElementById("btnAddRoom").click()')
    settle()
    p = posts()
    check(p and p[0]["path"] == "/api/hub/areas" and p[0]["body"] == {"name": "Garage"}, f"add room -> {p}")
    check(errors() == [], "no errors")

    # automations: the list describes them in words
    ctx.eval('document.getElementById("btnAutos").click()')
    settle()
    text = ctx.eval('document.getElementById("autoList").textContent')
    check("Lamp follows" in text and "becomes On" in text and "wait 5s" in text, f"automation listed in words ({text[:120]})")
    # a new one: when the Lamp switch turns on, set the Dimmer to 30 %
    ctx.eval('document.getElementById("btnNewAuto").click()')
    check(ctx.eval('document.getElementById("autoEdit").classList.contains("show")'), "editor opens")
    sel = lambda root, i: f'__find(document.getElementById("{root}"), (e) => e.tagName === "SELECT")[{i}]'
    ctx.eval(f'document.getElementById("aeName").value = "Evening";'
             f'(() => {{ const s = {sel("aeTrigs", 1)}; s.value = "{sw}"; s.fire("change"); }})()')
    ctx.eval(f'(() => {{ const s = {sel("aeTrigs", 2)}; s.value = "on"; }})()')
    dim = f"zwave_{home}_8_0_38_0_0"
    ctx.eval(f'(() => {{ const s = {sel("aeActs", 1)}; s.value = "{dim}"; s.fire("change"); }})()')
    ctx.eval(f'(() => {{ const s = {sel("aeActs", 2)}; s.value = "light.turn_on"; s.fire("change"); }})()')
    ctx.eval('(() => { const i = __find(document.getElementById("aeActs"), (e) => e.tagName === "INPUT")[0]; i.value = "30"; })()')
    ctx.eval('document.getElementById("aeSave").click()')
    settle()
    p = posts()
    check(p and p[0]["path"] == "/api/hub/automations" and p[0]["body"] == {
        "name": "Evening", "triggers": [{"type": "state", "entity_id": sw, "to": "on"}], "conditions": [],
        "actions": [{"service": "light.turn_on", "entity_id": dim, "data": {"brightness_pct": 30}}]}, f"new automation -> {p}")
    # an incomplete one is refused in the page
    ctx.eval('document.getElementById("btnNewAuto").click(); document.getElementById("aeSave").click()')
    settle()
    check(posts() == [] and "pick" in ctx.eval('document.getElementById("toast").textContent'), "incomplete automation not sent")
    # time trigger with weekdays
    ctx.eval(f'(() => {{ const s = {sel("aeTrigs", 0)}; s.value = "time"; s.fire("change"); }})()')
    ctx.eval('(() => { const r = __find(document.getElementById("aeTrigs"), (e) => e.attrs.type === "time")[0]; r.value = "06:45";'
             '  const c = __find(document.getElementById("aeTrigs"), (e) => e.attrs.type === "checkbox"); c[0].checked = false; c[6].checked = false; })()')
    ctx.eval(f'(() => {{ const s = {sel("aeActs", 0)}; s.value = "delay"; s.fire("change"); }})()')
    ctx.eval('(() => { const i = __find(document.getElementById("aeActs"), (e) => e.tagName === "INPUT")[0]; i.value = "10"; })()')
    ctx.eval('document.getElementById("aeSave").click()')
    settle()
    p = posts()
    check(p and p[0]["body"]["triggers"] == [{"type": "time", "at": "06:45", "days": [1, 2, 3, 4, 5]}]
          and p[0]["body"]["actions"] == [{"delay_s": 10}], f"weekday time trigger -> {p}")
    # enable switch and run
    ctx.eval('(() => { const i = __find(document.getElementById("autoList"), (e) => e.attrs.type === "checkbox")[0]; i.checked = false; i.fire("change"); })()')
    settle()
    p = posts()
    check(p and p[0]["path"] == "/api/hub/automations/a1/disable", f"disable -> {p}")
    check(errors() == [], "no errors in automations")

    # cameras: tiles, picture refresh, live view
    ctx.eval('document.getElementById("autosDlg").classList.remove("show")')
    ctx.eval('__api["/api/cams/cam_1/snapshot"] = {}; __api["/api/cams/cam_1/snapshot?live=1"] = {};'
             '__headers["/api/cams/cam_1/snapshot?live=1"] = { "x-frame": "7" };')
    porch = tile("Porch cam")
    check(ctx.eval(f'!!{porch} && {porch}.className.includes("cam")'), "camera tile shown, wide")
    hall = ctx.eval('(() => { const r = document.getElementById("rooms").children; let room = "";'
                    ' for (const c of r) { if (c.tagName === "H2") room = c.textContent;'
                    ' else if (__find(c, (x) => x.className === "name" && x.textContent === "Porch cam").length) return room; } })()')
    check(hall == "Hall", f"camera in its room ({hall})")
    check("Offline: no answer from the camera" in ctx.eval(f'{tile("Garage cam")}.textContent'), "offline camera says why")
    ctx.eval("refreshCams()")
    settle()
    check(ctx.eval(f'__find({porch}, (e) => e.tagName === "IMG")[0].src') == "blob:fake", "camera picture loaded")
    # a redraw keeps the same picture element (no flicker)
    same = ctx.eval(f'(() => {{ const a = __find({porch}, (e) => e.tagName === "IMG")[0]; render();'
                    f' return a === __find({tile("Porch cam")}, (e) => e.tagName === "IMG")[0]; }})()')
    check(same, "picture element kept across redraws")
    ctx.eval(f'__find({tile("Porch cam")}, (e) => e.tagName === "IMG")[0].click()')
    settle()
    check(ctx.eval('document.getElementById("liveDlg").classList.contains("show")'), "live view opens")
    check(ctx.eval('document.getElementById("liveImg").src') == "blob:fake", "live picture shown")
    check(ctx.eval('document.getElementById("liveTitle").textContent') == "Porch cam", "live view title")
    ctx.eval('document.getElementById("liveClose").click(); __runTimers()')
    settle()
    check(ctx.eval('live === null && !document.getElementById("liveDlg").classList.contains("show")'), "live view closes")

    # the camera list: add, edit without retyping the password, test, delete
    ctx.eval('document.getElementById("btnCams").click()')
    settle()
    lst = ctx.eval('document.getElementById("camList").textContent')
    check("Online · RC8110" in lst and "Offline: no answer" in lst, f"camera list ({lst})")
    ctx.eval('document.getElementById("btnNewCam").click();'
             'document.getElementById("ceName").value = "Den"; document.getElementById("ceHost").value = " 10.0.0.9 ";'
             'document.getElementById("ceUser").value = "administrator"; document.getElementById("cePass").value = "pw";'
             'document.getElementById("ceSave").click()')
    settle()
    p = posts()
    check(p and p[0]["path"] == "/api/cams" and p[0]["body"] == {"name": "Den", "host": "10.0.0.9", "user": "administrator", "pass": "pw"},
          f"add camera -> {p}")
    ctx.eval('__find(document.getElementById("camList"), (e) => e.textContent === "Edit")[0].click()')
    check(ctx.eval('document.getElementById("cePass").getAttribute("placeholder")') == "unchanged", "edit: password kept unless typed")
    ctx.eval('document.getElementById("ceTest").click()')
    settle()
    p = posts()
    check(p and p[0]["path"] == "/api/cams/test" and p[0]["body"] == {"name": "Porch cam", "host": "192.168.1.60", "user": "admin", "id": "cam_1"},
          f"test camera -> {p}")
    ctx.eval('document.getElementById("ceSave").click()')
    settle()
    p = posts()
    check(p and "pass" not in p[0]["body"] and p[0]["body"].get("id") == "cam_1", f"edit camera -> {p}")
    ctx.eval('__find(document.getElementById("camList"), (e) => e.textContent === "Motion")[0].click()')
    settle()
    p = posts()
    check(p and p[0]["path"] == "/api/cams/cam_1/motion" and p[0]["body"] == {"enable": True}, f"motion on -> {p}")
    ctx.eval('__find(document.getElementById("camList"), (e) => e.textContent === "Delete")[1].click()')
    settle()
    p = posts()
    check(p and p[0]["path"] == "/api/cams/cam_2/delete", f"delete camera -> {p}")
    # camera settings: the hub's picture settings, the camera's own, its password
    ctx.eval('__api["/api/cams/cam_1/settings"] = {size: 4, quality: 1, camera: {night: 0, ir_level: 0, light: 0, brightness: 4,'
             ' sharpness: 4, contrast: 4, saturation: 4, flip: 0, mirror: 0, timestamp: 0, power_line: 60, status_light: 1}};'
             '__find(document.getElementById("camList"), (e) => e.textContent === "Settings")[0].click()')
    settle()
    check(ctx.eval('document.getElementById("camSet").classList.contains("show") && document.getElementById("csetCam").style.display === ""'
                   ' && document.getElementById("csetLed").checked && document.getElementById("csetBrightness").value === "4"'
                   ' && document.getElementById("csetBrightness").children[0].textContent === "−3"'),
          "camera settings dialog shows the camera's settings")
    ctx.eval('document.getElementById("csetSize").value = "3"; document.getElementById("csetNight").value = "3";'
             'document.getElementById("csetFlip").checked = true; document.getElementById("csetSave").click()')
    settle()
    p = posts()
    check(p and p[0]["path"] == "/api/cams/cam_1/settings" and p[0]["body"] == {"size": 3, "quality": 1, "night": 3, "flip": 1},
          f"camera settings saved: only what changed -> {p}")
    check(not ctx.eval('document.getElementById("camSet").classList.contains("show")'), "camera settings close on save")
    ctx.eval('__api["/api/cams/cam_1/settings"] = {size: 4, quality: 1, camera: {}, camera_error: "no answer from the camera"};'
             '__find(document.getElementById("camList"), (e) => e.textContent === "Settings")[0].click()')
    settle()
    check(ctx.eval('document.getElementById("csetCam").style.display === "none"'
                   ' && document.getElementById("csetCamState").textContent.includes("no answer")'),
          "camera settings: an unreachable camera hides its own settings")
    ctx.eval('__postReplies["/api/cams/cam_1/password"] = {result: "ok", protected: true};'
             'document.getElementById("csetPass").value = "s3cret!"; document.getElementById("csetPassBtn").click()')
    settle()
    p = posts()
    check(p and p[0]["path"] == "/api/cams/cam_1/password" and p[0]["body"] == {"pass": "s3cret!"}, f"camera password -> {p}")
    check("now asks for it" in ctx.eval('document.getElementById("csetPassState").textContent'), "camera password: protected")
    ctx.eval('document.getElementById("csetSave").click()')
    settle()
    p = posts()
    check(p and p[0]["body"] == {"size": 4, "quality": 1}, f"camera settings without the camera's own -> {p}")
    check(errors() == [], "no errors with cameras")

    # setting up a reset camera over Wi-Fi: which camera it replaces, start, the progress, stop
    ctx.eval('__api["/api/cams/setup"] = {state: "idle", step: ""}; document.getElementById("btnCamSetup").click()')
    settle()
    opts = ctx.eval('JSON.stringify(Array.from(document.getElementById("csReplace").children).map((o) => o.value))')
    check(json.loads(opts)[:2] == ["", "cam_1"], f"camera setup: replace list {opts}")
    ctx.eval('document.getElementById("csReplace").value = "cam_2"; document.getElementById("csStart").click()')
    settle()
    p = posts()
    check(p and p[0]["path"] == "/api/cams/setup" and p[0]["body"] == {"open_ssid": "ANY", "replace": "cam_2"}, f"camera setup start -> {p}")
    check("joins by itself" in ctx.eval('document.getElementById("csStatus").textContent'), "camera setup: says it joins by itself")
    ctx.eval('document.getElementById("csWps").checked = true; document.getElementById("csStart").click()')
    settle()
    p = posts()
    check(p and p[0]["body"] == {"replace": "cam_2"}, f"camera setup with WPS -> {p}")
    check("WPS button" in ctx.eval('document.getElementById("csStatus").textContent'), "camera setup: says to press WPS")
    ctx.eval('document.getElementById("csWps").checked = false')
    ctx.eval('__api["/api/cams/setup"] = {state: "hold", step: "Couldn\'t set the camera\'s Wi-Fi", error: "the camera refused the request"}; csPoll()')
    settle()
    check(ctx.eval('document.getElementById("csAgain").style.display') == "" and
          "refused" in ctx.eval('document.getElementById("csStatus").textContent'), "camera setup: a failure offers try again")
    ctx.eval('document.getElementById("csStop").click()')
    settle()
    p = posts()
    check(p and p[0]["path"] == "/api/cams/setup/cancel", f"camera setup stop -> {p}")
    ctx.eval('__api["/api/cams/setup"] = {state: "done", step: "added", ip: "192.168.1.77", id: "cam_2"}; csPoll()')
    settle()
    check("192.168.1.77" in ctx.eval('document.getElementById("csStatus").textContent') and
          ctx.eval('document.getElementById("csStart").style.display') == "", "camera setup: done")
    ctx.eval('document.getElementById("csClose").click()')
    check(errors() == [], "no errors with camera setup")

    # groups: listed as a tile, the dialog, a new sensor group
    ctx.eval('document.getElementById("camsDlg").classList.remove("show")')
    check(ctx.eval(f'!!{tile("Downstairs")}'), "group tile shown")
    ctx.eval(f'(() => {{ const i = __find({tile("Downstairs")}, (e) => e.attrs.type === "checkbox")[0]; i.checked = false; i.fire("change"); }})()')
    settle()
    p = posts()
    check(p and p[0]["path"] == "/api/hub/services/switch/turn_off" and p[0]["body"] == {"entity_id": "group_g1_state"}, f"group tile switch -> {p}")
    ctx.eval('document.getElementById("btnGroups").click()')
    settle()
    gl = ctx.eval('document.getElementById("groupList").textContent')
    check("Downstairs" in gl and "Switches · 2 members" in gl, f"group list ({gl})")
    ctx.eval('document.getElementById("btnNewGroup").click()')
    mem = ctx.eval('document.getElementById("geMembers").textContent')
    check("Battery low" in mem and "Switch" not in mem and "Dimmer" not in mem, f"sensor group offers only sensors ({mem[:120]})")
    ctx.eval('document.getElementById("geName").value = "Doors";'
             '(() => { const b = __find(document.getElementById("geMembers"), (e) => e.attrs.type === "checkbox"); b[0].checked = true; })();'
             'document.getElementById("geClass").value = "door"; document.getElementById("geSave").click()')
    settle()
    p = posts()
    check(p and p[0]["path"] == "/api/hub/groups" and p[0]["body"]["name"] == "Doors" and p[0]["body"]["type"] == "binary_sensor"
          and p[0]["body"]["device_class"] == "door" and len(p[0]["body"]["members"]) == 1, f"new group -> {p}")
    # switching kind keeps chosen members that still fit, offers the new kind's
    ctx.eval('document.getElementById("btnNewGroup").click(); document.getElementById("geType").value = "switch";'
             'document.getElementById("geType").fire("change")')
    mem = ctx.eval('document.getElementById("geMembers").textContent')
    check("Switch" in mem and "Downstairs" not in mem, f"switch group offers switches, not groups ({mem[:160]})")
    ctx.eval('__find(document.getElementById("groupList"), (e) => e.textContent === "Edit")[0].click()')
    check(ctx.eval('document.getElementById("geName").value') == "Downstairs", "edit group loads it")
    check(errors() == [], "no errors with groups")

    # history: the logbook and an entity's last 24 h
    ctx.eval('document.getElementById("groupEdit").classList.remove("show"); document.getElementById("groupsDlg").classList.remove("show")')
    now = int(ctx.eval("Math.floor(Date.now() / 1000)"))
    midnight = int(ctx.eval("Math.floor(new Date().setHours(0, 0, 0, 0) / 1000)"))
    hist = {"entity_id": sw, "before": "off", "changes": [[now - 7200, "on"], [now - 3600, "off"], [0, "on"]]}
    # today (even just after midnight) and yesterday evening
    log = {"entries": [[max(now - 60, midnight + 2), sw, "on", "s"], [max(now - 120, midnight + 1), "cam_1_camera", "unavailable", "s"],
                       [midnight - 3600, sw, "off", "s"], [midnight - 3601, f"zwave_{home}_3_x_battery_low", "on", "s"]]}
    ctx.eval(f'__api["/api/hub/history"] = {json.dumps(hist)}; __api["/api/hub/logbook?limit=100"] = {json.dumps(log)};'
             'const __realFetch = fetch; fetch = async (p, o) => __realFetch(p.startsWith("/api/hub/history/") ? "/api/hub/history" : p, o);')
    ctx.eval('document.getElementById("btnLog").click()')
    settle()
    lb = ctx.eval('document.getElementById("logList").textContent')
    check("Today" in lb and "Yesterday" in lb and "On" in lb, f"logbook days ({lb[:200]})")
    check("Porch cam" in lb and "Unavailable" in lb, "logbook names entities and words states")
    check("Battery low" not in lb, "logbook leaves out diagnostics")
    check(ctx.eval('document.getElementById("logMore").disabled'), "no older page when fewer than 100")
    ctx.eval(f'{tile("Switch")} && __find({tile("Switch")}, (e) => e.className === "name")[0].click()')
    settle()
    hb = ctx.eval('document.getElementById("edHist").textContent')
    check("On" in hb and "Off" in hb, f"entity history listed ({hb[:120]})")
    bars = ctx.eval('__find(document.getElementById("edHist"), (e) => e.className === "histbar").length')
    check(bars == 1, "24 h bar for an on/off entity")
    segs = json.loads(ctx.eval('JSON.stringify(__find(document.getElementById("edHist"), (e) => e.className === "histbar")[0].children.map((s) => s.className))'))
    check(segs == ["off", "on", "off"], f"bar segments {segs}")
    check(errors() == [], "no errors in history")
    check(ctx.eval('document.getElementById("edSettings").open') is False, "settings folded away under the history")

    # a numeric sensor: a line chart with low and high; the 7-day switch fetches again
    num = ctx.eval('(() => { for (const d of devices) for (const e of d.entities) if (e.domain === "sensor" && Number.isFinite(parseFloat(e.state))) return e.entity_id; return ""; })()')
    check(num != "", f"a numeric sensor in the fixture ({num})")
    ctx.eval(f'__api["/api/hub/history"] = {json.dumps({"entity_id": "x", "before": "20.5", "changes": [[now - 5000, "21.5"], [now - 2000, "19"]]})}')
    ctx.eval(f'(() => {{ const e = findEntity({json.dumps(num)}); openEntity(e, devices.find((d) => d.entities.includes(e))); }})()')
    settle()
    lines = ctx.eval('__find(document.getElementById("edHist"), (e) => e.attrs.class === "line").length')
    read = ctx.eval('(__find(document.getElementById("edHist"), (e) => e.className === "chartread")[0] || {}).textContent || ""')
    check(lines == 1 and read.startswith("Low 19 ·") and "high 21.5" in read, f"numeric chart ({lines} line, {read!r})")
    ctx.eval('document.getElementById("edR7").click()')
    settle()
    check("on" in ctx.eval('document.getElementById("edR7").className') and "on" not in ctx.eval('document.getElementById("edR1").className').split(),
          "7-day range selected")
    check(ctx.eval('__find(document.getElementById("edHist"), (e) => e.attrs.class === "line").length') == 1, "7-day chart drawn")
    check(errors() == [], "no errors in the numeric chart")

    # tiles say how long ago the state changed
    ctx.eval('document.getElementById("entityDlg").classList.remove("show"); editing = null')
    ctx.eval(f'findEntity({json.dumps(sw)}).last_changed = Math.floor(Date.now() / 1000) - 300; render()')
    ag = ctx.eval(f'(__find({tile("Switch")}, (e) => e.className === "ago")[0] || {{}}).textContent || ""')
    check(ag == "5 min ago", f"tile shows when it changed ({ag!r})")
    ctx.eval(f'(() => {{ const e = findEntity({json.dumps(sw)}); const was = e.state; tookState(e, "unavailable"); e.state = "unavailable"; tookState(e, was); e.state = was; render(); }})()')
    ag = ctx.eval(f'(__find({tile("Switch")}, (e) => e.className === "ago")[0] || {{}}).textContent || ""')
    check(ag == "5 min ago", f"a dropout back to the same state keeps its time ({ag!r})")

    # attention banner and batteries
    ctx.eval('document.getElementById("entityDlg").classList.remove("show"); document.getElementById("logDlg").classList.remove("show"); editing = null')
    att = ctx.eval('render(), document.getElementById("attention").textContent')
    check("Garage cam: not responding, not heard since the hub started" in att and "battery" not in att,
          f"offline camera needs attention, batteries fine ({att})")
    ctx.eval('document.getElementById("btnBatt").click()')
    bl = ctx.eval('document.getElementById("battList").textContent')
    check("87%" in bl, f"battery list ({bl})")
    ctx.eval('for (const d of devices) for (const e of d.entities) if (e.domain === "sensor" && e.device_class === "battery") e.state = "12"; render()')
    att = ctx.eval('document.getElementById("attention").textContent')
    check("battery 12%" in att, f"low battery needs attention ({att})")
    check(errors() == [], "no errors with batteries")

    # scan dialog: start, poll while running, then the three tables
    scan_run = {"running": True, "phase": "finding devices", "hosts": [], "wifi": [], "bluetooth": [], "errors": {}}
    scan_done = {"running": False, "phase": "done", "finished": 1797000000,
                 "hosts": [{"ip": "192.168.1.21", "mac": "00:03:93:aa:bb:01", "vendor": "TP-Link", "name": "Lamp",
                            "kind": "TP-Link Kasa device", "protocol": "Wi-Fi (Kasa local)", "ports": [80, 9999]},
                           {"ip": "192.168.1.1", "mac": "02:00:00:00:00:fe", "kind": "Router", "protocol": "Wi-Fi", "ports": [80]},
                           {"ip": "192.168.1.40", "mac": "AA:11:22:33:44:55", "vendor": "", "kind": "Phone", "protocol": "Wi-Fi", "ports": [62078]}],
                 "wifi": [{"ssid": "Home", "bssid": "02:00:00:00:00:01", "rssi": -40, "channel": 6, "security": "WPA2", "connected": True},
                          {"ssid": "", "bssid": "02:00:00:00:00:02", "rssi": -80, "channel": 1, "security": "open"}],
                 "bluetooth": [], "errors": {"bluetooth": "Bluetooth would not start (3)"}}
    ctx.eval(f'__api["/api/scan"] = {json.dumps(scan_run)}; __api["/api/kasa"] = {{plugs: []}}; document.getElementById("btnScan").click()')
    settle()
    check(ctx.eval('document.getElementById("scanDlg").classList.contains("show")'), "Scan opens its dialog")
    check("finding devices" in ctx.eval('document.getElementById("scStatus").textContent'), "shows the running phase")
    check(ctx.eval('document.getElementById("scStart").disabled'), "no second start while one runs")
    ctx.eval('__api["/api/scan"] = {running: false, phase: "", hosts: [], wifi: [], bluetooth: [], errors: {}}; __runTimers()')
    settle()
    ctx.eval('document.getElementById("scNet").checked = true; document.getElementById("scWifi").checked = true;'
             'document.getElementById("scBle").checked = false; document.getElementById("scStart").click()')
    settle()
    p = posts()
    check(p and p[0]["path"] == "/api/scan" and p[0]["body"] == {"network": True, "wifi": True, "bluetooth": False}, f"scan start -> {p}")
    ctx.eval(f'__api["/api/scan"] = {json.dumps(scan_done)}; __runTimers()')
    settle()
    res = ctx.eval('document.getElementById("scResults").textContent')
    check("Home network (3)" in res and "Lamp" in res and "TP-Link Kasa device" in res and "Wi-Fi (Kasa local)" in res, f"network table ({res[:160]})")
    check("Nearby Wi-Fi networks (2)" in res and "this hub" in res and "hidden" in res and "strong" in res and "weak" in res, "Wi-Fi table")
    check("Bluetooth would not start" in res, "Bluetooth error shown")
    # a Kasa plug found by the scan: Add puts it in EspDomo
    ctx.eval('__api["/api/kasa"] = {plugs: [{id: "kasa_1", name: "", alias: "Lamp", host: "192.168.1.21", online: true, model: "HS100(US)"}]}')
    ctx.eval('__find(document.getElementById("scResults"), (e) => e.tagName === "BUTTON" && e.textContent === "Add")[0].click()')
    settle()
    p = [x for x in posts() if x["path"] == "/api/kasa"]
    check(p and p[0]["body"] == {"host": "192.168.1.21"}, f"Add plug -> {p}")
    for _ in range(4):
        settle()
    res = ctx.eval('document.getElementById("scResults").textContent')
    plugs = ctx.eval('document.getElementById("scPlugs").textContent')
    check("in EspDomo" in res and "Lamp" in plugs and "HS100(US)" in plugs, f"plug shown as added ({plugs})")
    ctx.eval('globalThis.confirm = () => true; __find(document.getElementById("scPlugs"), (e) => e.tagName === "BUTTON" && e.textContent === "Remove")[0].click()')
    for _ in range(4):
        settle()
    p = posts()
    check(any(x["path"] == "/api/kasa/kasa_1/delete" for x in p), f"Remove plug -> {p}")
    # presence: Track on a phone row (not the router), then the tracked list with Remove
    tb = ctx.eval('__find(document.getElementById("scResults"), (e) => e.tagName === "BUTTON" && e.textContent === "Track").length')
    check(tb == 2, f"Track on the plug and phone rows, not the router ({tb})")
    ctx.eval('__api["/api/presence"] = {devices: [{id: "presence_1", name: "Alex phone", mac: "aa:11:22:33:44:55", ip: "192.168.1.40", away_after: 600, state: "unknown"}]};'
             'globalThis.prompt = () => "Alex phone";'
             '__find(document.getElementById("scResults"), (e) => e.tagName === "BUTTON" && e.textContent === "Track")[1].click()')
    for _ in range(4):
        settle()
    p = [x for x in posts() if x["path"] == "/api/presence"]
    check(p and p[-1]["body"] == {"name": "Alex phone", "mac": "AA:11:22:33:44:55", "ip": "192.168.1.40"}, f"Track -> {p}")
    trk = ctx.eval('document.getElementById("scTracked").textContent')
    res = ctx.eval('document.getElementById("scResults").textContent')
    check("Alex phone" in trk and "not seen yet" in trk and "tracked" in res, f"tracked list ({trk})")
    ctx.eval('__find(document.getElementById("scTracked"), (e) => e.tagName === "BUTTON" && e.textContent === "Remove")[0].click()')
    for _ in range(4):
        settle()
    check(any(x["path"] == "/api/presence/presence_1/delete" for x in posts()), "Remove tracked")
    w = ctx.eval('[stateText({domain: "device_tracker", state: "home"}), stateText({domain: "device_tracker", state: "not_home"}),'
                 'isOn({domain: "device_tracker", state: "home"}), icon({domain: "device_tracker"}),'
                 'stateChoices({domain: "device_tracker"}).length].join("|")')
    check(w == "Home|Away|true|📱|2", f"device_tracker words ({w})")
    # Bluetooth Mesh lights: find, add a heard bulb, remove one
    ctx.eval('__api["/api/mesh"] = {running: false, starting: false, lights: [], found: []}; loadMesh()')
    settle()
    m = ctx.eval('document.getElementById("scMesh").textContent')
    check("Bluetooth Mesh lights" in m and "Find new lights" in m, f"mesh section ({m[:80]})")
    ctx.eval('__api["/api/mesh"] = {running: true, lights: [{id: "mesh_1", name: "Lamp", configured: true, online: true}],'
             ' found: [{uuid: "0123456789abcdef0123456789abcdef", rssi: -50, gatt: false, oob: 0, age: 1}]};'
             '__find(document.getElementById("scMesh"), (e) => e.tagName === "BUTTON" && e.textContent === "Find new lights")[0].click()')
    for _ in range(3):
        settle()
    check(any(x["path"] == "/api/mesh/find" for x in posts()), "Find turns the mesh on")
    m = ctx.eval('document.getElementById("scMesh").textContent')
    check("New light" in m and "01234567" in m and "Lamp" in m and "Look again" in m, f"found and added lights listed ({m[:160]})")
    ctx.eval('globalThis.prompt = () => "Desk bulb";'
             '__find(document.getElementById("scMesh"), (e) => e.tagName === "BUTTON" && e.textContent === "Add")[0].click()')
    for _ in range(3):
        settle()
    p = [x for x in posts() if x["path"] == "/api/mesh"]
    check(p and p[-1]["body"] == {"uuid": "0123456789abcdef0123456789abcdef", "name": "Desk bulb"}, f"Add light -> {p}")
    ctx.eval('__find(document.getElementById("scMesh"), (e) => e.tagName === "BUTTON" && e.textContent === "Remove")[0].click()')
    for _ in range(3):
        settle()
    check(any(x["path"] == "/api/mesh/mesh_1/delete" for x in posts()), "Remove light")
    check(ctx.eval('document.getElementById("scStatus").textContent').startswith("Done"), "done status")
    ctx.eval('document.getElementById("scClose").click()')
    check(errors() == [], "no errors in scan")

    # notifications: the bell counts unread ones, opening it marks them read, push settings save
    now = int(ctx.eval("Math.floor(Date.now() / 1000)"))
    notes = {"seq": 3, "unread": 1, "notifications": [{"id": 2, "t": now - 60, "title": "Door", "message": "Back door is open", "read": False}],
             "push": {"kind": "ntfy", "target": "ntfy.sh/…", "last_ok": now - 30}}
    ctx.eval(f'__api["/api/notify"] = {json.dumps(notes)}; loadNotes(false)')
    settle()
    check(ctx.eval('document.getElementById("bellCount").textContent') == "1" and
          "show" in ctx.eval('document.getElementById("bellCount").className'), "bell shows 1 unread")
    posts()
    ctx.eval('document.getElementById("btnBell").click()')
    settle()
    nl = ctx.eval('document.getElementById("notesList").textContent')
    check("Back door is open" in nl, f"notification listed ({nl[:80]})")
    check(any(x["path"] == "/api/notify/read" for x in posts()), "opening the bell marks them read")
    check("ntfy.sh/…" in ctx.eval('document.getElementById("pushState").textContent'), "push target shown")
    check(ctx.eval('document.getElementById("pushUrl").value') == "", "the saved address isn't shown back")
    ctx.eval('document.getElementById("pushUrl").value = "https://ntfy.sh/abc"; document.getElementById("pushSave").click()')
    settle()
    p = [x for x in posts() if x["path"] == "/api/notify"]
    check(p and p[-1]["body"] == {"kind": "ntfy", "url": "https://ntfy.sh/abc"}, f"push settings saved -> {p}")
    # a new one arriving through the change feed: toast and reload
    notes2 = dict(notes, seq=4, unread=1, notifications=[{"id": 3, "t": now, "title": "Leak", "message": "Basement is wet", "read": False}] + notes["notifications"])
    ctx.eval(f'__api["/api/notify"] = {json.dumps(notes2)}; loadNotes(true)')
    settle()
    check("Basement is wet" in ctx.eval('document.getElementById("toast").textContent'), "a new notification pops up")
    ctx.eval('document.getElementById("notesClose").click()')
    # the automation editor's Notify action
    row = ctx.eval('(() => { const r = actionRow({service: "notify.notify", data: {title: "Door", message: "{{entity}} is {{state}}"}});'
                   ' return JSON.stringify(r.get()); })()')
    check(json.loads(row) == {"service": "notify.notify", "data": {"message": "{{entity}} is {{state}}", "title": "Door"}}, f"notify action ({row})")
    d = ctx.eval('describe({triggers: [{type: "time", at: "22:00"}], actions: [{service: "notify.notify", data: {title: "Night", message: "x"}}]})')
    check('notify "Night"' in d, f"described ({d})")
    check(errors() == [], "no errors in notifications")
    # sun trigger and condition
    row = ctx.eval('(() => { const r = triggerRow({type: "sun", event: "sunrise", offset_min: -30, days: [0, 6]}); return JSON.stringify(r.get()); })()')
    check(json.loads(row) == {"type": "sun", "event": "sunrise", "offset_min": -30, "days": [0, 6]}, f"sun trigger ({row})")
    row = ctx.eval('(() => { const r = triggerRow({type: "sun"}); return JSON.stringify(r.get()); })()')
    check(json.loads(row) == {"type": "sun", "event": "sunset"}, f"sun trigger default ({row})")
    bad = ctx.eval('(() => { const r = triggerRow({type: "sun", offset_min: 500}); try { r.get(); return ""; } catch (e) { return String(e); } })()')
    check("-180" in bad, f"sun offset range ({bad!r})")
    row = ctx.eval('(() => { const r = conditionRow({type: "sun", state: "up"}); return JSON.stringify(r.get()); })()')
    check(json.loads(row) == {"type": "sun", "state": "up"}, f"sun condition ({row})")
    d = ctx.eval('describe({triggers: [{type: "sun", event: "sunset", offset_min: -15}], actions: [{delay_s: 1}]})')
    check("15 min before sunset" in d, f"sun described ({d})")
    d = ctx.eval('describe({triggers: [{type: "sun", event: "sunrise"}], actions: [{delay_s: 1}]})')
    check("at sunrise" in d, f"sun described plain ({d})")
    ctx.eval('__api["/api/hub/automations"] = {automations: [], clock: true, sunrise: "07:12", sunset: "16:31"}; loadAutos()')
    settle()
    t = ctx.eval('document.getElementById("autoClock").textContent')
    check("sunrise 07:12" in t and "sunset 16:31" in t, f"today's sun times shown ({t!r})")
    ctx.eval('__api["/api/hub/automations"] = {automations: [], clock: true}; loadAutos()')
    settle()
    t = ctx.eval('document.getElementById("autoClock").textContent')
    check("location" in t, f"location hint ({t!r})")
    check(errors() == [], "no errors in sun")

    # helpers: tiles
    ctx.eval('document.getElementById("autosDlg").classList.remove("show")')
    ctx.eval('(() => { const i = __find(%s, (e) => e.attrs.type === "checkbox")[0]; i.checked = true; i.fire("change"); })()' % tile("Guest mode"))
    settle()
    p = posts()
    check(p and p[0]["path"] == "/api/hub/services/input_boolean/turn_on" and p[0]["body"] == {"entity_id": "helper_h1_state"}, f"toggle helper -> {p}")
    ctx.eval('(() => { const s = __find(%s, (e) => e.tagName === "SELECT")[0]; s.value = "Night"; s.fire("change"); })()' % tile("House mode"))
    settle()
    p = posts()
    check(p and p[0]["path"] == "/api/hub/services/input_select/select_option" and p[0]["body"] == {"entity_id": "helper_h2_state", "option": "Night"},
          f"house mode -> {p}")
    opts = ctx.eval('__find(%s, (e) => e.tagName === "OPTION").map((o) => o.textContent).join("|")' % tile("House mode"))
    check(opts == "Home|Away|Night|Vacation", f"house mode choices ({opts})")
    tt = ctx.eval('%s.textContent' % tile("Porch timer"))
    check("Pause" in tt and "Cancel" in tt, f"running timer has pause / cancel ({tt!r})")
    ctx.eval('(() => { const b = __find(%s, (e) => e.tagName === "BUTTON" && e.textContent === "Cancel")[0]; b.click(); })()' % tile("Porch timer"))
    settle()
    p = posts()
    check(p and p[0]["path"] == "/api/hub/services/timer/cancel", f"timer cancel -> {p}")
    check(ctx.eval('clockText(65)') == "1:05" and ctx.eval('clockText(3725)') == "1:02:05", "timer clock text")
    check(ctx.eval('timerText({state: "idle", attributes: {duration: 300}})') == "Idle · 5:00", "idle timer text")
    check(ctx.eval('timerText({state: "paused", attributes: {remaining: 42}})') == "0:42 paused", "paused timer text")
    # helpers in automations: an event trigger on a timer, a select action with its options
    row = ctx.eval('(() => { const r = triggerRow({type: "event", entity_id: "helper_h3_state", event_type: "finished"}); return JSON.stringify(r.get()); })()')
    check(json.loads(row) == {"type": "event", "entity_id": "helper_h3_state", "event_type": "finished"}, f"timer finished trigger ({row})")
    row = ctx.eval('(() => { const r = actionRow({service: "input_select.select_option", entity_id: "helper_h2_state", data: {option: "Away"}}); return JSON.stringify(r.get()); })()')
    check(json.loads(row) == {"service": "input_select.select_option", "entity_id": "helper_h2_state", "data": {"option": "Away"}}, f"select action ({row})")
    row = ctx.eval('(() => { const r = conditionRow({type: "state", entity_id: "helper_h2_state", state: "Night"}); return JSON.stringify(r.get()); })()')
    check(json.loads(row) == {"type": "state", "entity_id": "helper_h2_state", "state": "Night"}, f"house mode condition ({row})")
    # the helpers dialog: list, new timer
    ctx.eval('document.getElementById("btnHelpers").click()')
    settle()
    t = ctx.eval('document.getElementById("helperList").textContent')
    check("House mode" in t and "Home / Away / Night / Vacation" in t and "Porch timer" in t, f"helpers listed ({t!r})")
    ctx.eval('document.getElementById("btnNewHelper").click(); document.getElementById("heName").value = "Bath fan";'
             'document.getElementById("heType").value = "timer"; document.getElementById("heType").fire("change");'
             'document.getElementById("heDur").value = "15:00"; document.getElementById("heSave").click()')
    settle()
    p = posts()
    check(p and p[0]["path"] == "/api/hub/helpers" and p[0]["body"] == {"name": "Bath fan", "type": "timer", "duration_s": 900}, f"new timer -> {p}")
    ctx.eval('document.getElementById("btnNewHelper").click(); document.getElementById("heName").value = "Mode";'
             'document.getElementById("heType").value = "input_select"; document.getElementById("heType").fire("change");'
             'document.getElementById("heOptions").value = "Only"; document.getElementById("heSave").click()')
    settle()
    check(posts() == [] and "2 to 10" in ctx.eval('document.getElementById("toast").textContent'), "a choice needs 2 options")
    check(ctx.eval('parseDuration("1:30:00")') == 5400 and ctx.eval('parseDuration("90")') == 90 and
          ctx.eval('Number.isNaN(parseDuration("5m"))'), "durations parsed")
    ctx.eval('document.getElementById("heCancel").click(); document.getElementById("helpersClose").click()')
    # a presence group
    ctx.eval('document.getElementById("btnGroups").click()')
    settle()
    ctx.eval('document.getElementById("btnNewGroup").click(); document.getElementById("geType").value = "presence"; document.getElementById("geType").fire("change")')
    check(ctx.eval('document.getElementById("geModeLabel").textContent') == "Home when" and
          ctx.eval('document.getElementById("geMode").children[1].textContent') == "everyone is home", "presence group words")
    ctx.eval('document.getElementById("geCancel").click(); document.getElementById("groupsClose").click()')
    check(errors() == [], "no errors in helpers")

    # scenes: the tile's Activate, the list, a new one from current states
    ctx.eval('(() => { const b = __find(%s, (e) => e.tagName === "BUTTON" && e.textContent === "Activate")[0]; b.click(); })()' % tile("Movie night"))
    settle()
    p = posts()
    check(p and p[0]["path"] == "/api/hub/services/scene/turn_on" and p[0]["body"] == {"entity_id": "scene_s1_state"}, f"scene tile -> {p}")
    ctx.eval('document.getElementById("btnScenes").click()')
    settle()
    t = ctx.eval('document.getElementById("sceneList").textContent')
    check("Movie night" in t and "2 devices" in t, f"scenes listed ({t!r})")
    ctx.eval('__postReplies["/api/hub/scenes/s1/activate"] = {result: "ok", failed: 1};'
             '__find(document.getElementById("sceneList"), (e) => e.tagName === "BUTTON" && e.textContent === "Activate")[0].click()')
    settle()
    p = posts()
    check(p and p[0]["path"] == "/api/hub/scenes/s1/activate", f"activate from the list -> {p}")
    check("1 device didn't" in ctx.eval('document.getElementById("toast").textContent'), "a failed device is reported")
    # editing keeps the stored settings: the dimmer at 20 % (51/255), the mode Night
    ctx.eval('__find(document.getElementById("sceneList"), (e) => e.tagName === "BUTTON" && e.textContent === "Edit")[0].click()')
    rows = ctx.eval('JSON.stringify(Array.from(document.getElementById("scEntities").children).map((r) => r.get()).filter(Boolean))')
    check(sorted(json.loads(rows), key=lambda x: x["entity_id"]) == [
        {"entity_id": "helper_h2_state", "domain": "input_select", "state": "Night"},
        {"entity_id": f"zwave_{home}_4_0_38_0_0", "domain": "light", "state": "on", "brightness": 51}], f"scene edit loads it ({rows})")
    ctx.eval('document.getElementById("scSave").click()')
    settle()
    p = posts()
    check(p and p[0]["path"] == "/api/hub/scenes" and p[0]["body"]["id"] == "s1" and p[0]["body"]["name"] == "Movie night", f"scene saved -> {p}")
    # a new one: tick the switch, take its state now
    ctx.eval('document.getElementById("btnNewScene").click(); document.getElementById("scName").value = "All off"')
    ctx.eval('(() => { const r = Array.from(document.getElementById("scEntities").children).find((r) => __find(r, (e) => e.attrs.type === "checkbox")[0].value === "%s");'
             ' const c = __find(r, (e) => e.attrs.type === "checkbox")[0]; c.checked = true;'
             ' __find(r, (e) => e.tagName === "SELECT")[0].value = "off"; })()' % sw)
    ctx.eval('document.getElementById("scSave").click()')
    settle()
    p = posts()
    check(p and p[0]["body"] == {"name": "All off", "entities": [{"entity_id": sw, "domain": "switch", "state": "off"}]}, f"new scene -> {p}")
    ctx.eval('document.getElementById("btnNewScene").click(); document.getElementById("scName").value = "Empty"; document.getElementById("scSave").click()')
    settle()
    check(posts() == [] and "Tick" in ctx.eval('document.getElementById("toast").textContent'), "an empty scene is refused")
    ctx.eval('document.getElementById("scCancel").click(); document.getElementById("scenesClose").click()')
    d = ctx.eval('stateWord("scene_s1_state", "2026-12-13T10:00:00Z")')
    check(d == "Activated", f"scene in the logbook ({d})")
    check(errors() == [], "no errors in scenes")

    # the alarm: tile with PIN and the arm buttons
    at = ctx.eval('%s.textContent' % tile("House alarm"))
    check("Disarmed" in at and "Away" in at and "Night" in at, f"alarm tile ({at!r})")
    check(ctx.eval('__find(%s, (e) => e.className === "pin").length' % tile("House alarm")) == 1, "PIN box shown")
    ctx.eval('(() => { const b = __find(%s, (e) => e.tagName === "BUTTON" && e.textContent === "Away")[0]; b.click(); })()' % tile("House alarm"))
    settle()
    p = posts()
    check(p and p[0]["path"] == "/api/hub/services/alarm_control_panel/alarm_arm_away" and p[0]["body"] == {"entity_id": "alarm_panel_state"}, f"arm away -> {p}")
    # armed: Disarm with the PIN
    ctx.eval('(() => { const e = entityById("alarm_panel_state"); const box = alarmControls(Object.assign({}, e, {state: "pending", attributes: {code_format: "number", remaining: 20, changed_by: "door_x"}}))[0];'
             ' window.__box = box; })()')
    t = ctx.eval('__box.textContent')
    check("Entry delay 0:20" in t and "Disarm" in t and "by door_x" in t, f"entry delay shown ({t!r})")
    ctx.eval('__find(__box, (e) => e.className === "pin")[0].value = "1234"; __find(__box, (e) => e.tagName === "BUTTON" && e.textContent === "Disarm")[0].click()')
    settle()
    p = posts()
    check(p and p[0]["body"] == {"entity_id": "alarm_panel_state", "code": "1234"}, f"disarm with PIN -> {p}")
    # settings: tick the siren, change the entry delay
    ctx.eval('document.getElementById("btnAlarm").click()')
    settle()
    check(ctx.eval('document.getElementById("alOn").checked') and ctx.eval('document.getElementById("alPin").placeholder') == "unchanged", "alarm settings loaded")
    ctx.eval('(() => { const c = __find(document.getElementById("alSirens"), (e) => e.attrs.type === "checkbox" && e.value === "%s")[0]; c.checked = true; })();'
             'document.getElementById("alEntryDelay").value = "45"; document.getElementById("alSave").click()' % f"zwave_{home}_9_0_37_0_0")
    settle()
    p = posts()
    check(p and p[0]["path"] == "/api/hub/alarm" and p[0]["body"]["sirens"] == [f"zwave_{home}_9_0_37_0_0"] and p[0]["body"]["entry_delay_s"] == 45
          and "pin" not in p[0]["body"] and p[0]["body"]["enabled"] is True, f"alarm settings saved -> {p}")
    ctx.eval('document.getElementById("btnAlarm").click()')
    settle()
    ctx.eval('document.getElementById("alPin").value = "12"; document.getElementById("alSave").click()')
    settle()
    check(posts() == [] and "4 to 10" in ctx.eval('document.getElementById("toast").textContent'), "short PIN refused")
    ctx.eval('document.getElementById("alCancel").click()')
    check(ctx.eval('stateWord("alarm_panel_state", "armed_night")') == "Armed night", "alarm states in words")
    check(errors() == [], "no errors in the alarm")

    # favourites: the star posts it; a favourite shows in its own section first
    ctx.eval('(() => { const b = __find(%s, (e) => e.className === "star")[0]; b.click(); })()' % tile("Guest mode"))
    settle()
    p = posts()
    check(p and p[0]["path"] == "/api/hub/entities/helper_h1_state" and p[0]["body"] == {"favorite": True}, f"star -> {p}")
    heads = ctx.eval('__find(document.getElementById("rooms"), (e) => e.tagName === "H2").map((e) => e.textContent).join("|")')
    check(heads.startswith("★ Favourites|"), f"favourites first ({heads})")
    # search: only matching tiles, rooms without any disappear; the favourites section hides while searching
    ctx.eval('document.getElementById("search").value = "house"; document.getElementById("search").fire("input")')
    heads = ctx.eval('__find(document.getElementById("rooms"), (e) => e.tagName === "H2").map((e) => e.textContent).join("|")')
    names = ctx.eval('__find(document.getElementById("rooms"), (e) => e.className === "name").map((e) => e.textContent).join("|")')
    check(heads == "No room" and "House mode" in names and "House alarm" in names and "Switch" not in names, f"search ({heads}: {names})")
    ctx.eval('document.getElementById("search").value = "zzz"; document.getElementById("search").fire("input")')
    check("Nothing matches" in ctx.eval('document.getElementById("rooms").textContent'), "search with no match")
    ctx.eval('document.getElementById("search").value = ""; document.getElementById("search").fire("input")')
    # room order: the Rooms list's arrows post the new order; tiles follow the areas' order
    ctx.eval('areas = ["Living room", "Hall"]; render()')
    heads = ctx.eval('__find(document.getElementById("rooms"), (e) => e.tagName === "H2").map((e) => e.textContent).join("|")')
    check(heads == "★ Favourites|Living room|Hall|No room", f"rooms in the set order ({heads})")
    ctx.eval('renderRooms(); __find(document.getElementById("roomList"), (e) => e.tagName === "BUTTON" && e.textContent === "↓")[0].click()')
    settle()
    p = posts()
    check(p and p[0]["path"] == "/api/hub/areas/order" and p[0]["body"] == {"areas": ["Hall", "Living room"]}, f"room moved -> {p}")
    # the menu opens and closes
    ctx.eval('document.getElementById("btnMenu").click()')
    check("show" in ctx.eval('document.getElementById("menu").className'), "menu opens")
    ctx.eval('document.getElementById("btnScenes").click()')
    settle()
    check("show" not in ctx.eval('document.getElementById("menu").className'), "menu closes on a choice")
    ctx.eval('document.getElementById("scenesClose").click()')
    # logbook filter
    ctx.eval('__api["/api/hub/logbook?limit=100"] = {entries: [[1797100000, "helper_h2_state", "Night", "s"], [1797090000, "helper_h1_state", "on", "s"]]};'
             'document.getElementById("btnLog").click()')
    settle()
    ctx.eval('document.getElementById("logFilter").value = "night"; document.getElementById("logFilter").fire("input")')
    vis = ctx.eval('Array.from(document.getElementById("logList").children).filter((r) => r.hay !== undefined && r.style.display !== "none").map((r) => r.textContent).join("|")')
    check("House mode" in vis and "Guest" not in vis, f"logbook filtered ({vis})")
    ctx.eval('document.getElementById("logClose").click()')
    check(errors() == [], "no errors in dashboard polish")

    # System: health, a crash report, the log with its filter
    ctx.eval('__api["/api/diag/health"] = {internal: {total: 400000, free: 100000, min_free: 30000, largest: 20000},'
             ' psram: {total: 8000000, free: 6000000, min_free: 5000000, largest: 4000000}, storage: {used: 1000000, total: 9000000},'
             ' nvs: {nvs: {used: 300, total: 1000}}, tasks: [{name: "zw_driver", prio: 6, stack_free: 2400, cpu: 1.5}, {name: "tiny", prio: 1, stack_free: 300}]};'
             '__api["/api/diag/coredump"] = {present: true, task: "zw_driver", pc: "0x40001234", backtrace: ["0x40001234", "0x40005678"]};'
             '__api["/api/diag/log?since=0"] = {seq: 3, lines: [[1, 0, "I (100) main: start"], [2, 1797100000, "W (200) wifi: weak"], [3, 1797100001, "E (300) zw: oops"]]};'
             '__api["/api/diag/log?since=3"] = {seq: 3, lines: []};'
             'document.getElementById("btnSystem").click()')
    settle()
    t = ctx.eval('document.getElementById("sysSummary").textContent')
    check("0.3.0" in t and "98 KB free of 391 KB" in t and "Home · -55 dBm" in t and "1 h 2 min" in t, f"system summary ({t!r})")
    t = ctx.eval('document.getElementById("sysCrash").textContent')
    check('task "zw_driver"' in t and "0x40005678" in t and "Download report" in t, f"crash report ({t!r})")
    t = ctx.eval('document.getElementById("sysTasks").textContent')
    check("zw_driver1.5%2400 B" in t and ctx.eval('__find(document.getElementById("sysTasks"), (e) => e.className === "lowstack").length') == 1, f"tasks ({t!r})")
    lines = ctx.eval('Array.from(document.getElementById("sysLog").children).map((e) => e.className + ":" + e.textContent).join("|")')
    check(lines.startswith(":I (100) main: start|W:") and "E (300) zw: oops" in lines, f"log lines ({lines})")
    ctx.eval('document.getElementById("sysLogWarn").checked = true; document.getElementById("sysLogWarn").fire("change")')
    check(ctx.eval('document.getElementById("sysLog").children.length') == 2, "warnings only")
    ctx.eval('document.getElementById("sysLogWarn").checked = false; document.getElementById("sysLogFilter").value = "wifi"; document.getElementById("sysLogFilter").fire("input")')
    check(ctx.eval('document.getElementById("sysLog").children.length') == 1, "log filter")
    ctx.eval('window.confirm = () => true; __find(document.getElementById("sysCrash"), (e) => e.tagName === "BUTTON" && e.textContent === "Delete report")[0].click()')
    settle()
    p = posts()
    check(p and p[0]["path"] == "/api/diag/coredump/erase", f"delete crash report -> {p}")
    ctx.eval('document.getElementById("systemClose").click()')
    check(errors() == [], "no errors in system")

    # ---- Add device: everything the hub can add, in one place ----
    import time
    now = int(time.time())
    scan_add = {"running": False, "phase": "done", "finished": now - 60, "wifi": [], "errors": {},
                "hosts": [{"ip": "192.168.1.21", "mac": "00:03:93:aa:bb:01", "name": "Desk plug", "kind": "TP-Link Kasa device", "add": "kasa"},
                          {"ip": "192.168.1.22", "mac": "00:03:93:aa:bb:02", "name": "Old plug", "kind": "TP-Link Kasa device", "add": "kasa", "known": True},
                          {"ip": "192.168.1.30", "mac": "00:03:93:aa:bb:03", "kind": "Camera (video stream)", "add": "camera", "vendor": "Sercomm"},
                          {"ip": "192.168.1.40", "mac": "02:11:22:33:44:55", "kind": "iPhone or iPad", "add": "presence"},
                          {"ip": "192.168.1.75", "mac": "2c:f4:32:00:00:01", "kind": "Tuya / Smart Life device", "add": "tuya"},
                          {"ip": "192.168.1.76", "mac": "2c:f4:32:00:00:02", "kind": "Tuya / Smart Life device", "add": "tuya"},
                          {"ip": "192.168.1.50", "mac": "2c:f4:32:0a:1b:2c", "name": "Desk lamp", "kind": "Tasmota device", "add": "tasmota"},
                          {"ip": "192.168.1.51", "mac": "c4:5b:be:0a:1b:2c", "kind": "Shelly device", "add": "shelly"},
                          {"ip": "192.168.1.1", "kind": "Router"}],
                "bluetooth": [{"address": "01:02:03:04:05:06", "kind": "Bluetooth Mesh light waiting to be set up", "add": "mesh_light", "rssi": -60}]}
    ctx.eval(f'__api["/api/scan"] = {json.dumps(scan_add)}; __api["/api/mesh"] = {{running: false, lights: [], found: []}}; refreshAddCount()')
    settle()
    check(ctx.eval('document.getElementById("addCount").textContent') == "5", "badge: plug + camera + Tasmota + Shelly + light (not the known plug, phones, Tuya)")
    posts()
    ctx.eval('document.getElementById("btnAdd").click()')
    settle()
    check(ctx.eval('document.getElementById("addDlg").classList.contains("show")'), "Add device opens")
    check(not posts(), "a fresh look is reused: no new scan")
    found = ctx.eval('document.getElementById("adFound").textContent')
    check("Desk plug" in found and "Old plug" not in found and "Camera" in found and "Bluetooth light" in found, f"found cards {found!r}")
    check("iPhone or iPad" in ctx.eval('document.getElementById("adPhones").textContent'), "phones offered for presence")
    other = ctx.eval('document.getElementById("adOther").textContent')
    check("Tuya / Smart Life device (2)" in other and "Router" not in other and "Shelly device" not in other, f"not-yet list {other!r}")
    check("Desk lamp" in found and "Shelly switch" in found, f"Tasmota and Shelly offered {found!r}")
    # one tap adds the plug, then asks for a name and a room
    devs = json.loads(ctx.eval('JSON.stringify(__api["/api/hub/devices"])'))
    devs["devices"].append({"id": "kasa_9", "name": "Desk plug", "manufacturer": "TP-Link", "model": "HS103", "entities": []})
    ctx.eval(f'__api["/api/hub/devices"] = {json.dumps(devs)}')
    btn = '(t, label) => __find(document.getElementById("adFound"), (e) => e.tagName === "BUTTON" && e.textContent === label && e.parentNode.textContent.includes(t))[0]'
    ctx.eval(f'({btn})("Desk plug", "Add").click()')
    settle()
    p = posts()
    check(p and p[0]["path"] == "/api/kasa" and p[0]["body"] == {"host": "192.168.1.21"}, f"Add plug -> {p}")
    new = ctx.eval('document.getElementById("adNew").textContent')
    check("Added: TP-Link HS103" in new, f"naming card for the new plug {new!r}")
    check("Desk plug" not in ctx.eval('document.getElementById("adFound").textContent'), "added plug leaves the found list")
    ctx.eval('(() => { const i = __find(document.getElementById("adNew"), (e) => e.tagName === "INPUT"); i[0].value = "Lamp"; i[1].value = "Office"; '
             '__find(document.getElementById("adNew"), (e) => e.tagName === "BUTTON" && e.textContent === "Save")[0].click(); })()')
    settle()
    p = posts()
    check(p and p[0]["path"] == "/api/hub/devices/kasa_9" and p[0]["body"] == {"name": "Lamp", "area": "Office"}, f"name and room -> {p}")
    check(ctx.eval('document.getElementById("adNew").textContent') == "", "naming card goes once saved")
    # a camera asks for its password, and says when it's wrong
    ctx.eval(f'({btn})("Camera", "Add").click()')
    settle()
    check(not posts(), "first Add on a camera only asks for the password")
    ctx.eval('__postReplies["/api/cams/test"] = {ok: false, error: "wrong user or password"};'
             '__find(document.getElementById("adFound"), (e) => e.tagName === "INPUT")[1].value = "pw";'
             f'({btn})("Camera", "Add").click()')
    settle()
    p = posts()
    check([x["path"] for x in p] == ["/api/cams/test"] and p[0]["body"] == {"host": "192.168.1.30", "user": "admin", "pass": "pw"}, f"camera test -> {p}")
    check("wrong user or password" in ctx.eval('document.getElementById("adFound").textContent'), "camera error shown")
    ctx.eval('__postReplies["/api/cams/test"] = {ok: true, model: "RC8110"};'
             f'({btn})("Camera", "Add").click()')
    settle()
    p = posts()
    check([x["path"] for x in p] == ["/api/cams/test", "/api/cams"] and p[1]["body"]["name"] == "RC8110", f"camera added -> {p}")
    # Tasmota: one tap
    ctx.eval(f'({btn})("Desk lamp", "Add").click()')
    settle()
    p = posts()
    check(p and p[0]["path"] == "/api/plugs" and p[0]["body"] == {"host": "192.168.1.50"}, f"Add Tasmota -> {p}")
    check("Desk lamp" not in ctx.eval('document.getElementById("adFound").textContent'), "added Tasmota leaves the list")
    # Shelly with a password: asks for it, then sends it
    ctx.eval('__postReplies["/api/plugs"] = {__status: 400, error: "the device has a password", needs_pass: true};'
             f'({btn})("Shelly switch", "Add").click()')
    settle()
    posts()
    ft = ctx.eval('document.getElementById("adFound").textContent')
    check("has a password" in ft, f"password asked for {ft!r}")
    ctx.eval('__postReplies["/api/plugs"] = {result: "ok", id: "plug_2"};'
             '__find(__find(document.getElementById("adFound"), (e) => e.className === "addcard" && e.textContent.includes("Shelly switch"))[0], (e) => e.tagName === "INPUT")[0].value = "pw";'
             f'({btn})("Shelly switch", "Add").click()')
    settle()
    p = posts()
    check(p and p[0]["path"] == "/api/plugs" and p[0]["body"] == {"host": "192.168.1.51", "pass": "pw"}, f"Shelly with password -> {p}")
    # by address
    ctx.eval('(() => { const c = __find(document.getElementById("adOther"), (e) => e.className === "addcard" && e.textContent.includes("by address"))[0];'
             ' __find(c, (e) => e.tagName === "INPUT")[0].value = "192.168.1.60"; __find(c, (e) => e.tagName === "BUTTON")[0].click(); })()')
    settle()
    p = posts()
    check(p and p[0]["path"] == "/api/plugs" and p[0]["body"] == {"host": "192.168.1.60"}, f"by address -> {p}")
    # a Bluetooth light: Set up turns the mesh on
    ctx.eval(f'({btn})("Bluetooth light", "Set up").click()')
    settle()
    check(any(x["path"] == "/api/mesh/find" for x in posts()), "Set up turns Bluetooth Mesh on")
    # a phone needs a name before tracking
    track = '__find(document.getElementById("adPhones"), (e) => e.tagName === "BUTTON" && e.textContent === "Track")[0]'
    ctx.eval(f'{track}.click()')
    settle()
    check(not posts(), "Track without a name asks for one")
    ctx.eval(f'__find(document.getElementById("adPhones"), (e) => e.tagName === "INPUT")[0].value = "Alex"; {track}.click()')
    settle()
    p = posts()
    check(p and p[0]["path"] == "/api/presence" and p[0]["body"] == {"name": "Alex", "mac": "02:11:22:33:44:55", "ip": "192.168.1.40"}, f"track phone -> {p}")
    # Z-Wave: start, then the controller says nobody answered
    ctx.eval('__find(document.getElementById("adZw"), (e) => e.tagName === "BUTTON")[0].click()')
    settle()
    check(any(x["path"] == "/api/inclusion/start" for x in posts()), "Z-Wave Start pairs")
    check("press the button" in ctx.eval('document.getElementById("adZw").textContent'), "says to press the device's button")
    ctx.eval('__api["/api/status"].controller.inclusion = "including"; __api["/api/status"].controller.inclusion_left_s = 50; __runTimers()')
    settle()
    check("50s left" in ctx.eval('document.getElementById("adZw").textContent'), "Z-Wave countdown")
    ctx.eval('__api["/api/status"].controller.inclusion = "idle"; __api["/api/status"].controller.inclusion_result = "timeout"; __runTimers()')
    settle()
    zt = ctx.eval('document.getElementById("adZw").textContent + " | " + JSON.stringify(addZw) + " | " + JSON.stringify(__api["/api/status"].controller.inclusion)')
    check("No device answered" in zt, f"Z-Wave timeout explained {zt!r}")
    # Look again starts a scan with Bluetooth, no Wi-Fi list
    ctx.eval('document.getElementById("adAgain").click()')
    settle()
    p = [x for x in posts() if x["path"] == "/api/scan"]
    check(p and p[0]["body"] == {"network": True, "wifi": False, "bluetooth": True}, f"look again -> {p}")
    ctx.eval('document.getElementById("adClose").click()')
    settle()
    check(not ctx.eval('document.getElementById("addDlg").classList.contains("show")'), "Done closes")
    # an old look: opening starts a new one
    scan_add["finished"] = now - 3600
    ctx.eval(f'__api["/api/scan"] = {json.dumps(scan_add)}; document.getElementById("btnAdd").click()')
    settle()
    check(any(x["path"] == "/api/scan" for x in posts()), "a stale look starts a new scan")
    ctx.eval('document.getElementById("adClose").click()')
    check(errors() == [], "no errors in add device")

    # ---- Settings: General, Wi-Fi, remote access, MQTT, protocols ----
    ctx.eval('__api["/api/mesh"] = {running: true, lights: [{id: "mesh_1", name: "Lamp", online: true}], found: []};'
             '__api["/api/kasa"] = {plugs: [{id: "kasa_1"}]}; __api["/api/plugs"] = {plugs: []}; __api["/api/cams"] = {cameras: [{id: "cam_1"}]};'
             '__api["/api/status"].system.tailscale = {enabled: true, name: "espdomo", has_key: false, state: "needs login",'
             ' login_url: "https://login.tailscale.com/a/abc123", peers: []};')
    ctx.eval('document.getElementById("btnMenu").click(); document.getElementById("btnSettings").click()')
    settle()
    check(ctx.eval('document.getElementById("settingsDlg").classList.contains("show")'), "Settings opens from the menu")
    check(not ctx.eval('document.getElementById("menu").classList.contains("show")'), "menu closes")
    check(ctx.eval('document.getElementById("stGeneral").classList.contains("on")'), "General first")
    check("now 2026-12-12 07:30" in ctx.eval('document.getElementById("timeState").textContent'), "clock shown")
    check(ctx.eval('document.getElementById("wifiSsid").value') == "Home", "current Wi-Fi filled in")
    check("Home" in ctx.eval('document.getElementById("wifiNow").textContent'), "Wi-Fi connection shown")
    posts()
    ctx.eval('(() => { const $ = (i) => document.getElementById(i);'
             ' $("tzSel").value = "CST6CDT,M3.2.0,M11.1.0"; $("tzSel").fire("change"); $("btnTz").click(); })()')
    settle()
    p = posts()
    check(p and p[0]["path"] == "/api/system/time" and p[0]["body"] == {"tz": "CST6CDT,M3.2.0,M11.1.0"}, f"time zone -> {p}")
    ctx.eval('document.getElementById("tzCustom").value = "Europe/Berlin"; document.getElementById("btnTz").click()')
    settle()
    p = posts()
    check(p and p[0]["body"] == {"tz": "CET-1CEST,M3.5.0,M10.5.0/3"}, f"IANA time zone mapped -> {p}")
    ctx.eval('document.getElementById("tzCustom").value = "Asia/Kolkata"; document.getElementById("btnTz").click()')
    settle()
    check(posts() == [] and "POSIX" in ctx.eval('document.getElementById("toast").textContent'), "unknown IANA name refused")
    ctx.eval('document.getElementById("locLat").value = "40.71234"; document.getElementById("locLon").value = "-74.0061"; document.getElementById("btnLoc").click()')
    settle()
    p = posts()
    check(p and p[0]["path"] == "/api/system/time" and p[0]["body"] == {"lat": 40.7123, "lon": -74.0061}, f"location -> {p}")
    ctx.eval('document.getElementById("locLat").value = "100"; document.getElementById("btnLoc").click()')
    settle()
    check(posts() == [] and "Latitude" in ctx.eval('document.getElementById("toast").textContent'), "bad latitude refused")
    ctx.eval('document.getElementById("btnLocClear").click()')
    settle()
    p = posts()
    check(p and p[0]["body"] == {"lat": None, "lon": None}, f"location forgotten -> {p}")
    ctx.eval('document.getElementById("webPass").value = "s3cret"; document.getElementById("btnWebPass").click()')
    settle()
    p = posts()
    check(p and p[0]["path"] == "/api/system/password" and p[0]["body"] == {"password": "s3cret"}, f"web password -> {p}")
    check(re.search(r'id="webPass"[^>]*maxlength="63"', html) is not None, "web password limited to 63 characters")
    # one-file backup: download (error, then a file), restore
    ctx.eval('document.getElementById("btnFullDownload").click()')
    settle()
    t = ctx.eval('document.getElementById("toast").textContent')
    check("Backup failed: HTTP 404" in t, f"backup error shown -> {t}")
    ctx.eval("""__api["/api/backup/full"] = { format: "espdomo-backup" };
      __headers["/api/backup/full"] = { "content-disposition": 'attachment; filename="espdomo-00c0ffee-full.json"' };
      Node_.prototype.click = function () { if (this.tagName === "A") __downloads.push(this.attrs.download); this.fire("click"); };
      document.getElementById("btnFullDownload").click()""")
    settle()
    dl = ctx.eval("JSON.stringify(__downloads)")
    check(dl == '["espdomo-00c0ffee-full.json"]', f"backup downloaded with its name -> {dl}")
    ctx.eval("""(() => { const $ = (i) => document.getElementById(i);
      $("fullFile").files = [{ name: "espdomo-full.json", size: 60000, text: async () => '{"format":"espdomo-backup","version":1}' }];
      $("btnFullRestore").click(); })()""")
    settle()
    p = posts()
    check(p and p[0]["path"] == "/api/backup/full/restore" and p[0]["body"].get("format") == "espdomo-backup"
          and p[0]["ctype"] == "application/json", f"full restore -> {p}")
    ctx.eval("""(() => { const $ = (i) => document.getElementById(i);
      $("otaFile").files = [{ name: "espdomo.bin", size: 2400000 }]; $("btnOta").click(); })()""")
    settle()
    p = posts()
    check(p and p[0]["path"] == "/api/system/ota" and p[0]["ctype"] == "application/octet-stream", f"firmware update -> {p}")
    # Wi-Fi: a too-short password would restart the hub off the network
    ctx.eval('document.getElementById("tabWifi").click()')
    check(ctx.eval('document.getElementById("stWifi").classList.contains("on") && !document.getElementById("stGeneral").classList.contains("on")'), "Wi-Fi tab")
    ctx.eval('document.getElementById("wifiPass").value = "abcde"; document.getElementById("btnWifi").click()')
    settle()
    check(posts() == [], "no Wi-Fi POST for a 5-character password")
    ctx.eval('document.getElementById("wifiPass").value = "abcdefgh"; document.getElementById("btnWifi").click()')
    settle()
    p = posts()
    check(p and p[0]["path"] == "/api/system/wifi" and p[0]["body"] == {"ssid": "Home", "password": "abcdefgh"}, f"wifi -> {p}")
    # Tailscale: a pending login shows the link (https only), a connection shows the address
    ctx.eval('document.getElementById("tabRemote").click()')
    links = json.loads(ctx.eval('JSON.stringify(__find(document.getElementById("tsInfo"), (e) => e.tagName === "A").map((e) => e.getAttribute("href")))'))
    check(links == ["https://login.tailscale.com/a/abc123"] and
          "needs login" in ctx.eval('document.getElementById("tsState").textContent'), f"tailscale login link shown {links}")
    check(ctx.eval('document.getElementById("tsOn").checked') is True, "tailscale switch loaded")
    ctx.eval('setStatus.system.tailscale.login_url = "javascript:alert(1)"; renderSettings()')
    check(ctx.eval('__find(document.getElementById("tsInfo"), (e) => e.tagName === "A").length') == 0, "tailscale non-https link not shown")
    ctx.eval("""setStatus.system.tailscale = { enabled: true, name: "espdomo", has_key: true, state: "connected",
      ip: "100.64.1.2", peers: [{ name: "phone", ip: "100.64.1.3", online: true, direct: false },
                                { name: "nas", ip: "100.64.1.4", online: false, direct: true }] }; renderSettings()""")
    info = ctx.eval('document.getElementById("tsInfo").textContent')
    check("http://100.64.1.2/" in info and "phone (relayed)" in info and "nas" not in info, f"tailscale connected info {info!r}")
    ctx.eval('document.getElementById("tsName").value = "Hub-1"; document.getElementById("tsKey").value = " tskey-auth-x "; '
             'document.getElementById("btnTs").click()')
    settle()
    p = posts()
    check(p and p[0]["path"] == "/api/system/tailscale" and p[0]["body"] == {"enabled": True, "name": "hub-1", "auth_key": "tskey-auth-x"},
          f"tailscale save posts settings {p}")
    # MQTT
    ctx.eval('document.getElementById("tabMqtt").click()')
    ctx.eval("""(() => { const $ = (i) => document.getElementById(i);
      $("mqttUri").value = "mqtt://10.0.0.2:1883"; $("mqttUser").value = "ha"; $("mqttPass").value = "pw"; $("btnMqtt").click(); })()""")
    settle()
    p = posts()
    check(p and p[0]["path"] == "/api/system/mqtt" and p[0]["body"] == {"uri": "mqtt://10.0.0.2:1883", "user": "ha",
          "prefix": "zwave", "discovery": True, "password": "pw"}, f"mqtt settings -> {p}")
    ctx.eval('setStatus.system.mqtt = { configured: true, connected: false, error: "can\'t connect: SSL_HANDSHAKE" }; renderSettings()')
    check("SSL_HANDSHAKE" in ctx.eval('document.getElementById("mqttState").textContent'), "mqtt error shown")
    # Protocols: one card each, each opens its own page
    ctx.eval('document.getElementById("tabProtocols").click()')
    settle()
    plist = ctx.eval('document.getElementById("protoList").textContent')
    check(all(w in plist for w in ("Z-Wave", "Bluetooth", "Wi-Fi devices", "Thread", "Matter")), f"protocol list {plist!r}")
    check("1 light · on" in plist and "2 devices" in plist and "Not available yet" in plist, f"protocol states {plist!r}")
    card = '(t) => __find(document.getElementById("protoList"), (e) => e.className === "addcard link" && e.textContent.includes(t))[0]'
    ctx.eval(f'({card})("Z-Wave").click()')
    page = ctx.eval('document.getElementById("protoPage").textContent')
    check("Z-Wave settings" in page and "Region" in page, f"Z-Wave page {page!r}")
    zl = json.loads(ctx.eval('JSON.stringify(__find(document.getElementById("protoPage"), (e) => e.tagName === "A").map((e) => e.getAttribute("href")))'))
    check(zl == ["/zwave"], f"Z-Wave page links to the Z-Wave settings {zl}")
    ctx.eval('__find(document.getElementById("protoPage"), (e) => e.tagName === "BUTTON" && e.textContent === "‹ Protocols")[0].click()')
    check(ctx.eval('document.getElementById("protoPage").textContent') == "", "back to the list")
    ctx.eval(f'({card})("Thread").click()')
    check("802.15.4" in ctx.eval('document.getElementById("protoPage").textContent'), "Thread page explains the radio")
    ctx.eval('__find(document.getElementById("protoPage"), (e) => e.tagName === "BUTTON" && e.textContent === "‹ Protocols")[0].click()')
    ctx.eval(f'({card})("Wi-Fi devices").click()')
    check("Kasa plugs1" in ctx.eval('document.getElementById("protoPage").textContent'), "Wi-Fi devices page counts")
    ctx.eval('document.getElementById("settingsClose").click()')
    check(not ctx.eval('document.getElementById("settingsDlg").classList.contains("show")'), "Settings closes")
    check(errors() == [], "no errors in settings")
    sys.exit(1 if failures else 0)


if __name__ == "__main__":
    main()
