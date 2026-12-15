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
    check(rooms == "Cameras|Hall|Living room|Other", f"cameras first, rooms in order, the rest last ({rooms})")
    text = ctx.eval('document.getElementById("rooms").textContent')
    check("Desk lamp" not in text, "hidden entity not shown")
    check("Add device" not in text and "Inclusion" not in text, "controller's own entities stay on the Z-Wave page")
    check("Node status" not in text and "Signal strength" not in text, "diagnostic entities not on the dashboard")

    # start: the list and the rooms together; the feed followed from the list's own position, not replayed
    g = json.loads(ctx.eval("JSON.stringify(__gets.splice(0))"))
    check("/api/hub/devices" in g and "/api/hub/areas" in g, f"devices and rooms fetched ({g[:4]})")
    check("/api/hub/changes?since=0" not in g and f"/api/hub/changes?since={seq}" in g,
          f"the feed is followed from the device list's position ({[x for x in g if 'changes' in x]})")

    def tile(name):
        return (f'__find(document.getElementById("rooms"), (e) => e.className.split(" ").includes("tile") && '
                f'e.attrs["data-name"] === {json.dumps(name)})[0]')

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

    # maker and model: not on the tiles, on the device list (only for devices that name a maker)
    check(ctx.eval('__find(document.getElementById("rooms"), (e) => e.className === "dev make").length') == 0, "no maker and model on the tiles")
    def make(dev):
        return ctx.eval(f'renderDevs(), (__find(document.getElementById("devList"), (e) => e.attrs && e.attrs["data-device"] === {json.dumps(dev)})[0] || {{}}).textContent || ""')
    check("Sengled · Colour bulb (Bluetooth Mesh)" in make("mesh_1"), f"bulb maker and model ({make('mesh_1')!r})")
    check("0x" in make(f"zwave_{home}_2") or " · " in make(f"zwave_{home}_2"), f"Z-Wave maker and model ({make(f'zwave_{home}_2')!r})")
    # the tile's name: its device's when it's the device's one tile, else its own with the device's under it
    nm = lambda n: ctx.eval(f'__find({tile(n)}, (e) => e.className === "name")[0].textContent')
    check(nm("Switch") == "Lamp" and nm("Thermostat") == "Thermostat" and nm("Switch 1") == "Switch 1",
          f"tile names ({nm('Switch')}, {nm('Thermostat')}, {nm('Switch 1')})")
    check(ctx.eval(f'__find({tile("Switch")}, (e) => e.className === "more")[0].attrs["aria-label"]') == "Settings for Lamp", "a visible settings button on each tile")
    sw_in = ctx.eval(f'(() => {{ const i = __find({tile("Switch")}, (e) => e.attrs.type === "checkbox")[0]; return i.attrs.role + "|" + i.attrs["aria-label"]; }})()')
    check(sw_in == "switch|Lamp", f"a tile's switch says what it switches ({sw_in})")
    rng = ctx.eval(f'(__find({tile("Dimmer")}, (e) => e.attrs.type === "range")[0] || {{attrs: {{}}}}).attrs["aria-label"] || ""')
    check(rng.startswith("Brightness of "), f"a brightness slider has a name ({rng!r})")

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

    # hidden: not on Home, listed under Devices › Hidden
    text = ctx.eval('render(), document.getElementById("rooms").textContent')
    check("Desk lamp" not in text, "a hidden device isn't on Home")
    ctx.eval('go("devices/hidden")')
    hv = ctx.eval('document.getElementById("devList").textContent')
    check("Hidden from Home" in hv and "Show on Home" in hv, f"Devices › Hidden lists it with Show on Home ({hv[:120]})")
    ctx.eval('go("")')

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

    # a tap shows at once; if the hub says no, the tile goes back
    tap_body = f'const i = __find({tile("Switch")}, (e) => e.attrs.type === "checkbox")[0]; i.checked = false; i.fire("change");'
    tap = f'(() => {{ {tap_body} }})()'
    state = f'__find({tile("Switch")}, (e) => e.className === "state")[0].textContent'
    ctx.eval(f'__postReplies["/api/hub/services/switch/turn_off"] = {{__status: 500, error: "no answer"}}')
    # (the fake hub answers within the same step: read the tile in that step, before the answer)
    first = ctx.eval(f'(() => {{ {tap_body} return {state}; }})()')
    check(first == "Off", f"a tap shows the new state before the hub answers ({first})")
    settle()
    check(ctx.eval(state) == "On", f"refused: the tile goes back ({ctx.eval(state)})")
    posts()
    # accepted, but the device never says: back after a while
    ctx.eval('delete __postReplies["/api/hub/services/switch/turn_off"]; __timers = []')
    ctx.eval(tap)
    settle()
    check(ctx.eval(state) == "Off", "accepted: the new state stays while the device answers")
    hub_state = (f'(st) => {{ for (const d of __api["/api/hub/devices"].devices) for (const e of d.entities)'
                 f' if (e.entity_id === "{sw}") e.state = st; }}')
    ctx.eval(f'({hub_state})("on"); __gets.splice(0)')
    ctx.eval("__runTimers()")
    settle()
    check("/api/hub/devices" in json.loads(ctx.eval("JSON.stringify(__gets.splice(0))")),
          "no word from the device: the hub is asked what it knows now")
    check(ctx.eval(state) == "On", f"no word from the device: the hub's state shows ({ctx.eval(state)})")
    posts()
    # the switch took it but sent no change (it said what the hub already had): the hub's answer wins,
    # not what the tile showed before the tap
    ctx.eval('__timers = []')
    ctx.eval(tap)
    settle()
    ctx.eval(f'({hub_state})("off")')
    ctx.eval("__runTimers()")
    settle()
    check(ctx.eval(state) == "Off", f"re-read after a quiet tap: the hub says off, the tile says off ({ctx.eval(state)})")
    ctx.eval(f'({hub_state})("on")')
    ctx.eval("__runTimers(); loadDevices()")
    settle()
    posts()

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
    sec = ctx.eval('(() => { for (const c of document.getElementById("rooms").children)'
                   ' if (__find(c, (x) => x.attrs && x.attrs["data-name"] === "Porch cam").length) return __find(c, (x) => x.tagName === "H2")[0].textContent; })()')
    check(sec == "Cameras", f"cameras together at the top ({sec})")
    check("Offline: no answer from the camera" in ctx.eval(f'{tile("Garage cam")}.textContent'), "offline camera says why")
    # (a first try ran as the tile appeared, before this test gave the picture: start afresh)
    ctx.eval("camShots.clear(); refreshCams()")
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
    ctx.eval('__find(document.getElementById("camList"), (e) => e.textContent === "Name and login")[0].click()')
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
    check(ctx.eval('__find(document.getElementById("camList"), (e) => e.tagName === "BUTTON" && e.textContent === "Delete").length') == 0,
          "no Delete on the camera cards")
    check(ctx.eval('__find(document.getElementById("camList"), (e) => e.className === "livebadge").length') >= 1, "a Live badge on the picture")
    ctx.eval('__find(document.getElementById("camList"), (e) => e.textContent === "Name and login")[1].click()')
    check(ctx.eval('document.getElementById("ceDelete").style.display') == "", "Delete is inside Edit")
    ctx.eval('document.getElementById("ceDelete").click()')
    settle()
    p = posts()
    check(p and p[0]["path"] == "/api/cams/cam_2/delete", f"delete camera -> {p}")
    # camera settings: the hub's picture settings, the camera's own, its password
    ctx.eval('__api["/api/cams/cam_1/settings"] = {size: 4, quality: 1, camera: {night: 0, ir_level: 0, light: 0, brightness: 4,'
             ' sharpness: 4, contrast: 4, saturation: 4, flip: 0, mirror: 0, timestamp: 0, power_line: 60, status_light: 1}};'
             '__find(document.getElementById("camList"), (e) => e.textContent === "Picture")[0].click()')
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
             '__find(document.getElementById("camList"), (e) => e.textContent === "Picture")[0].click()')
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
    ctx.eval(f'__api["/api/hub/history"] = {json.dumps(hist)}; __api["/api/hub/logbook?limit=250"] = {json.dumps(log)};'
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
    ctx.eval('go("devices/batteries")')
    bl = ctx.eval('document.getElementById("devList").textContent')
    sel = ctx.eval('__find(document.getElementById("devChips"), (e) => e.tagName === "BUTTON" && e.className.includes("sel")).map((e) => e.textContent).join("|")')
    check("Battery 87%" in bl and sel.startswith("Batteries"), f"battery list ({bl[:120]}, {sel})")
    ctx.eval('go("")')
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
    check("Nearby Wi-Fi networks (2)" in res and "this hub" in res and "hidden" in res and "Strong" in res and "Weak" in res, "Wi-Fi table")
    scmap = json.loads(ctx.eval('JSON.stringify(__find(document.getElementById("scMap"), (e) => e.tagName === "TEXT" && (e.attrs.class || "") === "lbl").map((e) => e.textContent))'))
    check(scmap == ["Home", "hidden network"] or sorted(scmap) == ["Home", "hidden network"], f"the scan's map shows the networks heard ({scmap})")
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
    check(ctx.eval('document.getElementById("scStatus").textContent').startswith("Last scan"), "done status says when")
    ctx.eval('document.getElementById("scClose").click()')
    _e = errors(); check(_e == [], f"no errors in scan {_e}")

    # notifications: the bell counts unread ones, opening it marks them read, push settings save
    now = int(ctx.eval("Math.floor(Date.now() / 1000)"))
    notes = {"seq": 3, "unread": 1, "notifications": [{"id": 2, "t": now - 60, "title": "Door", "message": "Back door is open", "read": False}],
             "push": {"kind": "ntfy", "target": "ntfy.sh/…", "last_ok": now - 30}}
    ctx.eval(f'__api["/api/notify"] = {json.dumps(notes)}; loadNotes(false)')
    settle()
    check(ctx.eval('document.getElementById("bellCount").textContent') == "1" and
          "show" in ctx.eval('document.getElementById("bellCount").className'), "bell shows 1 unread")
    ctx.eval('__api["/api/hub/alerts"] = {battery: true, offline: true, low_pct: 20, grace_s: 600, active: []}')
    posts()
    ctx.eval('document.getElementById("btnBell").click()')
    settle()
    check(ctx.eval('[document.getElementById("alBatt").checked, document.getElementById("alPct").value, document.getElementById("alMin").value].join()') == "true,20,10",
          "alert settings shown")
    ctx.eval('document.getElementById("alMin").value = "30"; document.getElementById("alMin").fire("change")')
    settle()
    bell_posts = posts()
    p = [x for x in bell_posts if x["path"] == "/api/hub/alerts"]
    check(p and p[-1]["body"] == {"battery": True, "offline": True, "low_pct": 20, "grace_s": 1800}, f"alert settings saved -> {p}")
    ctx.eval('document.getElementById("btnBell").click()')
    settle()
    nl = ctx.eval('document.getElementById("notesList").textContent')
    check("Back door is open" in nl, f"notification listed ({nl[:80]})")
    check(any(x["path"] == "/api/notify/read" for x in bell_posts + posts()), "opening the bell marks them read")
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
    check(ctx.eval(f'!{tile("Movie night")}'), "scenes are chips, not tiles")
    ctx.eval('__find(document.getElementById("sceneChips"), (e) => e.tagName === "BUTTON" && e.textContent === "🎬 Movie night")[0].click()')
    settle()
    p = posts()
    check(p and p[0]["path"] == "/api/hub/services/scene/turn_on" and p[0]["body"] == {"entity_id": "scene_s1_state"}, f"scene chip on Home -> {p}")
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

    # favorites: the star posts it; a favourite shows in its own section first
    ctx.eval('(() => { const b = __find(%s, (e) => e.className === "star")[0]; b.click(); })()' % tile("Guest mode"))
    settle()
    p = posts()
    check(p and p[0]["path"] == "/api/hub/entities/helper_h1_state" and p[0]["body"] == {"favorite": True}, f"star -> {p}")
    heads = ctx.eval('__find(document.getElementById("rooms"), (e) => e.tagName === "H2").map((e) => e.textContent).join("|")')
    check(heads.startswith("★ Favorites|"), f"favorites first ({heads})")
    # search: only matching tiles, rooms without any disappear; the favorites section hides while searching
    ctx.eval('document.getElementById("search").value = "house"; document.getElementById("search").fire("input")')
    heads = ctx.eval('__find(document.getElementById("rooms"), (e) => e.tagName === "H2").map((e) => e.textContent).join("|")')
    names = ctx.eval('__find(document.getElementById("rooms"), (e) => e.className === "name").map((e) => e.textContent).join("|")')
    check(heads == "" and "House mode" in names and "House alarm" in names and "Switch" not in names, f"search ({heads}: {names})")
    ctx.eval('document.getElementById("search").value = "zzz"; document.getElementById("search").fire("input")')
    check("Nothing matches" in ctx.eval('document.getElementById("rooms").textContent'), "search with no match")
    ctx.eval('document.getElementById("search").value = ""; document.getElementById("search").fire("input")')
    # room order: the Rooms list's arrows post the new order; tiles follow the areas' order
    ctx.eval('areas = ["Living room", "Hall"]; render()')
    heads = ctx.eval('__find(document.getElementById("rooms"), (e) => e.tagName === "H2").map((e) => e.textContent).join("|")')
    check(heads == "★ Favorites|Cameras|Living room|Hall|Other", f"rooms in the set order ({heads})")
    ctx.eval('renderRooms(); __find(document.getElementById("roomList"), (e) => e.tagName === "BUTTON" && e.textContent === "↓")[0].click()')
    settle()
    p = posts()
    check(p and p[0]["path"] == "/api/hub/areas/order" and p[0]["body"] == {"areas": ["Hall", "Living room"]}, f"room moved -> {p}")
    # pages: the sidebar opens a page, its parts are tabs, sections show in the page (not as a dialog)
    ctx.eval('document.getElementById("navAutomations").click()')
    settle()
    check(ctx.eval('document.getElementById("autosDlg").classList.contains("page")'), "Automations page shows its list")
    check(ctx.eval('document.getElementById("homeView").style.display') == "none", "Home hidden on another page")
    check(ctx.eval('document.getElementById("navAutomations").classList.contains("on")') and
          not ctx.eval('document.getElementById("navHome").classList.contains("on")'), "sidebar marks the page")
    tabs = ctx.eval('document.getElementById("pageTabs").children.map((b) => b.textContent).join("|")')
    check(tabs == "Automations|Scenes|Helpers|Alarm", f"page tabs ({tabs})")
    ctx.eval('document.getElementById("pageTabs").children[1].click()')
    settle()
    check(ctx.eval('document.getElementById("scenesDlg").classList.contains("page")') and
          not ctx.eval('document.getElementById("autosDlg").classList.contains("page")') and
          not ctx.eval('document.getElementById("autosDlg").classList.contains("show")'), "tab switches the section")
    ctx.eval('document.getElementById("btnBell").click()')
    settle()
    check(ctx.eval('document.getElementById("notesDlg").classList.contains("page")') and
          ctx.eval('document.getElementById("navActivity").classList.contains("on")'), "the bell opens Activity · Notifications")
    posts()  # opening them marks them read
    # search finds settings and pages by name, Enter goes there
    ctx.eval('const s = document.getElementById("search"); s.value = "wifi"; s.fire("input")')
    t = ctx.eval('document.getElementById("searchGo").textContent')
    check("Wi-Fi network" in t and ctx.eval('document.getElementById("searchGo").classList.contains("show")'), f"search offers settings ({t!r})")
    ctx.eval('document.getElementById("search").fire("keydown", {key: "Enter"})')
    settle()
    check(ctx.eval('document.getElementById("settingsDlg").classList.contains("page")') and
          ctx.eval('document.getElementById("stWifi").classList.contains("on")'), "Enter goes to Settings · Wi-Fi")
    check(ctx.eval('document.getElementById("search").value') == "", "search cleared after going")
    ctx.eval('go("")')
    settle()
    check(ctx.eval('document.getElementById("homeView").style.display') == "" and
          not ctx.eval('document.getElementById("settingsDlg").classList.contains("page")') and
          not ctx.eval('document.getElementById("settingsDlg").classList.contains("show")'), "back to Home closes the page")
    # logbook filter
    ctx.eval('__api["/api/hub/logbook?limit=250"] = {entries: [[1797100000, "helper_h2_state", "Night", "s"], [1797090000, "helper_h1_state", "on", "s"]]};'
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
    ctx.eval('__find(document.getElementById("adZw"), (e) => e.tagName === "BUTTON" && ["Start", "Try again"].includes(e.textContent))[0].click()')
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
    # Z-Wave with a code (PIN / QR) given first, then a device that needs its PIN typed
    ctx.eval('__find(document.getElementById("adZw"), (e) => e.tagName === "INPUT")[0].value = " 12345 "')
    ctx.eval('__find(document.getElementById("adZw"), (e) => e.tagName === "BUTTON" && ["Start", "Try again"].includes(e.textContent))[0].click()')
    settle()
    p = [x for x in posts() if x["path"] == "/api/inclusion/start"]
    check(p and p[0]["body"] == {"code": "12345"}, f"Start with the device's code -> {p}")
    ctx.eval('__api["/api/status"].controller.inclusion = "including"; __runTimers()')
    settle()
    ctx.eval('__api["/api/status"].controller.inclusion = "idle"; __api["/api/status"].controller.inclusion_result = "added"; '
             '__api["/api/status"].controller.security = {keys: true, bootstrap: "pin", node: 12, left_s: 230, granting: ["S2 Access Control"], '
             'dsk_hint: "xxxxx-11111-22222-33333-44444-55555-66666-77777"}; __runTimers()')
    settle()
    zt = ctx.eval('document.getElementById("adZw").textContent')
    check("Enter the device's PIN" in zt and "S2 Access Control" in zt and "…11111-22222" in zt, f"PIN asked after adding ({zt[:200]!r})")
    pin = '__find(document.getElementById("adZw"), (e) => e.tagName === "INPUT" && e.attrs.placeholder === "5 digits")[0]'
    zbtn = lambda t: f'__find(document.getElementById("adZw"), (e) => e.tagName === "BUTTON" && e.textContent === {json.dumps(t)})[0]'
    ctx.eval(f'{pin}.value = "9"; {zbtn("Confirm")}.click()')
    settle()
    check(not [x for x in posts() if x["path"] == "/api/inclusion/pin"], "a short PIN isn't sent")
    ctx.eval(f'{pin}.value = "54321"; {zbtn("Confirm")}.click()')
    settle()
    p = [x for x in posts() if x["path"] == "/api/inclusion/pin"]
    check(p and p[0]["body"] == {"pin": "54321"}, f"PIN sent -> {p}")
    ctx.eval('__api["/api/status"].controller.security = {keys: true, bootstrap: "idle", last: {ok: true, node: 12, granted: ["S2 Access Control"]}}; __runTimers()')
    settle()
    zt = ctx.eval('document.getElementById("adZw").textContent')
    check("Secure" in zt and "encrypted: S2 Access Control" in zt, f"secure result shown ({zt[:200]!r})")
    check(errors() == [], "no errors adding a secure Z-Wave device")
    # a SmartStart QR code in Add device goes on the SmartStart list instead
    ctx.eval('__postReplies["/api/inclusion/start"] = {dsk: "12345-12345-12345-12345-12345-12345-12345-12345", protocol: "long_range", name: ""}')
    ctx.eval('addZw = null; renderAddZw(); __find(document.getElementById("adZw"), (e) => e.tagName === "INPUT")[0].value = "9001"')
    ctx.eval('__find(document.getElementById("adZw"), (e) => e.tagName === "BUTTON" && ["Start", "Try again"].includes(e.textContent))[0].click()')
    settle()
    zt = ctx.eval('document.getElementById("adZw").textContent')
    check("On the SmartStart list for Long Range" in zt and "plug the device in" in zt, f"SmartStart code in Add device ({zt[:160]!r})")
    ctx.eval('delete __postReplies["/api/inclusion/start"]')
    check(errors() == [], "no errors with a SmartStart code in Add device")
    # "Scan QR code": the real code check (qrscan.js), a stand-in camera that "sees" the given text
    ctx.eval("var window = globalThis.window || globalThis; window.jsQR = () => null;")
    ctx.eval(open(os.path.join(os.path.dirname(sys.argv[2]), "qrscan.js")).read())
    dsk = "1111122222333334444455555666667777788888"
    qrtext = "9001" + "12345" + "135" + dsk + "0010"
    ctx.eval('window.__seen = []; espQr.scan = async (o) => { for (const t of window.__qrShow) { const why = o.accept(t); '
             'window.__seen.push(why); if (!why) return t; } return null; };')
    scanbtn = '__find(document.getElementById("adZw"), (e) => e.tagName === "BUTTON" && e.textContent === "📷 Scan QR code")[0]'
    posts()
    ctx.eval(f'addZw = null; renderAddZw(); window.__qrShow = ["https://example.com", {json.dumps(qrtext)}]; {scanbtn}.click()')
    settle()
    p = [x for x in posts() if x["path"] == "/api/inclusion/start"]
    check(p and p[-1]["body"] == {"code": qrtext}, f"scanned QR code starts adding with it -> {p[-1:]}")
    seen = json.loads(ctx.eval("JSON.stringify(window.__seen)"))
    check(len(seen) == 2 and "isn't a Z-Wave" in seen[0] and seen[1] == "", f"a web link is refused, the Z-Wave code taken ({seen})")
    # the PIN prompt: scanning gives the PIN; another device's label is refused
    ctx.eval('__api["/api/status"].controller.inclusion = "idle"; __api["/api/status"].controller.inclusion_result = "added"; '
             f'__api["/api/status"].controller.security = {{keys: true, bootstrap: "pin", node: 13, left_s: 200, granting: ["S2 Authenticated"], '
             f'dsk_hint: "xxxxx-22222-33333-44444-55555-66666-77777-88888"}}; __runTimers()')
    settle()
    posts()
    other = "9001" + "12345" + "135" + "1111199999" + dsk[10:]
    ctx.eval(f'window.__seen = []; window.__qrShow = [{json.dumps(other)}, {json.dumps(qrtext)}]; {scanbtn}.click()')
    settle()
    p = [x for x in posts() if x["path"] == "/api/inclusion/pin"]
    check(p and p[0]["body"] == {"pin": "11111"}, f"scanned QR code gives the PIN -> {p}")
    seen = json.loads(ctx.eval("JSON.stringify(window.__seen)"))
    check(seen and "different device" in seen[0], f"another device's code refused ({seen})")
    ctx.eval('__api["/api/status"].controller.security = {keys: true, bootstrap: "idle"}; __runTimers()')
    settle()
    check(errors() == [], "no errors scanning QR codes")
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
    ctx.eval('document.getElementById("navSettings").click()')
    settle()
    check(ctx.eval('document.getElementById("settingsDlg").classList.contains("show")'), "Settings opens from the sidebar")
    check(ctx.eval('document.getElementById("pageTabs").children.length') == 7, "Settings has its tabs (the alarm is under Automations)")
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
    check(p and p[0]["path"] == "/api/weather" and p[0]["body"] == {"lat": 40.7123, "lon": -74.0061, "place": "", "unit": "F"},
          f"location, with the weather's name and unit -> {p}")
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
    # the stick has another network: asked again, then sent with replace=1
    ctx.eval("""__postReplies["/api/backup/full/restore"] = { __status: 409, need: "replace_stick", error: "this file is for Z-Wave network 1a2b3c4d, but the stick has network 00c0ffee" };
      __postReplies["/api/backup/full/restore?replace=1"] = { result: "ok", zwave: "replaced" };
      document.getElementById("btnFullRestore").click()""")
    for _ in range(3):
        settle()
    p = [x["path"] for x in posts()]
    check(p == ["/api/backup/full/restore", "/api/backup/full/restore?replace=1"], f"replace asked for -> {p}")
    t = ctx.eval('document.getElementById("toast").textContent')
    check("restarting with the file's network" in t, f"replace result shown -> {t}")
    ctx.eval("""__postReplies["/api/backup/full/restore"] = { result: "ok", zwave: "reloaded" };
      document.getElementById("btnFullRestore").click()""")
    for _ in range(3):
        settle()
    check(len(posts()) == 1 and "stick was left" in ctx.eval('document.getElementById("toast").textContent'), "same network: stick kept")
    # the saved controller backup is out of date: one is made, then the download goes ahead
    ctx.eval("""__downloads.length = 0; var __savedStatus = __api["/api/status"];
      __api["/api/backup/full"] = { __status: 409, need: "controller_backup", error: "devices were added" };
      __api["/api/status"] = { controller: { state: "ready", nvm_backup: { state: "done" } } };
      document.getElementById("btnFullDownload").click()""")
    settle()
    ctx.eval("""__api["/api/backup/full"] = { format: "espdomo-backup" };""")
    for _ in range(4):
        ctx.eval("__runTimers()")
        settle()
    p = [x["path"] for x in posts()]
    dl = ctx.eval("JSON.stringify(__downloads)")
    check(p == ["/api/controller/nvm-backup"] and dl == '["espdomo-00c0ffee-full.json"]', f"fresh controller backup, then download -> {p} {dl}")
    ctx.eval('__api["/api/status"] = __savedStatus; delete __postReplies["/api/backup/full/restore"]')
    _e = errors(); check(_e == [], f"no errors in backup {_e}")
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
    # the broker on the hub: one tick, then what to type into Home Assistant
    ctx.eval('document.getElementById("mqttBroker").checked = true; mqttBrokerShow();'
             'document.getElementById("btnMqtt").click()')
    settle()
    p = posts()
    check(p and p[0]["path"] == "/api/system/mqtt" and p[0]["body"] == {"broker": True, "prefix": "zwave", "discovery": True}, f"broker on -> {p}")
    check(ctx.eval('document.getElementById("mqttOwn").hidden'), "the broker fields hide when the hub runs the broker")
    ctx.eval('setStatus.system.mqtt = { configured: true, connected: true, published: 3, broker: { on: true, running: true, port: 1883,'
             ' user: "espdomo", password: "Secret12345678901234" } }; renderSettings()')
    bi = ctx.eval('document.getElementById("mqttBrokerInfo").textContent')
    check("port 1883" in bi and "espdomo" in bi and "Secret12345678901234" in bi, f"how to connect Home Assistant {bi!r}")
    ctx.eval('document.getElementById("mqttBroker").checked = false; document.getElementById("btnMqtt").click()')
    settle()
    p = posts()
    check(p and p[0]["body"] == {"broker": False, "prefix": "zwave", "discovery": True}, f"broker off -> {p}")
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
    ctx.eval('__find(document.getElementById("protoPage"), (e) => e.tagName === "BUTTON" && e.textContent === "‹ All radios")[0].click()')
    check(ctx.eval('document.getElementById("protoPage").textContent') == "", "back to the list")
    ctx.eval(f'({card})("Thread").click()')
    check("802.15.4" in ctx.eval('document.getElementById("protoPage").textContent'), "Thread page explains the radio")
    ctx.eval('__find(document.getElementById("protoPage"), (e) => e.tagName === "BUTTON" && e.textContent === "‹ All radios")[0].click()')
    ctx.eval(f'({card})("Wi-Fi devices").click()')
    check("Kasa plugs1" in ctx.eval('document.getElementById("protoPage").textContent'), "Wi-Fi devices page counts")
    ctx.eval('document.getElementById("settingsClose").click()')
    check(not ctx.eval('document.getElementById("settingsDlg").classList.contains("show")'), "Settings closes")
    check(errors() == [], "no errors in settings")

    # ---- simpler navigation: Home at a glance, the device list, rooms, old links ----
    ctx.eval('go(""); attentionOpen = false; homeFilter = null; render()')
    chips = ctx.eval('document.getElementById("homeChips").textContent')
    check("needs attention" in chips or "need attention" in chips, f"attention is a chip ({chips!r})")
    check("fold" in ctx.eval('document.getElementById("attention").className'), "the attention list starts folded")
    ctx.eval('__find(document.getElementById("homeChips"), (e) => e.tagName === "BUTTON" && e.textContent.includes("attention"))[0].click()')
    check(ctx.eval('document.getElementById("attention").className') == "attention", "the chip opens the attention list")
    check(ctx.eval('__find(document.getElementById("attention"), (e) => e.className === "att").length') >= 1, "attention items can be clicked")
    ctx.eval('__find(document.getElementById("attention"), (e) => e.className === "att")[0].click()')
    check(ctx.eval('document.getElementById("entityDlg").classList.contains("show")'), "an attention item opens its device")
    ctx.eval('document.getElementById("edCancel").click()')
    # the "on" chip shows only what is on
    ctx.eval(f'findEntity("{sw}").state = "on"; render()')
    ctx.eval('__find(document.getElementById("homeChips"), (e) => e.tagName === "BUTTON" && / on$/.test(e.textContent))[0].click()')
    names = ctx.eval('__find(document.getElementById("rooms"), (e) => e.className === "name").map((e) => e.textContent).join("|")')
    check("Lamp" in names and "Thermostat" not in names, f"the on chip filters Home ({names})")
    ctx.eval('homeFilter = null; render()')
    check("Heat/Cool" in ctx.eval(f'__find({tile("Thermostat")}, (e) => e.tagName === "OPTION").map((o) => o.textContent).join("|")') or
          "Heat" in ctx.eval(f'__find({tile("Thermostat")}, (e) => e.tagName === "OPTION").map((o) => o.textContent).join("|")'), "thermostat modes in words")
    # the device list: every device, Settings and Remove
    ctx.eval('go("devices")')
    settle()
    check(ctx.eval('document.getElementById("devsDlg").classList.contains("page")'), "Devices opens on the device list")
    lst = ctx.eval('document.getElementById("devList").textContent')
    check("Colour bulb" in lst and "Porch cam" in lst and "Movie night" not in lst and "Z-Wave controller" not in lst, f"device list ({lst[:160]!r})")
    row = lambda dev: f'__find(document.getElementById("devList"), (e) => e.attrs && e.attrs["data-device"] === {json.dumps(dev)})[0]'
    check(ctx.eval(f'__find({row("mesh_1")}, (e) => e.tagName === "BUTTON").length') == 0, "no Settings or Remove buttons on a device row")
    ctx.eval(f'{row("mesh_1")}.click()')
    check(ctx.eval('document.getElementById("entityDlg").classList.contains("show") && document.getElementById("entityDlg").classList.contains("manage")'),
          "tapping a device row opens its settings, settings first")
    check(ctx.eval('document.getElementById("edSettings").open') is True, "settings unfolded from the device list")
    check(ctx.eval('document.getElementById("edNameWrap").style.display') == "none" and ctx.eval('document.getElementById("edDevNameLbl").textContent') == "Name",
          "a one-part device: one name and one room")
    check(ctx.eval('document.getElementById("edRemove").style.display') == "" and ctx.eval('document.getElementById("edZwave").style.display') == "none",
          "Remove is in the device's settings")
    ctx.eval('globalThis.confirm = () => true; document.getElementById("edRemove").click()')
    settle()
    p = posts()
    check(p and p[0]["path"] == "/api/mesh/mesh_1/delete", f"remove from the device's settings -> {p}")
    check(not ctx.eval('document.getElementById("entityDlg").classList.contains("show")'), "settings close after removing")
    ctx.eval(f'{row(f"zwave_{home}_2")}.click()')
    check(ctx.eval('document.getElementById("edRemove").style.display') == "none" and ctx.eval('document.getElementById("edZwave").style.display') == "" and
          True, "a Z-Wave device is removed on the Z-Wave page (a link to it in its settings)")
    ctx.eval('document.getElementById("edCancel").click()')
    # the room right in the list
    ctx.eval(f'(() => {{ const s = __find({row("cam_2")}, (e) => e.tagName === "SELECT")[0]; s.value = "Hall"; s.fire("change"); }})()')
    settle()
    p = posts()
    check(p and p[0]["path"] == "/api/hub/devices/cam_2" and p[0]["body"] == {"area": "Hall"}, f"room picked in the device list -> {p}")
    # hidden devices: a badge, Show on Home, and a chip
    ctx.eval(f'devices.find((d) => d.id === "cam_2").entities.forEach((x) => {{ x.hidden = true; }}); renderDevs()')
    check("Hidden from Home" in ctx.eval(f'{row("cam_2")}.textContent'), "hidden device has a badge")
    chips = ctx.eval('document.getElementById("devChips").textContent')
    check("Hidden (2)" in chips, f"a Hidden chip, with the one hidden before ({chips})")
    ctx.eval('go("devices/hidden")')
    lst = ctx.eval('document.getElementById("devList").textContent')
    check("Garage cam" in lst and "Porch cam" not in lst, f"the hidden link shows only hidden devices ({lst[:80]!r})")
    ctx.eval(f'__find({row("cam_2")}, (e) => e.tagName === "BUTTON" && e.textContent === "Show on Home")[0].click()')
    settle()
    p = posts()
    check(p and all(x["path"].startswith("/api/hub/entities/") and x["body"] == {"hidden": False} for x in p), f"Show on Home -> {p}")
    ctx.eval('go("devices/batteries")')
    check("sel" in ctx.eval('__find(document.getElementById("devChips"), (e) => e.textContent.startsWith("Batteries"))[0].className'),
          "the old Batteries link opens the device list's Batteries chip")
    ctx.eval('go("devices")')
    check("sel" in ctx.eval('document.getElementById("devChips").children[0].className'), "Devices opens on All")
    ctx.eval('document.getElementById("devAdd").click()')
    check(ctx.eval('document.getElementById("addDlg").classList.contains("show")'), "Add device on the Devices page")
    ctx.eval('document.getElementById("adClose").click()')
    ctx.eval('document.getElementById("devFilter").value = "porch"; document.getElementById("devFilter").fire("input")')
    lst = ctx.eval('document.getElementById("devList").textContent')
    check("Porch cam" in lst and "Colour bulb" not in lst, "device list filter")
    ctx.eval('document.getElementById("devFilter").value = ""')
    # rooms: pick a device's room right there
    ctx.eval('go("devices/rooms")')
    settle()
    ctx.eval('(() => { const s = __find(document.getElementById("roomList"), (e) => e.tagName === "SELECT" && e.attrs["aria-label"] === "Room for Garage cam")[0];'
             ' s.value = "Hall"; s.fire("change"); })()')
    settle()
    p = posts()
    check(p and p[0]["path"] == "/api/hub/devices/cam_2" and p[0]["body"] == {"area": "Hall"}, f"device moved to a room -> {p}")
    # a device without a room opens with its settings showing
    ctx.eval(f'openEntity(findEntity("{sw}"), devices.find((d) => d.id === "zwave_{home}_2"))')
    ctx.eval(f'(() => {{ const e = Object.assign({{}}, findEntity("{sw}"), {{area: null}}); openEntity(e, devices.find((d) => d.id === "zwave_{home}_2")); }})()')
    check(ctx.eval('document.getElementById("edSettings").open') is True, "no room yet: settings open")
    ctx.eval('document.getElementById("edCancel").click()')
    # old links and search for devices
    ctx.eval('showPage("settings/alarm")')
    settle()
    check(ctx.eval('document.getElementById("navAutomations").classList.contains("on")') and
          ctx.eval('document.getElementById("alarmDlg").classList.contains("page")'), "the alarm moved to Automations; the old link still works")
    ctx.eval('go(""); const s2 = document.getElementById("search"); s2.value = "porch"; s2.fire("input")')
    t = ctx.eval('document.getElementById("searchGo").textContent')
    check("Porch cam · camera settings" in t and "Porch cam · live" in t, f"search finds a camera's live view and settings ({t!r})")
    ctx.eval('document.getElementById("search").value = ""; document.getElementById("search").fire("input"); closeSearch()')
    # an automation that uses a removed device says so
    d = ctx.eval('describe({triggers: [{type: "state", entity_id: "zwave_gone_1", to: "on"}], actions: [{service: "switch.turn_on", entity_id: "kasa_gone_switch"}]})')
    check("a Z-Wave device the hub can't find" in d and "a removed device: turn on" in d and "_gone" not in d, f"missing devices in words ({d})")
    check(ctx.eval('missingIn({triggers: [{type: "state", entity_id: "zwave_gone_1"}], actions: []})'), "missing device flagged")
    # empty lists say what they are for and offer the one thing to do
    ctx.eval('scenes = []; renderScenes()')
    t = ctx.eval('document.getElementById("sceneList").textContent')
    check("No scenes yet" in t and "+ New scene" in t, f"empty scenes ({t!r})")
    # automations: the card opens the editor, Delete lives inside it
    ctx.eval('autos = [{id: "a1", name: "Door alarm", enabled: true, triggers: [], conditions: [], actions: []}]; renderAutos()')
    check(ctx.eval('__find(document.getElementById("autoList"), (e) => e.tagName === "BUTTON" && (e.textContent === "Delete" || e.textContent === "Edit")).length') == 0,
          "no Edit or Delete on automation cards")
    ctx.eval('__find(document.getElementById("autoList"), (e) => e.className === "auto tap")[0].click()')
    check(ctx.eval('document.getElementById("autoEdit").classList.contains("show") && document.getElementById("aeDelete").style.display === ""'),
          "an automation card opens its editor, with Delete")
    ctx.eval('globalThis.confirm = () => true; document.getElementById("aeDelete").click()')
    settle()
    p = posts()
    check(p and p[0]["path"] == "/api/hub/automations/a1/delete", f"delete from the editor -> {p}")
    # a new automation
    ctx.eval('openAuto(null)')
    check(ctx.eval('document.getElementById("aeDelete").style.display') == "none", "nothing to delete on a new automation")
    ctx.eval('document.getElementById("aeCancel").click()')
    # phone tabs: short names
    ctx.eval('go("settings/protocols")')
    settle()
    t = ctx.eval('__find(document.getElementById("pageTabs"), (e) => e.className === "ps").map((e) => e.textContent).join("|")')
    check(t == "Remote|Radios|Backup|System", f"short tab names for phones ({t})")
    # editors are real dialogs, named by their heading
    # (the stub DOM has no parsed HTML, so the heading that names it is checked in a browser)
    check(ctx.eval('[document.getElementById("entityDlg").attrs.role, document.getElementById("entityDlg").attrs["aria-modal"]].join("|")')
          == "dialog|true", "the device editor is a modal dialog")
    # every page has its title; the current section is marked for screen readers; a new page takes the focus
    ctx.eval('go("cameras")')
    settle()
    check(ctx.eval('document.getElementById("pageHead").style.display') == "" and ctx.eval('document.getElementById("pageTitle").textContent') == "Cameras",
          "a one-part page still shows its title")
    check(ctx.eval('document.activeElement === document.getElementById("pageTitle")'), "going to a page moves the focus to its title")
    ctx.eval('go("devices/groups")')
    settle()
    cur = ctx.eval('document.getElementById("pageTabs").children.filter((b) => b.attrs["aria-current"] === "page").map((b) => b.textContent).join("|")')
    check(cur == "Groups", f"the current section is marked ({cur})")
    check(ctx.eval('document.getElementById("btnAdd").style.display') == "none", "Devices has one Add device button, not two")
    ctx.eval('go("")')
    check(ctx.eval('document.getElementById("btnAdd").style.display') == "", "Add device is back in the header off the Devices page")
    # search is a combobox: the highlighted pick is announced, arrows and Enter use the same list
    ctx.eval('const s3 = document.getElementById("search"); s3.value = "backup"; s3.fire("input")')
    check(ctx.eval('document.getElementById("search").attrs["aria-expanded"]') == "true" and
          ctx.eval('document.getElementById("search").attrs["aria-activedescendant"]') == "sg0", "search tells what is highlighted")
    check("Backup and updates" in ctx.eval('document.getElementById("searchGo").textContent'), "search uses the tab's name")
    check("Nothing matches" not in ctx.eval('document.getElementById("rooms").textContent'), "no 'Nothing matches' when a page matches")
    ctx.eval('go("settings"); const s4 = document.getElementById("search"); s4.value = "lamp"; s4.fire("input")')
    n = ctx.eval('document.getElementById("searchGo").children.length')
    ctx.eval('for (let i = 0; i < ' + str(n - 1) + '; i++) document.getElementById("search").fire("keydown", {key: "ArrowDown"})')
    check(ctx.eval('document.getElementById("search").attrs["aria-activedescendant"]') == f"sg{n - 1}" and
          ctx.eval('document.getElementById("searchGo").children[' + str(n - 1) + '].textContent').startswith("Devices matching"),
          "the arrows reach the 'on Home' row")
    ctx.eval('document.getElementById("search").fire("keydown", {key: "Enter"})')
    settle()
    check(ctx.eval('document.getElementById("homeView").style.display') == "", "Enter on the 'on Home' row goes Home")
    ctx.eval('document.getElementById("search").value = ""; document.getElementById("search").fire("input"); closeSearch()')
    check(ctx.eval('document.getElementById("search").attrs["aria-expanded"]') == "false", "closed search says so")
    # round 4: no menus that are gone; search keeps "on Home", knows type words, Z-Wave tools and actions
    check("☰ More" not in html, "no pointers to the old ☰ More menu")
    readme = open(os.path.join(os.path.dirname(os.path.abspath(sys.argv[2])), "..", "..", "README.md"), encoding="utf-8").read()
    check("Home → " not in readme and "→ Scan" not in readme and "#settings`" not in readme, "README names the places the app has now")
    ctx.eval('go("settings"); document.getElementById("search").value = "house"; pickSearch("")')
    settle()
    check(ctx.eval('document.getElementById("search").value') == "house" and "House mode" in ctx.eval('document.getElementById("rooms").textContent'),
          "'on Home' keeps the search and shows the matching devices")
    ctx.eval('document.getElementById("search").value = "heal"')
    check(ctx.eval('searchMatches()[0][0]').startswith("Z-Wave settings"), f"'heal' finds the Z-Wave settings first ({ctx.eval('searchMatches()[0][0]')})")
    ctx.eval('document.getElementById("search").value = "new automation"')
    check(ctx.eval('searchMatches()[0][0]') == "New automation", "search can start a new automation")
    ctx.eval('document.getElementById("search").value = "switch"')
    check(ctx.eval('searchMatches().some((m) => m[3] === "Device")'), "type words find devices")
    ctx.eval('document.getElementById("search").value = ""; render(); closeSearch(); go("")')
    # a new automation from a template is not an edit
    ctx.eval(f'openAuto(null, {{triggers: [{{type: "state", entity_id: "{sw}"}}]}})')
    check(ctx.eval('autoEditing === null && document.getElementById("aeDelete").style.display === "none" && document.getElementById("aeTitle").textContent === "New automation"'),
          "an automation from a template is new")
    ctx.eval('document.getElementById("aeCancel").click()')
    check(ctx.eval('stateValueInput("", "").tagName === "SELECT" && stateValueInput("", "").disabled === true'), "no free-text state before a device is picked")
    # the device dialog links to what uses it, and can start an automation
    ctx.eval(f'autos = [{{id: "a9", name: "Night light", enabled: true, triggers: [{{type: "state", entity_id: "{sw}"}}], conditions: [], actions: []}}]')
    ctx.eval(f'openEntity(findEntity("{sw}"), devices.find((d) => d.id === "zwave_{home}_2"))')
    settle()
    t = ctx.eval('document.getElementById("edUses").textContent')
    check("Night light" in t and "New automation with this device" in t, f"device dialog shows where it is used ({t!r})")
    ctx.eval('__find(document.getElementById("edUses"), (e) => e.tagName === "BUTTON" && e.textContent.includes("New automation"))[0].click()')
    check(ctx.eval('document.getElementById("autoEdit").classList.contains("show") && !document.getElementById("entityDlg").classList.contains("show") && autoEditing === null'),
          "'New automation with this device' opens a new automation")
    ctx.eval('document.getElementById("aeCancel").click(); autos = []')
    # notifications: the empty list offers to make one; Settings shows the phone status
    ctx.eval('notes = Object.assign({}, notes, {notifications: []}); renderNotes()')
    check("Notify me when" in ctx.eval('document.getElementById("notesList").textContent'), "empty notifications offer to set one up")
    ctx.eval('document.getElementById("alNotify").click()')
    check(ctx.eval('document.getElementById("autoEdit").classList.contains("show") && document.getElementById("aeName").value === "Alarm went off"'),
          "the alarm page starts an 'alarm went off' automation")
    ctx.eval('document.getElementById("aeCancel").click()')
    # Home offers a first scene when there are none
    ctx.eval('sceneFromNow()')
    check(ctx.eval('document.getElementById("sceneEdit").classList.contains("show")'), "save the current state as a scene from Home")
    ctx.eval('document.getElementById("scCancel").click()')
    # after adding a device, Done shows it on Home
    ctx.eval('go("settings"); const real = devices.filter(isRealDevice); addStart = new Set(devices.filter((d) => d !== real[0]).map((d) => d.id)); addSeen = new Set(addStart); document.getElementById("adClose").click()')
    settle()
    check(ctx.eval('document.getElementById("homeView").style.display') == "", "Done after adding a device goes Home")
    ctx.eval('go("")')
    check(errors() == [], "no errors in the simpler navigation")
    # round 5: a dropout of a moment is folded away; a removed device's diagnostics are skipped
    f = ctx.eval('JSON.stringify(foldBlips([[100, "a", "off"], [200, "a", "unavailable"], [230, "a", "off"], [300, "b", "unavailable"], [900, "b", "on"], [1000, "a", "on"]]))')
    check(json.loads(f) == [[100, "a", "off"], [300, "b", "unavailable"], [900, "b", "on"], [1000, "a", "on"]], f"a short dropout is folded, a long one kept ({f})")
    f = ctx.eval('JSON.stringify(foldBlips([[100, "a", "on"], [200, "a", "unavailable"], [230, "a", "off"]]))')
    check(json.loads(f) == [[100, "a", "on"], [230, "a", "off"]], f"a dropout that comes back changed keeps the change ({f})")
    check(ctx.eval('DIAG_ID.test("zwave_e1_7_x_rssi") && DIAG_ID.test("zwave_e1_7_x_status") && !DIAG_ID.test("zwave_e1_7_0_37_0_0")'), "diagnostic ids are known")
    check(ctx.eval('autoLabel("zwave_gone_9_0_37_0_0")') == "a Z-Wave device the hub can't find", "the logbook names a removed device in words")
    ctx.eval(f'__api["/api/hub/logbook?limit=250"] = {{entries: [[1797100090, "{sw}", "off", "s"], [1797100030, "{sw}", "unavailable", "s"],'
             f' [1797100000, "zwave_gone_9_x_rssi", "-74", "s"], [1797099000, "zwave_gone_9_0_37_0_0", "unknown", "s"], [1797098000, "zwave_gone_9_0_37_0_0", "on", "s"], [1797090000, "{sw}", "off", "s"]]}};'
             'document.getElementById("btnLog").click()')
    settle()
    lb = ctx.eval('Array.from(document.getElementById("logList").children).filter((r) => r.hay !== undefined).map((r) => r.textContent).join("|")')
    check("Unavailable" not in lb and "rssi" not in lb and "zwave_gone" not in lb and "Unknown" not in lb and lb.count("Off") == 1
          and "a Z-Wave device the hub can't find On" in lb, f"logbook: no blips, no raw ids ({lb})")
    ctx.eval('document.getElementById("logClose").click()')
    # an automation using a device the hub can't find says so in its box
    ctx.eval('openAuto({id: "a8", name: "Gone", enabled: true, triggers: [{type: "state", entity_id: "zwave_gone_9_0_37_0_0"}], conditions: [],'
             ' actions: [{service: "switch.turn_on", entity_id: "zwave_gone_9_0_37_0_0"}]})')
    miss = ctx.eval('["aeTrigs", "aeActs"].flatMap((id) => __find(document.getElementById(id), (e) => e.tagName === "SELECT" && e.classList.contains("missing"))).map((s) => s.value).join("|")')
    check(miss.count("zwave_gone_9_0_37_0_0") == 2, f"missing device selects keep it and are marked ({miss})")
    opts = ctx.eval('["aeTrigs", "aeActs"].flatMap((id) => __find(document.getElementById(id), (e) => e.tagName === "OPTION")).map((o) => o.textContent).join("|")')
    check("⚠ a Z-Wave device the hub can't find (pick another)" in opts and "turn on" in opts, "the missing device and its action are named")
    ctx.eval('document.getElementById("aeCancel").click(); autoEditing = null')
    # the device dialog has its switch at the top
    ctx.eval(f'openEntity(findEntity("{sw}"), devices.find((d) => d.id === "zwave_{home}_2"))')
    n = ctx.eval('__find(document.getElementById("edCtl"), (e) => e.tagName === "INPUT" && e.getAttribute("type") === "checkbox").length')
    check(n == 1, f"the device dialog has its on/off switch ({n})")
    check(ctx.eval('document.getElementById("edKey").style.display') == "none", "no Change key for a Z-Wave device")
    ctx.eval('document.getElementById("entityDlg").classList.remove("show"); editing = null')
    posts()
    ctx.eval(f'openEntity(findEntity("{sw}"), Object.assign({{}}, devices.find((d) => d.id === "zwave_{home}_2"), {{id: "tuya_abc"}}));'
             'globalThis.prompt = () => " 0123456789abcdef "; document.getElementById("edKey").click()')
    settle()
    p = posts()
    check(ctx.eval('document.getElementById("edKey").style.display') == "" and any(x["path"] == "/api/tuya" and x["body"] == {"id": "tuya_abc", "key": "0123456789abcdef"} for x in p),
          f"Change key from a Tuya device's settings -> {p}")
    ctx.eval('document.getElementById("entityDlg").classList.remove("show"); editing = null')
    # notifications: no Clear all on an empty list
    ctx.eval('notes = Object.assign({}, notes, {notifications: []}); renderNotes()')
    check(ctx.eval('document.getElementById("notesClear").style.display') == "none", "no Clear all when there is nothing")
    # Nearby: a Tuya device has Add (to Add device, for its key), not Track
    ctx.eval('renderScan({running: false, phase: "done", wifi: [], bluetooth: [], errors: {}, hosts: [{ip: "192.168.1.75", mac: "2c:f4:32:00:00:01", kind: "Tuya / Smart Life device", protocol: "Wi-Fi", add: "tuya", tuya: {id: "x1"}}]})')
    bs = ctx.eval('__find(document.getElementById("scResults"), (e) => e.tagName === "BUTTON").map((b) => b.textContent + ":" + b.className).join("|")')
    check("Add:primary" in bs and "Track" not in bs, f"Nearby: Add on a Tuya row, no Track ({bs})")
    check(errors() == [], "no errors in round 5")

    # signal strength: a map and a list, weakest first, with what to try
    posts()
    ctx.eval('''(() => {
      const ns = __api["/api/nodes"];
      ns[0].radio = Object.assign({}, ns[0].radio, {rssi_avg_dbm: -98, rssi_dbm: -97, rssi_min_dbm: -99, rssi_max_dbm: -95,
                                                    noise_dbm: -101, route: {via: [ns[1].id], speed: "40k", attempts: 2}});
      ns[1].radio = Object.assign({}, ns[1].radio, {rssi_avg_dbm: -70, noise_dbm: -101, route: {via: [], speed: "100k", attempts: 1},
                                                    restored: true, rx_at: Math.floor(Date.now() / 1000) - 3 * 3600,
                                                    tx_at: Math.floor(Date.now() / 1000) - 3 * 3600});
      __api["/api/cams"] = {cameras: [{id: "cam_1", name: "Porch cam", online: true, signal: 48, channel: 4},
                                      {id: "cam_2", name: "Garage cam", online: true, signal_unsupported: true}]};
      __api["/api/kasa"] = {plugs: [{id: "kasa_1", name: "", alias: "Lamp", host: "h", online: true, rssi: -72}]};
      __api["/api/mesh"] = {running: true, lights: [{id: "mesh_1", name: "Bulb", online: true, rssi: -60}], found: []};
      window.__meshOff = {running: true, lights: [{id: "mesh_1", name: "Bulb", online: false}], found: []};
    })()''')
    ctx.eval('go("devices/signal")')
    settle()
    check(ctx.eval('document.getElementById("signalDlg").classList.contains("show")'), "Devices › Signal strength opens")
    rows = json.loads(ctx.eval('JSON.stringify(Array.from(document.getElementById("sigList").children).map((r) => r.textContent))'))
    weakname = ctx.eval('(() => { const n = __api["/api/nodes"][0]; const d = devices.find((x) => x.id === `zwave_1a2b3c4d_${n.id}`); return d ? d.name : n.name; })()')
    check(rows and weakname in rows[0] and "Weak" in rows[0] and "plugged-in Z-Wave device" in rows[0],
          f"the weakest first, with what to try ({rows[0][:120] if rows else rows})")
    check("reaches the hub through" in rows[0] and "2 dB to spare" in rows[0] and "40kbit/s" in rows[0], "route and noise margin shown")
    check(any("Lamp" in r and "Wi-Fi" in r and "OK" in r for r in rows), f"a Wi-Fi plug with its signal ({[r[:40] for r in rows]})")
    check(any("Bluetooth ·" in r and "Strong" in r for r in rows), "a Bluetooth bulb with its signal")
    check(any("This hub" in r for r in rows[-1:]), "the hub's own Wi-Fi last")
    links = json.loads(ctx.eval('JSON.stringify(__find(document.getElementById("sigMap"), (e) => e.tagName === "PATH" && (e.attrs.class || "").includes("link")).map((e) => e.attrs.class))'))
    check(len(links) == len(rows) - 1 and any("weak" in c for c in links), f"a line per device on the map, weak ones marked ({links})")
    none = ctx.eval('document.getElementById("sigNone").textContent')
    check("No reading yet:" in none and "doesn't report its signal" in none, f"devices without a reading are named, with why ({none[:160]})")
    check(any("48%" in r and "OK" in r and "its own report" in r for r in rows), "a camera's own signal, in percent")
    check(any("as of 3 h ago" in r for r in rows), "a reading from before the restart says how old")
    check(ctx.eval('Array.from(document.getElementById("sigList").children).some((r) => r.className.includes("old"))'), "an old reading is dimmed")
    ctx.eval('document.getElementById("sigList").children[0].click()')
    settle()
    check(ctx.eval('document.getElementById("entityDlg").classList.contains("show")'), "tapping a device opens its settings")
    ctx.eval('document.getElementById("edCancel").click()')
    ctx.eval('__api["/api/mesh"] = window.__meshOff; loadSignal()')
    settle()
    check("is it switched on?" in ctx.eval('document.getElementById("sigNone").textContent'), "a bulb that doesn't answer says so")
    # what the hub learns without asking: Z-Wave neighbours, the bulb's own broadcasts, Wi-Fi listening
    ctx.eval('''(() => {
      const now = Math.floor(Date.now() / 1000), ns = __api["/api/nodes"];
      ns[0].radio = Object.assign({}, ns[0].radio, {neighbours: [1, ns[1].id]});
      __api["/api/mesh"] = {running: true, found: [], lights: [{id: "mesh_1", name: "Bulb", online: false, rssi: -80, rssi_at: now - 3600,
                                                                 adv_rssi: -66, adv_at: now}]};
      __api["/api/cams"].cameras[1].mac = "AA:BB:CC:00:00:02";
      __api["/api/wifi/heard"] = {channel: 6, windows: 3, last_window: now, devices: [
        {mac: "aa:bb:cc:00:00:02", rssi: -77, min: -80, max: -75, frames: 4, at: now},
        {mac: "aa:bb:cc:00:00:09", ip: "192.168.1.75", rssi: -84, min: -84, max: -84, frames: 1, at: now}]};
      __api["/api/tuya"] = {devices: [], heard: [{dev_id: "abc", ip: "192.168.1.75", product: "p", version: "3.3", heard_s: 4}]};
      loadSignal();
    })()''')
    settle()
    rows = json.loads(ctx.eval('JSON.stringify(Array.from(document.getElementById("sigList").children).map((r) => r.textContent))'))
    check(any(weakname in r and "hears the hub, " in r for r in rows), f"a Z-Wave device's neighbours ({[r[:90] for r in rows][:2]})")
    check(any("bulb" in r.lower() and "from its own broadcasts" in r and "-66" in r for r in rows), f"the bulb's own broadcasts, newer than its last reply ({[r for r in rows if "Bulb" in r or "bulb" in r]})")
    check(any("Garage cam" in r and "heard by the hub, not the router" in r and "-80 to -75 dBm" in r for r in rows),
          "a camera that doesn't report its signal, as the hub hears it")
    check(any("Tuya (.75)" in r and "not added to the hub" in r and "192.168.1.75" in r and "Weak" in r for r in rows), "a Tuya device not added yet, heard")
    check("Garage cam" not in ctx.eval('document.getElementById("sigNone").textContent'), "a heard device isn't in the no-reading list")
    check(posts() == [], "the signal page changes nothing")
    check(errors() == [], "no errors on the signal page")

    # the weather next to the logo
    check(ctx.eval('wxData = null; renderWeather(); document.getElementById("wx").hidden'), "no weather shown by a hub without it")
    ctx.eval('__api["/api/weather"] = {configured: false, unit: "F"}; loadWeather()')
    settle()
    check(not ctx.eval('document.getElementById("wx").hidden') and "Set location" in ctx.eval('document.getElementById("wxPlace").textContent'),
          "no location yet: the header offers to set it")
    ctx.eval("""(() => { __api["/api/weather"] = {configured: true, place: "Springfield", unit: "F", at: Math.floor(Date.now() / 1000) - 120,
      temp: 41.6, feels: 37.2, humidity: 80, wind: 9.4, code: 61, text: "Light rain", icon: "🌧️", day: true, tz: "America/Chicago",
      days: [{date: "2026-12-14", code: 61, text: "Light rain", icon: "🌧️", hi: 45.1, lo: 33, rain: 70},
             {date: "2026-12-15", code: 3, text: "Overcast", icon: "☁️", hi: 40, lo: 30.4, rain: 10},
             {date: "2026-12-17", code: 0, text: "Clear sky", icon: "☀️", hi: 38, lo: 25}]}; loadWeather(); })()""")
    settle()
    btn = ctx.eval('["wxIcon", "wxTemp", "wxPlace"].map((i) => document.getElementById(i).textContent).join(" ")')
    check("42°" in btn and "Springfield" in btn and "🌧️" in btn, f"icon, temperature and place by the logo ({btn!r})")
    ctx.eval('document.getElementById("wxBtn").click()')
    pop = ctx.eval('document.getElementById("wxPop").textContent')
    check(ctx.eval('document.getElementById("wxPop").classList.contains("show")'), "tapping it shows the forecast")
    check(all(w in pop for w in ("42°F", "Light rain", "Feels like 37°", "humidity 80%", "wind 9 mph", "Today", "Tomorrow", "Thu", "45°", "💧70%", "2 min ago")),
          f"now and three days ({pop!r})")
    ctx.eval('document.getElementById("wxBtn").click()')
    check(not ctx.eval('document.getElementById("wxPop").classList.contains("show")'), "tapping again closes it")
    ctx.eval('__api["/api/weather"].error = "no answer from the weather service"; loadWeather()')
    settle()
    check("Couldn't update: no answer" in ctx.eval('document.getElementById("wxPop").textContent'), "a failed update says so")
    # Settings: find a place, pick it, the location and unit are saved
    ctx.eval("""__api["/api/weather/places?q=Paris"] = [{name: "Paris", region: "Île-de-France", country: "France", country_code: "FR",
      lat: 48.8534, lon: 2.3488, tz: "Europe/Paris"}, {name: "Paris", region: "Texas", country: "United States", country_code: "US",
      lat: 33.6609, lon: -95.5555, tz: "America/Chicago"}]; openSettings("General")""")
    settle()
    check(ctx.eval('document.getElementById("locName").value') == "Springfield", "the shown name is filled in")
    ctx.eval('document.getElementById("locFind").value = "Paris"; document.getElementById("btnLocFind").click()')
    settle()
    found = ctx.eval('document.getElementById("locFound").textContent')
    check("Texas" in found and "France" in found, f"places found, with region and country ({found!r})")
    posts()
    ctx.eval('document.getElementById("locFound").children[1].click()')
    settle()
    p = posts()
    check(p and p[0]["path"] == "/api/weather" and p[0]["body"] == {"lat": 33.6609, "lon": -95.5555, "place": "Paris", "unit": "F"},
          f"picking a place saves it, in °F in the US {p}")
    ctx.eval('document.getElementById("locFind").value = "x"; document.getElementById("btnLocFind").click()')
    settle()
    check(posts() == [], "a 1-letter search isn't sent")
    ctx.eval('document.getElementById("btnLocClear").click()')
    settle()
    p = posts()
    check([x["path"] for x in p] == ["/api/system/time", "/api/weather"] and p[1]["body"] == {"place": ""}, f"forget clears the name too {p}")
    check(errors() == [], "no errors with the weather")

    # energy: nothing yet -> an empty state and wattage inputs; then sources, a bar chart, costs; saving sends watts and price
    ctx.eval('__api["/api/hub/energy?days=31"] = {sources: [], days: [], currency: "$", watts: {}, clock: true}; document.getElementById("btnEnergy").click()')
    settle()
    check(ctx.eval('document.getElementById("energyDlg").classList.contains("show")'), "energy page opens")
    en = ctx.eval('document.getElementById("enChart").textContent')
    check("Nothing counted yet" in en, f"energy empty state ({en[:160]!r})")
    ins = json.loads(ctx.eval('JSON.stringify(document.getElementById("enWatts").querySelectorAll("input").map((i) => i.getAttribute("data-entity")))'))
    check(sw in ins and not any(i.startswith("group_") for i in ins), f"wattage asked for switches and lights ({ins})")
    day = 86400
    t0 = int(ctx.eval("Math.floor(new Date().setHours(0, 0, 0, 0) / 1000)"))
    ctx.eval(f'__api["/api/hub/energy?days=31"] = {json.dumps({"sources": [{"entity_id": sw, "kind": "estimate", "now_w": 60, "today": 0.3, "yesterday": 1.2, "days": [[t0 - day, 1.2], [t0, 0.3]]}], "days": [[t0 - day, 1.2], [t0, 0.3]], "price": 0.2, "currency": "$", "watts": {sw: 60}, "clock": True})};'
             'document.getElementById("btnEnergy").click()')
    settle()
    summ = ctx.eval('document.getElementById("enSummary").textContent')
    check("60 W" in summ and "1.20 kWh" in summ and "$0.24" in summ and "1.50 kWh" in summ and "$0.30" in summ, f"energy summary ({summ!r})")
    bars = ctx.eval('__find(document.getElementById("enChart"), (e) => (e.attrs.class || "").startsWith("bar")).length')
    check(bars == 2, f"a bar a day ({bars})")
    tab = ctx.eval('document.getElementById("enTable").textContent')
    check("estimated: 60 W while on" in tab, f"per-source table ({tab[:200]!r})")
    check(ctx.eval('document.getElementById("enPrice").value') == "0.2", "price shown")
    posts()
    ctx.eval(f'document.getElementById("enPrice").value = "0,25"; document.getElementById("enWatts").querySelectorAll("input").find((i) => i.getAttribute("data-entity") === {json.dumps(sw)}).value = "9"; document.getElementById("enSave").click()')
    settle()
    p = posts()
    check(p and p[0]["path"] == "/api/hub/energy" and p[0]["body"]["price"] == 0.25 and p[0]["body"]["watts"][sw] == 9 and p[0]["body"]["currency"] == "$",
          f"energy saved {p[:1]}")
    ctx.eval('document.getElementById("enPrice").value = "cheap"; document.getElementById("enSave").click()')
    settle()
    check(posts() == [], "a bad price isn't sent")
    ctx.eval('document.getElementById("enWatts").replaceChildren(); render()')
    check(ctx.eval('document.getElementById("enWatts").children.length') == len(ins), "wattage inputs filled in once the devices come")
    check(errors() == [], "no errors on the energy page")

    # a sensor's 30 days come from the statistics, with a low-high band
    ctx.eval('document.getElementById("energyDlg").classList.remove("show")')
    pts = [[t0 - day * k + 3600 * h, 20 + h % 5, 18 + h % 5, 23 + h % 5] for k in range(3, 0, -1) for h in range(0, 24, 6)]
    ctx.eval(f'__api["/api/hub/statistics"] = {json.dumps({"entity_id": num, "period": "hour", "points": pts})};'
             'const __rf2 = fetch; fetch = async (p, o) => __rf2(p.startsWith("/api/hub/statistics/") ? "/api/hub/statistics" : p, o);')
    ctx.eval(f'(() => {{ const e = findEntity({json.dumps(num)}); openEntity(e, devices.find((d) => d.entities.includes(e))); }})()')
    settle()
    ctx.eval('document.getElementById("edR30").click()')
    settle()
    band = ctx.eval('__find(document.getElementById("edHist"), (e) => e.attrs.class === "band").length')
    line = ctx.eval('__find(document.getElementById("edHist"), (e) => e.attrs.class === "line").length')
    check(band == 1 and line == 1, f"30-day chart: a band and a line ({band}, {line})")
    check(errors() == [], "no errors in the 30-day chart")
    sys.exit(1 if failures else 0)


if __name__ == "__main__":
    main()
