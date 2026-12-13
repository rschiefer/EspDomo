"""Run main/web/index.html's script in V8 (py_mini_racer) against real API responses.

    python run_ui.py build/api.json ../../main/web/index.html

A tiny DOM stub stands in for the browser. fetch() answers GETs from the dump and
records POSTs. Prints the rendered device cards, then checks that the main controls
send the right requests. Exit code 1 on any failed check.
"""
import json
import re
import sys

from py_mini_racer import MiniRacer

DOM = r"""
var __posts = [], __allPosts = [], __timers = [], __errors = [];
class Node_ {
  constructor(tag) {
    this.tagName = tag.toUpperCase(); this.children = []; this.attrs = {}; this.listeners = {};
    this.style = {}; this._text = ""; this.value = ""; this.checked = false; this.disabled = false;
    this.selected = false; this.files = []; this.parentNode = null; this._cls = new Set();
    const self = this;
    this.classList = {
      add: (...c) => c.forEach((x) => self._cls.add(x)),
      remove: (...c) => c.forEach((x) => self._cls.delete(x)),
      contains: (c) => self._cls.has(c),
      toggle: (c, on) => { const v = on === undefined ? !self._cls.has(c) : on; v ? self._cls.add(c) : self._cls.delete(c); return v; },
    };
  }
  get className() { return [...this._cls].join(" "); }
  set className(v) { this._cls = new Set(String(v).split(/\s+/).filter(Boolean)); }
  get id() { return this.attrs.id || ""; }
  append(...cs) {
    for (const c of cs) {
      if (c === null || c === undefined) __errors.push("append(" + c + ") would insert the text '" + c + "'");
      const n = c instanceof Node_ ? c : Object.assign(new Node_("#text"), { _text: String(c) });
      n.parentNode = this; this.children.push(n);
      if (n.tagName === "OPTION" && n.selected) this.value = n.attrs.value;
    }
  }
  appendChild(c) { this.append(c); return c; }
  get childNodes() { return this.children; }
  get firstChild() { return this.children[0] || null; }
  removeChild(c) { this.children = this.children.filter((x) => x !== c); return c; }
  replaceChildren(...cs) { for (const c of this.children) c.parentNode = null; this.children = []; this._text = ""; this.append(...cs); }
  get isConnected() { let x = this; while (x.parentNode) x = x.parentNode; return !!(x.attrs.id && __ids[x.attrs.id] === x); }
  remove() { if (this.parentNode) this.parentNode.children = this.parentNode.children.filter((x) => x !== this); }
  get textContent() { return this._text + this.children.map((c) => c.textContent).join(""); }
  set textContent(v) { this.children = []; this._text = String(v); }
  get innerHTML() { return this.textContent; }
  set innerHTML(v) { this.textContent = String(v).replace(/<[^>]*>/g, ""); }
  setAttribute(k, v) {
    this.attrs[k] = v;
    if (k === "value") this.value = v;
    if (k === "class") this.className = v;
    if (k === "checked" || k === "selected" || k === "disabled") this[k] = true;
  }
  getAttribute(k) { return this.attrs[k] === undefined ? null : this.attrs[k]; }
  removeAttribute(k) { delete this.attrs[k]; }
  addEventListener(t, f) { (this.listeners[t] = this.listeners[t] || []).push(f); }
  fire(t, extra) {
    const ev = Object.assign({ type: t, target: this, preventDefault() {}, stopPropagation() {} }, extra || {});
    for (const f of this.listeners[t] || []) { try { const r = f(ev); if (r && r.catch) r.catch((e) => __errors.push(String(e))); } catch (e) { __errors.push(t + ": " + e + "\n" + e.stack); } }
  }
  click() { this.fire("click"); }
  contains(x) { while (x) { if (x === this) return true; x = x.parentNode; } return false; }
  focus() { document.activeElement = this; } blur() { document.activeElement = null; }
  querySelectorAll(sel) {  // tag selectors only
    const out = [], t = String(sel).toUpperCase();
    const walk = (n) => { for (const c of n.children) { if (c.tagName === t) out.push(c); walk(c); } };
    walk(this); return out;
  }
  querySelector(sel) { return this.querySelectorAll(sel)[0] || null; }
  closest() { return null; }
}
var Node = Node_;
var __ids = {};
var document = {
  activeElement: null,
  getElementById(id) { if (!__ids[id]) { __ids[id] = new Node_("div"); __ids[id].attrs.id = id; } return __ids[id]; },
  createElement: (t) => new Node_(t),
  createElementNS: (ns, t) => new Node_(t),
  createTextNode: (t) => Object.assign(new Node_("#text"), { _text: String(t) }),
  querySelectorAll: () => [], querySelector: () => null, addEventListener() {},
  body: new Node_("body"),
};
var window = globalThis; var location = { reload() {}, href: "/" };
var confirm = () => true, alert = () => {}, prompt = () => "";
var console = { log: (...a) => __errors.push("log: " + a.join(" ")), error: (...a) => __errors.push("console.error: " + a.join(" ")), warn() {} };
var setTimeout = (f, ms) => { __timers.push(f); return __timers.length; };
var clearTimeout = (id) => { if (id) __timers[id - 1] = null; };
var setInterval = () => 0, clearInterval = () => {};
function __runTimers() { const t = __timers; __timers = []; t.forEach((f) => f && f()); }
var __api = __API__;
const __postReplies = {};
async function fetch(path, opts) {
  opts = opts || {};
  const method = opts.method || "GET";
  if (method !== "GET") { __posts.push({ method, path, body: typeof opts.body === "string" ? JSON.parse(opts.body) : opts.body ? "<binary>" : null,
                                         ctype: (opts.headers || {})["Content-Type"] || null }); __allPosts.push(__posts[__posts.length - 1]); }
  let body;
  if (method === "GET") {
    if (path.startsWith("/api/events")) body = path.endsWith("since=0") ? __api["/api/events?since=0"] : { events: [], next: __api["/api/events?since=0"].next };
    else body = __api[path];
  } else body = __postReplies[path] || { result: "ok" };
  const st = body && body.__status; /* a reply with __status: an HTTP error */
  const ok = body !== undefined && !st;
  return { ok, status: st || (ok ? 200 : 404), json: async () => body, text: async () => JSON.stringify(body),
           blob: async () => ({ size: JSON.stringify(body).length }),
           headers: { get: (k) => (__headers[path] || {})[k.toLowerCase()] || null } };
}
var __headers = {}, __downloads = [];
var URL = { createObjectURL: () => "blob:fake", revokeObjectURL() {} };
function __dump(el, depth) {
  depth = depth || 0;
  const pad = "  ".repeat(depth);
  if (el.tagName === "#TEXT") return el._text.trim() ? pad + JSON.stringify(el._text) + "\n" : "";
  let s = pad + el.tagName.toLowerCase();
  if (el.className) s += "." + el.className.replace(/ /g, ".");
  for (const k of ["type", "min", "max", "title"]) if (el.attrs[k] !== undefined) s += ` ${k}=${el.attrs[k]}`;
  if (["INPUT", "SELECT"].includes(el.tagName)) s += ` value=${JSON.stringify(el.attrs.type === "checkbox" ? el.checked : el.value)}`;
  if (el._text) s += " " + JSON.stringify(el._text);
  s += "\n";
  for (const c of el.children) s += __dump(c, depth + 1);
  return s;
}
function __find(root, pred, out) {
  out = out || [];
  if (pred(root)) out.push(root);
  for (const c of root.children) __find(c, pred, out);
  return out;
}
"""


