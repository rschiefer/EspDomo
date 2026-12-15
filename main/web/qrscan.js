/* EspDomo QR scanner, served as /qr.js after jsQR (vendor/jsQR.js, Apache-2.0) and loaded only
 * when someone taps "Scan". window.espQr.scan() opens a camera view and resolves to the code's text
 * (null if closed).
 *
 * Browsers give a page a live camera only over HTTPS (or localhost). The hub is plain HTTP on the
 * LAN, so there the scanner takes a photo with the phone's camera app (a file input, which works
 * anywhere) and reads the code from it. Over HTTPS it scans live, and the photo button stays as a
 * fallback. A browser with its own QR reader (BarcodeDetector) uses it; otherwise jsQR does. */
(function () {
  "use strict";
  var jsQR = window.jsQR;
  var detector = null, detectorChecked = false;

  function nativeDetector() {
    if (detectorChecked) return Promise.resolve(detector);
    detectorChecked = true;
    if (!("BarcodeDetector" in window)) return Promise.resolve(null);
    return window.BarcodeDetector.getSupportedFormats().then(function (f) {
      if (f.indexOf("qr_code") >= 0) detector = new window.BarcodeDetector({ formats: ["qr_code"] });
      return detector;
    }, function () { return null; });
  }

  /* RGBA pixels -> the code's text, or null */
  function decodeRGBA(data, w, h, both) {
    var r = jsQR(data, w, h, { inversionAttempts: both ? "attemptBoth" : "dontInvert" });
    return r && r.data ? r.data : null;
  }

  /* an image, video frame or bitmap drawn at a few sizes (a 12-megapixel photo is too big to read
   * quickly, and a tiny code in it needs the larger one) */
  function decodeSource(src, sw, sh, sizes, both) {
    var c = document.createElement("canvas"), g = c.getContext("2d", { willReadFrequently: true });
    for (var i = 0; i < sizes.length; i++) {
      var k = Math.min(1, sizes[i] / Math.max(sw, sh));
      var w = Math.max(1, Math.round(sw * k)), h = Math.max(1, Math.round(sh * k));
      c.width = w; c.height = h;
      g.drawImage(src, 0, 0, w, h);
      var t = decodeRGBA(g.getImageData(0, 0, w, h).data, w, h, both);
      if (t) return t;
      if (k === 1) break; /* already full size */
    }
    return null;
  }

  function decodeFile(file) {
    return new Promise(function (resolve, reject) {
      var url = URL.createObjectURL(file), img = new Image();
      img.onload = function () {
        var done = function (t) { URL.revokeObjectURL(url); resolve(t); };
        nativeDetector().then(function (d) {
          if (!d) return null;
          return d.detect(img).then(function (r) { return r.length ? r[0].rawValue : null; }, function () { return null; });
        }).then(function (t) {
          done(t || decodeSource(img, img.naturalWidth, img.naturalHeight, [1000, 1600, 2400], true));
        });
      };
      img.onerror = function () { URL.revokeObjectURL(url); reject(new Error("That picture couldn't be opened")); };
      img.src = url;
    });
  }

  /* the scanner window: built here so both pages get the same one */
  function css() {
    if (document.getElementById("qrCss")) return;
    var s = document.createElement("style");
    s.id = "qrCss";
    s.textContent =
      ".qrwrap{position:fixed;inset:0;z-index:1000;background:rgba(0,0,0,.6);display:flex;align-items:center;justify-content:center;padding:12px}" +
      ".qrbox{background:var(--card,#fff);color:var(--text,#14284B);border-radius:12px;padding:16px;width:100%;max-width:420px;" +
      "box-shadow:0 10px 30px rgba(0,0,0,.3);display:flex;flex-direction:column;gap:10px}" +
      ".qrbox h3{margin:0;font-size:17px}.qrbox p{margin:0;color:var(--muted,#5B6B82);font-size:14px}" +
      ".qrview{position:relative;background:#000;border-radius:8px;overflow:hidden;aspect-ratio:1}" +
      ".qrview video{width:100%;height:100%;object-fit:cover;display:block}" +
      ".qrview::after{content:'';position:absolute;inset:18%;border:3px solid rgba(255,255,255,.85);border-radius:10px}" +
      ".qrbtns{display:flex;gap:8px;flex-wrap:wrap}.qrbtns>*{flex:1 1 auto;text-align:center}" +
      ".qrfile{position:relative;overflow:hidden;cursor:pointer;font:inherit;border:1px solid var(--line,#D9DFE7);background:var(--card,#fff);" +
      "color:var(--text,#14284B);padding:6px 12px;border-radius:8px}" +
      ".qrfile.primary{background:var(--accent,#3E6A9A);border-color:var(--accent,#3E6A9A);color:var(--on-accent,#fff)}" +
      ".qrfile:focus-within{outline:2px solid var(--accent,#3E6A9A);outline-offset:2px}" +
      ".qrfile input{position:absolute;inset:0;opacity:0;cursor:pointer;width:100%}" +
      ".qrmsg{min-height:1.3em;font-size:14px}.qrmsg.bad{color:var(--bad,#dc2626)}";
    document.head.appendChild(s);
  }

  function h(tag, cls, text) {
    var e = document.createElement(tag);
    if (cls) e.className = cls;
    if (text) e.textContent = text;
    return e;
  }

  /* a "button" that is really a file input, so the tap itself opens the camera or the photo picker */
  function fileButton(label, primary, capture, onFile) {
    var l = h("label", "qrfile" + (primary ? " primary" : ""));
    l.setAttribute("role", "button");
    l.appendChild(document.createTextNode(label));
    var i = document.createElement("input");
    i.type = "file";
    i.accept = "image/*";
    if (capture) i.setAttribute("capture", "environment");
    i.setAttribute("aria-label", label);
    i.addEventListener("change", function () { if (i.files && i.files[0]) onFile(i.files[0]); i.value = ""; });
    l.appendChild(i);
    return l;
  }

  /* opts: {title, hint, accept(text) -> error message or "" (wrong kind of code: keep scanning)} */
  function scan(opts) {
    opts = opts || {};
    css();
    return new Promise(function (resolve) {
      var stream = null, timer = 0, busy = false, closed = false;
      var wrap = h("div", "qrwrap"), box = h("div", "qrbox");
      wrap.setAttribute("role", "dialog");
      wrap.setAttribute("aria-modal", "true");
      wrap.setAttribute("aria-label", opts.title || "Scan a QR code");
      box.appendChild(h("h3", "", opts.title || "Scan a QR code"));
      var live = !!(window.isSecureContext && navigator.mediaDevices && navigator.mediaDevices.getUserMedia);
      var hint = h("p", "", opts.hint || "");
      box.appendChild(hint);
      var view = null, video = null;
      if (live) {
        view = h("div", "qrview");
        video = document.createElement("video");
        video.setAttribute("playsinline", "");
        video.muted = true;
        view.appendChild(video);
        box.appendChild(view);
      }
      var msg = h("div", "qrmsg", live ? "Starting the camera…" : "Take a photo of the QR code, close enough that it fills most of the picture.");
      box.appendChild(msg);
      var btns = h("div", "qrbtns");
      var close = h("button", "", "Cancel");
      close.type = "button";
      btns.appendChild(fileButton(live ? "Take a photo instead" : "Take a photo", !live, true, onFile));
      btns.appendChild(fileButton("Choose a picture", false, false, onFile));
      btns.appendChild(close);
      box.appendChild(btns);
      wrap.appendChild(box);
      document.body.appendChild(wrap);

      function say(t, bad) { msg.textContent = t; msg.className = "qrmsg" + (bad ? " bad" : ""); }
      function finish(t) {
        if (closed) return;
        closed = true;
        clearTimeout(timer);
        if (stream) stream.getTracks().forEach(function (tr) { tr.stop(); });
        wrap.remove();
        document.removeEventListener("keydown", onKey);
        resolve(t);
      }
      /* a code was read: the caller says whether it's the right kind */
      function got(t) {
        var why = opts.accept ? opts.accept(t) : "";
        if (!why) { finish(t); return true; }
        say(why, true);
        return false;
      }
      function onFile(f) {
        say("Reading the picture…");
        decodeFile(f).then(function (t) {
          if (closed) return;
          if (!t) say("No QR code found in that picture. Try again, closer and in good light, or type the code instead.", true);
          else got(t);
        }, function (e) { say(e.message, true); });
      }
      function onKey(e) { if (e.key === "Escape") finish(null); }
      close.addEventListener("click", function () { finish(null); });
      wrap.addEventListener("click", function (e) { if (e.target === wrap) finish(null); });
      document.addEventListener("keydown", onKey);

      if (!live) return;
      var last = "";
      function tick() {
        if (closed) return;
        if (busy || video.readyState < 2) { timer = setTimeout(tick, 200); return; }
        busy = true;
        nativeDetector().then(function (d) {
          if (d) return d.detect(video).then(function (r) { return r.length ? r[0].rawValue : null; }, function () { return null; });
          return decodeSource(video, video.videoWidth, video.videoHeight, [640], false);
        }).then(function (t) {
          busy = false;
          /* the same wrong code again: say it once, keep looking */
          if (t && t !== last) { last = t; if (got(t)) return; }
          timer = setTimeout(tick, 150);
        });
      }
      navigator.mediaDevices.getUserMedia({ video: { facingMode: "environment" }, audio: false }).then(function (s) {
        if (closed) { s.getTracks().forEach(function (tr) { tr.stop(); }); return; }
        stream = s;
        video.srcObject = s;
        video.play().catch(function () {});
        say("Point the camera at the QR code.");
        tick();
      }, function () {
        if (view) view.remove();
        say("The camera isn't available here. Take a photo of the code instead.", true);
      });
    });
  }

  /* A Z-Wave QR code (the device's SmartStart / S2 label): "90", 2 digits version, 5 digits checksum,
   * 3 digits requested keys, then the 40-digit DSK, then optional details. -> {code, pin, dsk} or null */
  function zwave(text) {
    var t = String(text || "").trim();
    if (!/^90\d{50,}$/.test(t)) return null;
    var dsk = t.slice(12, 52).match(/\d{5}/g).join("-");
    return { code: t, pin: t.slice(12, 17), dsk: dsk, smartstart: t.slice(2, 4) === "01" };
  }

  window.espQr = { scan: scan, zwave: zwave, decodeRGBA: decodeRGBA };
})();