def main():
    api = json.load(open(sys.argv[1]))
    # platform endpoint (main/backup.c), not part of the core API dump
    home = api["/api/status"]["controller"]["home_id"]
    api["/api/backups"] = {"available": True, "used_kb": 80, "total_kb": 9000, "backups": [
        {"name": f"nvm-{home}-2.bin", "home_id": home, "seq": 2, "size": 40960, "time": 1765500000},
        {"name": "nvm-00c0ffee-1.bin", "home_id": "00c0ffee", "seq": 1, "size": 40960, "time": 0}]}
    html = open(sys.argv[2]).read()
    script = re.search(r"<script>(.*)</script>", html, re.S).group(1)
    ids = set(re.findall(r'id="([\w-]+)"', html))
    ctx = MiniRacer()
    ctx.eval(DOM.replace("__API__", json.dumps(api)))
    ctx.eval(script)
    ctx.eval("0")  # let fetch promises settle
    for _ in range(3):
        ctx.eval("0")
    failures = []

    def check(cond, msg):
        print(("ok   " if cond else "FAIL ") + msg)
        if not cond:
            failures.append(msg)

    def errors():
        e = json.loads(ctx.eval("JSON.stringify(__errors.splice(0))"))
        return [x for x in e if not x.startswith("log:")]

    used = set(json.loads(ctx.eval("JSON.stringify(Object.keys(__ids))")))
    check(used <= ids, f"all element ids used by the script exist in the HTML {sorted(used - ids)}")
    check(re.search(r'id="webPass"[^>]*maxlength="63"', html) is not None, "web password limited to 63 characters")
    print(ctx.eval('__dump(document.getElementById("nodes"))'))
    check(errors() == [], "no errors while loading")
    ncards = ctx.eval('__find(document.getElementById("nodes"), (e) => e.className === "card").length')
    check(ncards == len(api["/api/nodes"]), f"one card per node ({ncards})")
    rooms = ctx.eval('__find(document.getElementById("nodes"), (e) => e.className === "room").map((e) => e.textContent).join("|")')
    check(rooms == "Living room|Other", f"cards grouped by room ({rooms})")
    low = ctx.eval("""(() => { const n = nodes.find((x) => x.id === 3); const b = n.values.find((v) => v.cc === 0x80);
      const was = b.value; b.value = 10; renderNodes();
      const t = document.getElementById("nodes").textContent; b.value = was; renderNodes(); return t.includes("battery low (10%)"); })()""")
    check(low, "low battery badge")

    def posts():
        return json.loads(ctx.eval("JSON.stringify(__posts.splice(0))"))

    def card(title):
        return f'__find(document.getElementById("nodes"), (e) => e.className === "card" && e.textContent.includes({json.dumps(title)}))[0]'

    # switch toggle
    ctx.eval(f'(() => {{ const i = __find({card("Lamp")}, (e) => e.attrs.type === "checkbox")[0]; i.checked = false; i.fire("change"); }})()')
    ctx.eval("0")
    p = posts()
    check(p and p[0]["path"] == "/api/nodes/2/set" and p[0]["body"] == {"ep": 0, "cc": 37, "value": 0}, f"switch off -> {p}")

    # dimmer slider
    ctx.eval(f'(() => {{ const r = __find({card("#4")}, (e) => e.attrs.type === "range")[0]; r.value = "30"; r.fire("input"); r.fire("change"); }})()')
    p = posts()
    check(p and p[0]["body"] == {"ep": 0, "cc": 38, "value": 30}, f"dimmer 30% -> {p}")
    # dragged back to where it started: "change" never fires; the cards must not freeze
    r = json.loads(ctx.eval(f"""(() => {{
      const r = __find({card("#4")}, (e) => e.attrs.type === "range")[0];
      r.fire("input"); const held = busySlider !== null;
      renderNodes(); const kept = __find({card("#4")}, (e) => e.attrs.type === "range")[0] === r;
      r.fire("pointerup"); const freed = busySlider === null;
      renderNodes(); const fresh = __find({card("#4")}, (e) => e.attrs.type === "range")[0] !== r;
      return JSON.stringify([held, kept, freed, fresh]); }})()"""))
    check(r == [True, True, True, True] and posts() == [], f"slider released without change re-renders the cards {r}")

    # thermostat: setpoint +, mode select
    ctx.eval(f'(() => {{ const b = __find({card("#7")}, (e) => e.tagName === "BUTTON" && e.textContent === "+"); b[0].click(); b[0].click(); }})()')
    ctx.eval("__runTimers()")
    p = posts()
    check(p and p[0]["body"] == {"ep": 0, "cc": 67, "prop": 1, "value": 690}, f"heating setpoint 68.0 + 1.0 -> {p}")
    ctx.eval(f'(() => {{ const s = __find({card("#7")}, (e) => e.tagName === "SELECT")[0]; s.value = "2"; s.fire("change"); }})()')
    p = posts()
    check(p and p[0]["body"] == {"ep": 0, "cc": 64, "value": 2}, f"thermostat mode cool -> {p}")

    # color bulb
    ctx.eval(f'(() => {{ const c = __find({card("#8")}, (e) => e.attrs.type === "color")[0]; c.value = "#ff8000"; c.fire("change"); }})()')
    p = posts()
    check(p and p[0]["body"] == {"ep": 0, "cc": 51, "prop": 255, "value": 0xFF8000}, f"bulb color -> {p}")

    # power strip endpoint 2 switch
    ctx.eval(f'(() => {{ const i = __find({card("#5")}, (e) => e.attrs.type === "checkbox"); i[1].checked = true; i[1].fire("change"); }})()')
    p = posts()
    check(p and p[0]["body"] == {"ep": 2, "cc": 37, "value": 1}, f"strip outlet 2 on -> {p}")

    # inclusion button
    ctx.eval('document.getElementById("btnInclude").click()')
    ctx.eval("0")
    p = posts()
    check(p and p[0]["path"] == "/api/inclusion/start", f"add device -> {p}")

    # inclusion banner states (the device answers /api/status with these)
    def incl_state(state, result="", refresh=True):
        ctx.eval(f'__api["/api/status"].controller.inclusion = {json.dumps(state)};'
                 f'__api["/api/status"].controller.inclusion_result = {json.dumps(result)};' + ("refreshStatus()" if refresh else ""))
        for _ in range(3):
            ctx.eval("0")

    def banner():
        return json.loads(ctx.eval('''JSON.stringify({ show: document.getElementById("banner").classList.contains("show"),
          title: document.getElementById("bannerTitle").textContent, text: document.getElementById("bannerText").textContent,
          stop: document.getElementById("bannerStop").style.display !== "none" ? document.getElementById("bannerStop").textContent : null,
          exclude: document.getElementById("bannerExclude").style.display !== "none",
          retry: document.getElementById("bannerRetry").style.display !== "none" })'''))

    incl_state("including")
    b = banner()
    check(b["show"] and b["stop"] == "Stop" and not b["exclude"], f"including banner with Stop {b}")
    incl_state("adding")
    b = banner()
    check(b["show"] and b["stop"] is None and "adding" in b["title"], f"no Stop while a device is being added {b}")
    incl_state("stopping")
    b = banner()
    check(b["show"] and b["stop"] is None, f"no Stop while stopping {b}")
    incl_state("adding")
    incl_state("idle", "added")
    check(not banner()["show"], "banner gone after a device was added")
    incl_state("including", refresh=False)  # what the device reports once the POST is done
    ctx.eval('document.getElementById("btnInclude").click()')
    ctx.eval("0")
    posts()
    incl_state("idle", "timeout")
    b = banner()
    check(b["show"] and b["title"] == "No device answered" and "Remove device first" in b["text"] and b["exclude"] and b["retry"]
          and b["stop"] == "Dismiss", f"timeout hint {b}")
    incl_state("excluding", refresh=False)
    ctx.eval('document.getElementById("bannerExclude").click()')
    ctx.eval("0")
    p = posts()
    check(p and p[0]["path"] == "/api/exclusion/start", f"remove device first -> {p}")
    incl_state("idle", "removed")
    b = banner()
    check(b["show"] and b["retry"] and "add it again" in b["title"], f"removed: try again {b}")
    incl_state("idle", "not_primary", refresh=False)  # the stick refused at once
    ctx.eval('document.getElementById("bannerRetry").click()')
    for _ in range(3):
        ctx.eval("0")
    p = posts()
    check(p and p[0]["path"] == "/api/inclusion/start", f"try again -> {p}")
    b = banner()
    check(b["show"] and "can't add" in b["title"] and not b["retry"], f"not primary hint {b}")
    ctx.eval('document.getElementById("bannerStop").click()')
    ctx.eval("0")
    check(not banner()["show"] and posts() == [], "dismiss hides the hint without a request")
    incl_state("excluding", refresh=False)
    ctx.eval('document.getElementById("btnExclude").click()')
    ctx.eval("0")
    posts()
    incl_state("idle", "removed")
    check(not banner()["show"], "plain exclusion ends quietly")
    # an exclusion nobody answered, or that failed, says so (also after "Remove device first")
    incl_state("excluding", refresh=False)
    ctx.eval('document.getElementById("btnExclude").click()')
    ctx.eval("0")
    posts()
    incl_state("excluding")
    incl_state("idle", "timeout")
    b = banner()
    check(b["show"] and "remove request" in b["title"] and b["retry"] and not b["exclude"] and b["stop"] == "Dismiss",
          f"exclusion timeout hint {b}")
    incl_state("excluding", refresh=False)
    ctx.eval('document.getElementById("bannerRetry").click()')
    ctx.eval("0")
    p = posts()
    check(p and p[0]["path"] == "/api/exclusion/start", f"exclusion try again removes again -> {p}")
    incl_state("excluding")
    incl_state("idle", "failed")
    b = banner()
    check(b["show"] and "Removing the device failed" in b["title"] and b["retry"], f"exclusion failed hint {b}")
    ctx.eval('document.getElementById("bannerStop").click()')
    ctx.eval("0")
    check(not banner()["show"], "exclusion hint dismissed")
    incl_state("excluding", refresh=False)
    ctx.eval('document.getElementById("btnExclude").click()')
    ctx.eval("0")
    posts()
    incl_state("idle", "stopped")
    check(not banner()["show"], "stopped exclusion ends quietly")
    # add timeout -> Remove device first -> no answer -> retry removal -> removed: back to adding
    incl_state("including")
    incl_state("idle", "timeout")
    check("Wi-Fi" in banner()["text"], "add timeout hint says only Z-Wave devices answer")
    incl_state("excluding", refresh=False)
    ctx.eval('document.getElementById("bannerExclude").click()')
    ctx.eval("0")
    posts()
    incl_state("excluding")
    incl_state("idle", "timeout")
    check("remove request" in banner()["title"], "remove-first timeout hint")
    incl_state("excluding", refresh=False)
    ctx.eval('document.getElementById("bannerRetry").click()')
    ctx.eval("0")
    posts()
    incl_state("excluding")
    incl_state("idle", "removed")
    b = banner()
    check(b["show"] and "add it again" in b["title"], f"retried remove-first leads back to adding {b}")
    ctx.eval('document.getElementById("bannerStop").click()')
    ctx.eval("0")
    # the countdown is the controller's, and Add/Remove wait while a mode runs
    ctx.eval('__api["/api/status"].controller.inclusion_left_s = 42')
    incl_state("including")
    check("42s left" in banner()["text"], f"countdown from the controller {banner()}")
    check("Only Z-Wave devices" in banner()["text"] and "Wi-Fi" in banner()["text"],
          f"including banner says only Z-Wave devices can be added (also seen by those who press Stop) {banner()}")
    check(ctx.eval('document.getElementById("btnInclude").disabled') is True
          and ctx.eval('document.getElementById("btnExclude").disabled') is True, "add/remove disabled while including")
    ctx.eval('renderStatus()')
    check("42s left" in banner()["text"], "a re-render without new status keeps the countdown")
    ctx.eval('__api["/api/status"].controller.inclusion_left_s = 55')
    incl_state("including")
    check("55s left" in banner()["text"], f"countdown follows a moved deadline {banner()}")
    ctx.eval('delete __api["/api/status"].controller.inclusion_left_s')
    incl_state("idle", "stopped")
    check(ctx.eval('document.getElementById("btnInclude").disabled') is False, "add enabled again")
    check(errors() == [], "no errors in inclusion banner")

    # a writable Basic value keeps one kind of control whatever its level
    for title, nid, kind in (("#4", 4, "range"), ("Lamp", 2, "checkbox")):
        kinds = json.loads(ctx.eval(f"""(() => {{
          const n = nodes.find((x) => x.id === {nid}); const was = n.values;
          const out = [];
          for (const level of [0, 99]) {{
            n.values = was.filter((v) => v.cc !== 0x25 && v.cc !== 0x26)
              .concat([{{ ep: 0, cc: 0x20, prop: 0, prop2: 0, value: level, label: "Level", unit: "", display: String(level), writable: true }}]);
            renderNodes();
            out.push(__find({card(title)}, (e) => e.tagName === "INPUT").map((e) => e.attrs.type).join(","));
          }}
          n.values = was; renderNodes(); return JSON.stringify(out); }})()"""))
        check(kinds[0] == kinds[1] == kind, f"Basic on node {nid} at 0 and 99 % renders as {kind} {kinds}")
    check(errors() == [], "no errors rendering Basic values")

    # event log: events are shown at their own time, from the controller's uptime
    r = json.loads(ctx.eval("""(() => {
      const up = status.system.uptime_s;
      appendEvents([{ seq: 9999, t: up - 600, type: "info", node: 0, text: "ten minutes ago" }]);
      const log = document.getElementById("log"); const row = log.children[log.children.length - 1];
      const ms = Date.now() - eventTime({ t: up - 600 });
      return JSON.stringify([row.textContent, new Date(Date.now() - ms).toLocaleTimeString(), ms]); })()"""))
    check(590000 <= r[2] <= 610000 and r[0].startswith(r[1]) and "ten minutes ago" in r[0],
          f"an event 600 s old is stamped about 10 min ago {r}")

    # node details dialog
    ctx.eval("openNode(5)")
    for _ in range(3):
        ctx.eval("0")
    detail = ctx.eval('__dump(document.getElementById("nodeDialog"))')
    print(detail)
    check("Outlet" in detail or "Switch" in detail, "details dialog rendered")
    check(errors() == [], "no errors in details dialog")
    check("Associations" in detail and "Controller" in detail and "Node 4" in detail, "associations listed")
    ctx.eval("""(() => {
      const d = document.getElementById("nodeDialog");
      const sel = __find(d, (e) => e.tagName === "SELECT" && e.children.length === 3 && e.children[0].textContent.startsWith("Group 1"))[0];
      sel.value = "2";
      const tgt = __find(d, (e) => e.tagName === "SELECT" && e.children.length && e.children[0].textContent === "Controller")[0];
      tgt.value = "4";
      const ep = __find(d, (e) => e.tagName === "INPUT" && e.attrs.title === "endpoint (0 = whole device)")[0];
      ep.value = "1";
      __find(d, (e) => e.tagName === "BUTTON" && e.textContent === "Add")[0].click();
    })()""")
    ctx.eval("0")
    p = posts()
    check(p and p[0]["path"] == "/api/nodes/5/associations/add" and p[0]["body"] == {"group": 2, "node": 4, "ep": 1},
          f"association add -> {p}")
    ctx.eval("""__find(document.getElementById("nodeDialog"), (e) => e.tagName === "A" && e.attrs.title === "Remove")[1].click()""")
    ctx.eval("0")
    p = posts()
    check(p and p[0]["path"] == "/api/nodes/5/associations/remove" and p[0]["body"] == {"group": 3, "node": 4, "ep": 0, "mc": False},
          f"association remove -> {p}")
    ctx.eval("openNode(2)")
    for _ in range(3):
        ctx.eval("0")
    check("Read associations" in ctx.eval('__dump(document.getElementById("nodeDialog"))'), "associations not read yet")
    check(errors() == [], "no errors in associations")
    ctx.eval("""(() => {
      const d = document.getElementById("nodeDialog");
      __find(d, (e) => e.tagName === "INPUT" && e.attrs.placeholder === "param #")[0].value = "12";
      __find(d, (e) => e.tagName === "BUTTON" && e.textContent === "Get")[0].click();
    })()""")
    ctx.eval("0")
    p = posts()
    check(p and p[0]["path"] == "/api/nodes/2/raw" and p[0]["body"] == {"data": "70050c", "ep": 0}, f"config get -> {p}")
    # the clicked Get button keeps the focus: the report it asked for must still show up under Values,
    # and the parameter number stays filled in; a focused text field does hold the re-render off
    ctx.eval("""(() => {
      const d = document.getElementById("nodeDialog");
      document.activeElement = __find(d, (e) => e.tagName === "BUTTON" && e.textContent === "Get")[0];
      __api["/api/nodes/2"].values.push({ ep: 0, cc: 112, prop: 12, prop2: 0, label: "Parameter 12", value: 5, display: "5",
                                          cc_name: "Configuration", age_s: 1 });
      loadNodeDetail();
    })()""")
    for _ in range(3):
        ctx.eval("0")
    d = ctx.eval('document.getElementById("nodeDialog").textContent')
    pnum = ctx.eval('__find(document.getElementById("nodeDialog"), (e) => e.tagName === "INPUT" && e.attrs.placeholder === "param #")[0].value')
    check("Parameter 12" in d and str(pnum) == "12", f"details refresh after clicking a button keeps the param # ({pnum})")
    ctx.eval("""(() => {
      const d = document.getElementById("nodeDialog");
      document.activeElement = __find(d, (e) => e.tagName === "INPUT" && e.attrs.placeholder === "value")[0];
      __api["/api/nodes/2"].values.push({ ep: 0, cc: 112, prop: 13, prop2: 0, label: "Parameter 13", value: 1, display: "1",
                                          cc_name: "Configuration", age_s: 1 });
      loadNodeDetail();
    })()""")
    for _ in range(3):
        ctx.eval("0")
    check("Parameter 13" not in ctx.eval('document.getElementById("nodeDialog").textContent'), "no re-render while typing")
    ctx.eval('document.activeElement = null; __api["/api/nodes/2"].values.splice(-2)')
    # a failed refresh that isn't "no such node" keeps the dialog open
    ctx.eval('window.__saved = __api["/api/nodes/2"]; __api["/api/nodes/2"] = undefined; loadNodeDetail()')
    for _ in range(3):
        ctx.eval("0")
    check(ctx.eval('openNodeId') is None, "removed node closes the dialog")
    ctx.eval('__api["/api/nodes/2"] = __saved; openNode(2)')
    for _ in range(3):
        ctx.eval("0")
    check(errors() == [], "no errors in details refresh")

    # automations: list from the API, then create one in the editor
    rules_text = ctx.eval('document.getElementById("rules").textContent')
    print("rules:", rules_text)
    check("When Lamp · Switch is 1" in rules_text and "set Node 4 · Dimmer to 50 (only 20:00–06:00)" in rules_text, "rule list text")
    check("Morning: At 07:30 weekdays → set Node 4 · Dimmer to 30, Lamp · Switch to 1" in rules_text and "1 (only" not in rules_text, "no window text without window")
    ctx.eval('document.getElementById("btnAddRule").click()')
    check(ctx.eval('document.getElementById("ruleModal").classList.contains("show")'), "rule editor opens")
    ctx.eval("""(() => {
      const $ = (i) => document.getElementById(i);
      $("rtNode").value = "3"; $("rtNode").fire("change");
      const opt = __find($("rtValue"), (e) => e.tagName === "OPTION" && e.textContent === "Temperature")[0];
      $("rtValue").value = opt.attrs.value; $("rtValue").fire("change");
      $("rtOp").value = "gt"; $("rtThreshold").value = "25.5"; $("rtFor").value = "60";
      $("raNode").value = "7"; $("raNode").fire("change");
      const sp = __find($("raValue"), (e) => e.tagName === "OPTION" && e.textContent === "Heating setpoint")[0];
      $("raValue").value = sp.attrs.value; $("raValue").fire("change");
      $("raTo").value = "65"; $("ruleName").value = "Cool down";
      $("btnSaveRule").click();
    })()""")
    for _ in range(3):
        ctx.eval("0")
    p = posts()
    want = {"name": "Cool down", "enabled": True,
            "trigger": {"node": 3, "ep": 0, "cc": 49, "prop": 1, "prop2": 0, "op": "gt", "value": 25.5, "for_s": 60},
            "action": {"node": 7, "ep": 0, "cc": 67, "prop": 1, "value": 650}}
    check(p and p[0]["path"] == "/api/rules" and p[0]["body"] == want, f"new rule -> {p}")
    check(ctx.eval('document.getElementById("raHint").textContent') == "°F", "setpoint unit hint")
    ctx.eval('__find(document.getElementById("rules"), (e) => e.tagName === "BUTTON" && e.textContent === "Edit")[0].click()')
    check(ctx.eval('document.getElementById("rtValue").value') == "0:37:0:0" and ctx.eval('document.getElementById("raTo").value') == 50,
          "edit loads the rule")
    check(ctx.eval('document.getElementById("rwOn").checked') is True and ctx.eval('document.getElementById("rwFrom").value') == "20:00"
          and ctx.eval('document.getElementById("rwTo").value') == "06:00", "edit loads the time window")
    check("Morning: At 07:30 weekdays → set Node 4 · Dimmer to 30, Lamp · Switch to 1" in rules_text, "time rule text")
    # time-of-day rule: new, then edit
    ctx.eval('document.getElementById("btnAddRule").click()')
    check(ctx.eval('document.getElementById("rtTimeRows").style.display') == "none", "value trigger by default")
    ctx.eval("""(() => {
      const $ = (i) => document.getElementById(i);
      $("rtType").value = "time"; $("rtType").fire("change");
      $("rtAt").value = "06:45";
      const boxes = $("rtDays").querySelectorAll("input");
      boxes[0].checked = false; boxes[6].checked = false;
      $("raNode").value = "4"; $("raNode").fire("change");
      $("raTo").value = "20"; $("ruleName").value = "";
      $("rwOn").checked = true; $("rwFrom").value = "22:00"; $("rwTo").value = "05:00";
      $("btnSaveRule").click();
    })()""")
    for _ in range(3):
        ctx.eval("0")
    p = posts()
    want = {"name": "", "enabled": True, "trigger": {"op": "time", "at": "06:45", "days": [1, 2, 3, 4, 5], "for_s": 0},
            "action": {"node": 4, "ep": 0, "cc": 38, "prop": 0, "value": 20}, "only_between": ["22:00", "05:00"]}
    check(p and p[0]["path"] == "/api/rules" and p[0]["body"] == want, f"new time rule -> {p}")
    check(ctx.eval('document.getElementById("rtValueRows").style.display') == "none", "value rows hidden for time")
    ctx.eval('__find(document.getElementById("rules"), (e) => e.tagName === "BUTTON" && e.textContent === "Edit")[1].click()')
    check(ctx.eval('document.getElementById("rtType").value') == "time" and ctx.eval('document.getElementById("rtAt").value') == "07:30"
          and ctx.eval('document.getElementById("rtDays").querySelectorAll("input").filter((x) => x.checked).length') == 5,
          "edit loads the time rule")
    check(ctx.eval('extraActs.length') == 1 and str(ctx.eval('extraActs[0].node.value')) == "2" and ctx.eval('extraActs[0].to.value') == 1,
          "edit loads the second action")
    ctx.eval("""(() => {
      document.getElementById("btnAddAction").click();
      const x = extraActs[1]; x.node.value = "4"; x.node.fire("change"); x.to.value = "5";
      document.getElementById("btnSaveRule").click();
    })()""")
    for _ in range(3):
        ctx.eval("0")
    p = posts()
    acts = p[0]["body"].get("actions") if p else None
    check(acts and len(acts) == 3 and acts[1] == {"node": 2, "ep": 0, "cc": 37, "prop": 0, "value": 1}
          and acts[2]["node"] == 4 and acts[2]["value"] == 5 and p[0]["body"]["action"] == acts[0], f"save three actions -> {p}")
    ctx.eval('__find(document.getElementById("rules"), (e) => e.tagName === "BUTTON" && e.textContent === "Edit")[1].click()')
    ctx.eval('extraActs[0].wrap.remove(); extraActs = []; document.getElementById("btnSaveRule").click()')
    for _ in range(3):
        ctx.eval("0")
    p = posts()
    check(p and "actions" not in p[0]["body"], f"back to one action -> {p}")
    ctx.eval('document.getElementById("btnAddRule").click()')
    check(ctx.eval('document.getElementById("rtType").value') == "value", "new rule resets trigger type")
    check(ctx.eval('document.getElementById("rwOn").checked') is False, "new rule has no window")
    # editing a paused rule keeps it paused
    ctx.eval('rules[0].enabled = false; openRule(rules[0]); document.getElementById("btnSaveRule").click()')
    for _ in range(3):
        ctx.eval("0")
    p = posts()
    check(p and p[0]["body"]["enabled"] is False and p[0]["body"]["id"] == ctx.eval("rules[0].id"), f"edit keeps a rule disabled -> {p}")
    ctx.eval("rules[0].enabled = true")
    # a rule whose devices or values are gone keeps them when edited (no silent move to node 1st in the list)
    ctx.eval("""openRule({ id: 9, name: "Gone", enabled: true,
      trigger: { node: 3, ep: 0, cc: 0x71, prop: 6, op: "eq", value: 22, for_s: 0 },
      action: { node: 42, ep: 1, cc: 38, prop: 0, value: 40 } }); document.getElementById("btnSaveRule").click()""")
    for _ in range(3):
        ctx.eval("0")
    p = posts()
    body = p[0]["body"] if p else {}
    check(body.get("action") == {"node": 42, "ep": 1, "cc": 38, "prop": 0, "value": 40}
          and {k: body["trigger"][k] for k in ("node", "ep", "cc", "prop")} == {"node": 3, "ep": 0, "cc": 0x71, "prop": 6},
          f"edit keeps a missing node and an unreported value -> {p}")
    check("Node 42 (missing)" in ctx.eval('document.getElementById("raNode").textContent'), "missing node shown as such")
    # a plug's meter: W and V share the meter type (prop) and differ in scale (prop2)
    ctx.eval("""(() => {
      const n = nodeById(5);
      n.values.push({ ep: 0, cc: 0x32, prop: 1, prop2: 2, label: "Electric meter W", unit: "W", value: 5, display: "5 W" },
                    { ep: 0, cc: 0x32, prop: 1, prop2: 4, label: "Electric meter V", unit: "V", value: 120, display: "120 V" });
      openRule(null);
      const $ = (i) => document.getElementById(i);
      $("rtNode").value = "5"; $("rtNode").fire("change");
      const opts = __find($("rtValue"), (e) => e.tagName === "OPTION" && e.textContent.startsWith("Electric meter"));
      window.__meterOpts = opts.map((o) => o.attrs.value);
      $("rtValue").value = opts.find((o) => o.textContent === "Electric meter W").attrs.value; $("rtValue").fire("change");
      $("rtOp").value = "gt"; $("rtThreshold").value = "100";
      $("raNode").value = "4"; $("raNode").fire("change"); $("raTo").value = "0";
      $("btnSaveRule").click();
    })()""")
    for _ in range(3):
        ctx.eval("0")
    p = posts()
    check(ctx.eval('JSON.stringify(__meterOpts.filter((k) => k.startsWith("0:")))') == '["0:50:1:2","0:50:1:4"]',
          "W and V are separate trigger options " + ctx.eval("JSON.stringify(__meterOpts)"))
    check(p and p[0]["body"]["trigger"]["prop2"] == 2 and p[0]["body"]["trigger"]["prop"] == 1, f"meter W rule -> {p}")
    check("Electric meter V" in ctx.eval("""ruleText({ trigger: { node: 5, ep: 0, cc: 0x32, prop: 1, prop2: 4, op: "gt", value: 1, for_s: 0 },
      action: { node: 4, ep: 0, cc: 38, prop: 0, value: 0 } })"""), "rule text names the scale")
    ctx.eval("""openRule({ id: 8, name: "", enabled: true, trigger: { node: 5, ep: 0, cc: 0x32, prop: 1, prop2: 4, op: "gt", value: 1, for_s: 0 },
      action: { node: 4, ep: 0, cc: 38, prop: 0, value: 0 } })""")
    check(ctx.eval('document.getElementById("rtValue").value') == "0:50:1:4", "edit selects the rule's scale")
    # color bulb: triggers offer the reported red/green/blue, actions the combined color
    r = json.loads(ctx.eval("""(() => { const $ = (i) => document.getElementById(i);
      openRule(null);
      $("rtNode").value = "8"; $("rtNode").fire("change");
      $("raNode").value = "8"; $("raNode").fire("change");
      const keys = (sel) => __find(sel, (e) => e.tagName === "OPTION").map((o) => o.attrs.value);
      return JSON.stringify({ t: keys($("rtValue")), a: keys($("raValue")) }); })()"""))
    check(not any(k.startswith("0:51:255") for k in r["t"]) and "0:51:2:0" in r["t"] and "0:51:4:0" in r["t"]
          and "0:51:255:0" in r["a"], f"color triggers are the channels, the action is the color {r}")
    # notification trigger: the hint gives the numbers to compare with
    ctx.eval("""(() => { const $ = (i) => document.getElementById(i);
      nodeById(3).values.push({ ep: 0, cc: 0x71, prop: 6, prop2: 0, label: "Access control", value: 23, display: "door closed" });
      openRule(null);
      $("rtNode").value = "3"; $("rtNode").fire("change");
      $("rtValue").value = "0:113:6:0"; $("rtValue").fire("change"); })()""")
    hint = ctx.eval('document.getElementById("rtHint").textContent')
    check("door closed (23)" in hint and "22 = door open" in hint, f"notification trigger hint has the numbers ({hint})")
    txt = ctx.eval("""ruleText({ trigger: { node: 3, ep: 0, cc: 0x71, prop: 6, prop2: 0, op: "eq", value: 22, for_s: 0 },
      action: { node: 4, ep: 0, cc: 38, prop: 0, value: 99 } })""")
    check("Access control is 22 (door open)" in txt, f"rule text names the event ({txt})")
    ctx.eval("nodeById(3).values.pop()")
    ctx.eval("openRule(rules[0])")
    # "for" beyond 7 days is refused before sending
    ctx.eval('document.getElementById("rtFor").value = "700000"; document.getElementById("btnSaveRule").click()')
    for _ in range(3):
        ctx.eval("0")
    check(posts() == [] and "7 days" in ctx.eval('document.getElementById("toast").textContent'), "for_s over 7 days refused")
    ctx.eval("closeModals()")
    check(errors() == [], "no errors in automations")

    # settings
    ctx.eval('document.getElementById("settingsModal").classList.add("show"); renderSettings()')
    print(ctx.eval('__dump(document.getElementById("ctrlTable"))'))
    ctx.eval('document.getElementById("btnHeal").click()')
    ctx.eval("0")
    p = posts()
    check(p and p[0]["path"] == "/api/network/heal", f"heal network -> {p}")
    ctx.eval('document.getElementById("btnBackup").click()')
    ctx.eval("0")
    p = posts()
    check(p and p[0]["path"] == "/api/controller/nvm-backup", f"backup -> {p}")
    ctx.eval("""(() => { const $ = (i) => document.getElementById(i);
      $("restoreFile").files = [{ name: "zwave-nvm.bin", size: 40960 }]; $("btnRestore").click(); })()""")
    ctx.eval("0")
    p = posts()
    check(p and p[0]["path"] == "/api/controller/nvm-restore", f"restore -> {p}")
    # one-file backup: download (error, then a file), restore
    ctx.eval('document.getElementById("btnFullDownload").click()')
    for _ in range(3):
        ctx.eval("0")
    t = ctx.eval('document.getElementById("toast").textContent')
    check("Full backup failed: HTTP 404" in t, f"full backup error shown -> {t}")
    ctx.eval("""__api["/api/backup/full"] = { format: "espdomo-backup" };
      __headers["/api/backup/full"] = { "content-disposition": 'attachment; filename="espdomo-00c0ffee-full.json"' };
      Node_.prototype.click = function () { if (this.tagName === "A") __downloads.push(this.attrs.download); this.fire("click"); };
      document.getElementById("btnFullDownload").click()""")
    for _ in range(3):
        ctx.eval("0")
    dl = ctx.eval("JSON.stringify(__downloads)")
    check(dl == '["espdomo-00c0ffee-full.json"]', f"full backup downloaded with its name -> {dl}")
    ctx.eval("""(() => { const $ = (i) => document.getElementById(i);
      $("fullFile").files = [{ name: "espdomo-full.json", size: 60000, text: async () => '{"format":"espdomo-backup","version":1}' }];
      $("btnFullRestore").click(); })()""")
    for _ in range(3):
        ctx.eval("0")
    p = posts()
    check(p and p[0]["path"] == "/api/backup/full/restore" and p[0]["body"].get("format") == "espdomo-backup"
          and p[0]["ctype"] == "application/json", f"full restore -> {p}")
    for _ in range(3):
        ctx.eval("__runTimers(); 0")
    saved = ctx.eval('document.getElementById("savedBackups").textContent')
    print("saved backups:", saved)
    check("40 KB" in saved and "network 00c0ffee" in saved and "#1" in saved, "saved backups listed")
    check(saved.count("network ") == 1, "own network not labelled")
    ctx.eval('__find(document.getElementById("savedBackups"), (e) => e.tagName === "BUTTON" && e.textContent === "Restore…")[0].click()')
    for _ in range(3):
        ctx.eval("0")
    p = posts()
    check(p and p[0]["path"] == f"/api/backups/nvm-{home}-2.bin/restore", f"restore saved -> {p}")
    ctx.eval('__find(document.getElementById("savedBackups"), (e) => e.tagName === "BUTTON" && e.textContent === "Delete")[1].click()')
    for _ in range(3):
        ctx.eval("0")
    p = posts()
    check(p and p[0]["path"] == "/api/backups/nvm-00c0ffee-1.bin/delete", f"delete saved -> {p}")
    ctx.eval("""(() => { const $ = (i) => document.getElementById(i);
      $("importFile").files = [{ name: "s.json", text: async () => JSON.stringify({ home_id: "1a2b3c4d", nodes: [{ id: 2, name: "X" }], rules: [] }) }];
      $("btnImport").click(); })()""")
    for _ in range(3):
        ctx.eval("0")
    p = posts()
    check(p and p[0]["path"] == "/api/import" and p[0]["body"]["nodes"][0]["name"] == "X", f"import -> {p}")
    ctx.eval("""(() => { const $ = (i) => document.getElementById(i);
      $("mqttUri").value = "mqtt://10.0.0.2:1883"; $("mqttUser").value = "ha"; $("mqttPass").value = "pw";
      $("btnMqtt").click(); })()""")
    ctx.eval("0")
    p = posts()
    check(p and p[0]["path"] == "/api/system/mqtt" and p[0]["body"] == {"uri": "mqtt://10.0.0.2:1883", "user": "ha",
          "prefix": "zwave", "discovery": True, "password": "pw"}, f"mqtt settings -> {p}")
    check("now 2026-12-12 07:30" in ctx.eval('document.getElementById("timeState").textContent'), "clock shown")
    ctx.eval("""(() => { const $ = (i) => document.getElementById(i);
      $("tzSel").value = "CST6CDT,M3.2.0,M11.1.0"; $("tzSel").fire("change"); $("btnTz").click(); })()""")
    ctx.eval("0")
    p = posts()
    check(p and p[0]["path"] == "/api/system/time" and p[0]["body"] == {"tz": "CST6CDT,M3.2.0,M11.1.0"}, f"time zone -> {p}")
    # an IANA name typed in becomes its POSIX rule; unknown ones are refused (the ESP would stay on UTC)
    ctx.eval('document.getElementById("tzCustom").value = "Europe/Berlin"; document.getElementById("btnTz").click()')
    ctx.eval("0")
    p = posts()
    check(p and p[0]["body"] == {"tz": "CET-1CEST,M3.5.0,M10.5.0/3"}, f"IANA time zone mapped -> {p}")
    ctx.eval('document.getElementById("tzCustom").value = "Asia/Kolkata"; document.getElementById("btnTz").click()')
    ctx.eval("0")
    check(posts() == [] and "POSIX" in ctx.eval('document.getElementById("toast").textContent'), "unknown IANA name refused")
    # location for sunrise / sunset
    ctx.eval('document.getElementById("locLat").value = "40.71234"; document.getElementById("locLon").value = "-74.0061"; document.getElementById("btnLoc").click()')
    ctx.eval("0")
    p = posts()
    check(p and p[0]["path"] == "/api/system/time" and p[0]["body"] == {"lat": 40.7123, "lon": -74.0061}, f"location -> {p}")
    ctx.eval('document.getElementById("locLat").value = "100"; document.getElementById("btnLoc").click()')
    ctx.eval("0")
    check(posts() == [] and "Latitude" in ctx.eval('document.getElementById("toast").textContent'), "bad latitude refused")
    ctx.eval('document.getElementById("btnLocClear").click()')
    ctx.eval("0")
    p = posts()
    check(p and p[0]["body"] == {"lat": None, "lon": None}, f"location forgotten -> {p}")
    # region: unknown (255) never sends the first list entry (Europe)
    ctx.eval('document.activeElement = null; __api["/api/status"].controller.region = 255; refreshStatus()')
    for _ in range(3):
        ctx.eval("0")
    check(ctx.eval('document.getElementById("region").value') == "" and
          "Region unknown" in ctx.eval('document.getElementById("region").textContent'), "unknown region shown")
    ctx.eval('document.getElementById("btnRegion").click()')
    ctx.eval("0")
    check(posts() == [], "no region POST while the region is unknown")
    ctx.eval('document.getElementById("region").value = "9"; document.getElementById("btnRegion").click()')
    ctx.eval("0")
    p = posts()
    check(p and p[0]["path"] == "/api/controller/region" and p[0]["body"] == {"region": 9}, f"set region -> {p}")
    ctx.eval('__api["/api/status"].controller.region = 1; refreshStatus()')
    for _ in range(3):
        ctx.eval("0")
    check(str(ctx.eval('document.getElementById("region").value')) == "1", "known region selected")
    # WiFi: a too-short password would reboot the ESP32 off the network
    ctx.eval("""(() => { const $ = (i) => document.getElementById(i);
      $("wifiSsid").value = "Home"; $("wifiPass").value = "abcde"; $("btnWifi").click(); })()""")
    ctx.eval("0")
    check(posts() == [], "no WiFi POST for a 5-character password")
    ctx.eval('document.getElementById("wifiPass").value = "abcdefgh"; document.getElementById("btnWifi").click()')
    ctx.eval("0")
    p = posts()
    check(p and p[0]["path"] == "/api/system/wifi" and p[0]["body"] == {"ssid": "Home", "password": "abcdefgh"}, f"wifi -> {p}")
    # a controller backup is running: Add/Remove wait, and the header says why
    ctx.eval('__api["/api/status"].controller.nvm_backup = { state: "running", op: "backup", size: 65536, read: 1024 }; refreshStatus()')
    for _ in range(3):
        ctx.eval("0")
    check(ctx.eval('document.getElementById("btnInclude").disabled') is True and
          "Backing up controller" in ctx.eval('document.getElementById("ctrlPill").textContent'), "add device disabled during a backup")
    ctx.eval('__api["/api/status"].controller.nvm_backup = { state: "idle" }; refreshStatus()')
    for _ in range(3):
        ctx.eval("0")
    check(ctx.eval('document.getElementById("btnInclude").disabled') is False, "add device enabled after the backup")
    # why MQTT isn't connected, and a failed backup save
    ctx.eval("""__api["/api/status"].system.mqtt = { configured: true, connected: false, uri: "mqtts://b:8883", prefix: "zwave",
      error: "can't connect: ESP_ERR_MBEDTLS_SSL_HANDSHAKE_FAILED" }; refreshStatus()""")
    for _ in range(3):
        ctx.eval("0")
    check("SSL_HANDSHAKE" in ctx.eval('document.getElementById("mqttState").textContent'), "mqtt error shown")
    # Tailscale: a pending login shows the link (https only), a connection shows the address
    ctx.eval("""__api["/api/status"].system.tailscale = { enabled: true, name: "espdomo", has_key: false,
      state: "needs login", login_url: "https://login.tailscale.com/a/abc123", peers: [] }; refreshStatus()""")
    for _ in range(3):
        ctx.eval("0")
    links = json.loads(ctx.eval('JSON.stringify(__find(document.getElementById("tsInfo"), (e) => e.tagName === "A").map((e) => e.href))'))
    check(links == ["https://login.tailscale.com/a/abc123"] and
          "needs login" in ctx.eval('document.getElementById("tsState").textContent'), f"tailscale login link shown {links}")
    check(ctx.eval('document.getElementById("tsOn").checked') is True, "tailscale switch loaded")
    ctx.eval("""__api["/api/status"].system.tailscale.login_url = "javascript:alert(1)"; refreshStatus()""")
    for _ in range(3):
        ctx.eval("0")
    check(ctx.eval('__find(document.getElementById("tsInfo"), (e) => e.tagName === "A").length') == 0, "tailscale non-https link not shown")
    ctx.eval("""__api["/api/status"].system.tailscale = { enabled: true, name: "espdomo", has_key: true, state: "connected",
      ip: "100.64.1.2", peers: [{ name: "phone", ip: "100.64.1.3", online: true, direct: false },
                                { name: "nas", ip: "100.64.1.4", online: false, direct: true }] }; refreshStatus()""")
    for _ in range(3):
        ctx.eval("0")
    info = ctx.eval('document.getElementById("tsInfo").textContent')
    check("http://100.64.1.2/" in info and "phone (relayed)" in info and "nas" not in info, f"tailscale connected info {info!r}")
    posts()
    ctx.eval('document.getElementById("tsName").value = "Hub-1"; document.getElementById("tsKey").value = " tskey-auth-x "; '
             'document.getElementById("btnTs").click()')
    for _ in range(3):
        ctx.eval("0")
    p = posts()
    check(p and p[0]["path"] == "/api/system/tailscale" and p[0]["body"] == {"enabled": True, "name": "hub-1", "auth_key": "tskey-auth-x"},
          f"tailscale save posts settings {p}")
    ctx.eval('__api["/api/backups"].last_error = "saving the automatic backup failed (flash full?)"; refreshSavedBackups()')
    for _ in range(3):
        ctx.eval("0")
    check("flash full" in ctx.eval('document.getElementById("savedBackups").textContent'), "backup save error shown")
    # another network's backup listed first (e.g. a higher seq): this network's still comes first
    ctx.eval('__api["/api/backups"].backups.reverse(); __api["/api/backups"].backups[0].seq = 9; refreshSavedBackups()')
    for _ in range(3):
        ctx.eval("0")
    rows = json.loads(ctx.eval('JSON.stringify(__find(document.getElementById("savedBackups"), (e) => e.className === "actions saved").map((e) => e.textContent))'))
    check(len(rows) == 2 and "network " not in rows[0] and "network 00c0ffee" in rows[1], f"this network's backups listed first {rows}")
    check(errors() == [], "no errors in settings")
    # CSRF guard: the device rejects POSTs not typed as JSON (or octet-stream uploads)
    allp = json.loads(ctx.eval("JSON.stringify(__allPosts)"))
    bad = [(x["path"], x["ctype"]) for x in allp
           if x["ctype"] != ("application/octet-stream" if x["path"] in ("/api/system/ota", "/api/controller/nvm-restore") else "application/json")]
    check(len(allp) > 20 and not bad, f"every POST carries the right Content-Type ({len(allp)} posts) {bad}")
    print(f"\n{len(failures)} failed checks")
    sys.exit(1 if failures else 0)


if __name__ == "__main__":
    main()
