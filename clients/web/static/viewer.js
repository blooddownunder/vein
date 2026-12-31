import {prepare, canDecodeHDMI, Screen} from "./decoder.js";
import {controls} from "./input.js";

const $ = id => document.getElementById(id);
let token = location.hash.slice(1);
history.replaceState(null, "", "/");
// Pairing and live sessions also work when the browser blocks tab storage.
try {
  if (token) sessionStorage.setItem("launch", token);
  else token = sessionStorage.getItem("launch");
} catch {}
const socket = new WebSocket(`ws://${location.host}/session`);
socket.binaryType = "arraybuffer";
// End remote sessions even when the page goes into the back/forward cache.
let leaving = false;
window.addEventListener("pagehide", () => {
  leaving = true;
  socket.close();
});
window.addEventListener("pageshow", e => {
  if (e.persisted) location.reload();
});
const send = (action, data = {}) => {
  if (socket.readyState === WebSocket.OPEN) socket.send(JSON.stringify({action, ...data}));
};
const enableInput = controls($("picture"), events => send("input", {events}));
const screen = new Screen($("picture"), $("pointer"), $("size"), () => send("keyframe"), playbackFailed, shown, waitingForPicture);
let ready = false, display, active = false, intent, preview, trying, timer, retry = 0, lostAt;
let waiting = false, afterClose, stopped = false, review = 0, attempt = 0, control = false;
let library = [], nearby, suggestion, editing;

function message(text) {
  $("message").hidden = !text;
  $("message").textContent = text;
}

function row(entry, items) {
  const node = document.createElement("div"), label = document.createElement("div");
  node.className = "row";
  label.textContent = entry.name;
  const sub = document.createElement("small");
  sub.textContent = [entry.address, entry.version ? `Vein ${entry.version}` : "", entry.broken ? "Check file permissions or pair again." : "",
    entry.pending ? "Pairing incomplete" : "", entry.view ? "View only" : "",
    entry.hdmi ? "HDMI" : ""].filter(Boolean).join(" · ");
  label.append(sub);
  node.append(label);
  for (const [text, action, primary] of items) {
    const button = document.createElement("button");
    button.textContent = text;
    button.onclick = action;
    if (primary) button.className = "primary";
    node.append(button);
  }
  return node;
}

function saved(displays) {
  library = displays;
  $("library").hidden = !displays.length;
  $("intro").textContent = displays.length ? "Connect to a saved display, or pair another computer." :
    "On the computer you want to reach, choose Pair a device. Use a new invitation for each phone or laptop.";
  $("saved").replaceChildren(...displays.map(d => {
    const buttons = [];
    if (!d.broken) buttons.push([d.pending ? "Finish pairing" : d.view ? "View" : "Connect", () => connect(d), true]);
    if (!d.broken && !d.view && !d.pending) buttons.push(["View only", () => connect(d, "watch")]);
    if (!d.broken) buttons.push(["Edit", () => edit(d)]);
    buttons.push(["Forget", () => {
      if (confirm(`Remove ${d.name} (${d.address || d.id}) from this computer? Revoke it on the server to end all access.`)) {
        send("forget", {id:d.id});
      }
    }]);
    return row(d, buttons);
  }));
  if (nearby) showNearby();
}

function edit(d) {
  attempt++;
  editing = d;
  $("nickname").value = d.name;
  $("address").value = d.address;
  $("edit-error").textContent = "";
  $("save").disabled = false;
  $("edit").showModal();
}
$("discard").onclick = () => $("edit").close();
$("edit").onclose = () => { editing = null; };
$("details").onsubmit = e => {
  e.preventDefault();
  if (!editing || $("save").disabled) return;
  const address = $("address").value.trim();
  if (address !== editing.address && !confirm(`Change ${editing.name} from ${editing.address} to ${address}? Verify the new address with the owner first.`)) return;
  $("save").disabled = true;
  send("edit", {id:editing.id, previous:editing.address, name:$("nickname").value, address});
};

function advertises(host, address) {
  return host.address === address || host.aliases?.includes(address);
}

function showNearby() {
  $("nearby").replaceChildren(...nearby.map(d => {
    const matches = library.filter(item => !item.broken && advertises(d, item.address));
    const actions = [];
    // Only offer a shortcut for an unambiguous, already saved endpoint.
    let shown = d;
    if (matches.length === 1) {
      const item = matches[0];
      if (item.address !== d.address) {
        shown = {...d, address:item.address, aliases:[d.address, ...d.aliases.filter(a => a !== item.address)]};
      }
      actions.push([item.pending ? "Finish pairing" : item.view ? "View saved" : "Connect saved", () => connect(item), true]);
    }
    actions.push(["Pair", () => pair(shown)]);
    return row(shown, actions);
  }));
  if (!nearby.length) $("nearby").textContent = "No displays found. Turn on discovery on the sharing computer or use a private invitation link.";
}

function pair(hint) {
  attempt++;
  suggestion = hint;
  $("link").value = "";
  $("link").oninput();
  if (!hint) $("hint").textContent = "Paste the link from the other computer. It expires in five minutes.";
  $("pair").showModal();
  $("link").focus();
}
$("add").onclick = () => pair();
$("find").onclick = () => {
  $("find").disabled = true;
  $("discovery").hidden = false;
  nearby = null;
  $("nearby").textContent = "Looking for displays…";
  send("nearby");
};
$("update").onclick = () => {
  $("update").disabled = true;
  message("Checking GitHub…");
  send("update");
};
$("link").oninput = () => {
  if (preview) send("cancel");
  review++;
  preview = null;
  $("invalid").textContent = "";
  $("accept").textContent = "Review link";
  $("accept").disabled = false;
  $("hint").textContent = suggestion ? `Use a fresh invitation from ${suggestion.name} at ${suggestion.address}.` : "Check the address before pairing.";
};
$("pair").onclose = () => {
  review++;
  $("link").value = "";
  if (!waiting) send("cancel");
  preview = suggestion = null;
};
$("cancel").onclick = () => $("pair").close();
$("new").onsubmit = e => {
  e.preventDefault();
  if (preview) {
    connect(preview, preview.view ? "watch" : "connect", true);
  } else {
    $("accept").disabled = true;
    send("preview", {link:$("link").value, review});
  }
};

function show(title, detail, choices = []) {
  $("overlay").hidden = false;
  $("phase").textContent = title;
  $("detail").textContent = detail;
  for (const id of ["join","take","retry"]) $(id).hidden = !choices.includes(id);
}
function clear() {
  attempt++;
  clearTimeout(timer);
  clearTimeout(trying);
  active = control = false;
  $("watch").hidden = true;
  $("access").textContent = "";
  enableInput(false);
  screen.reset();
}
function home() {
  clear();
  display = null;
  afterClose = null;
  waiting = false;
  if (document.fullscreenElement) document.exitFullscreen().catch(() => {});
  $("remote").hidden = true;
  $("home").hidden = false;
  document.title = "Vein Remote";
}
function leave(next) {
  if (waiting) {
    afterClose = next || home;
    clear();
    show("Disconnecting", "Closing the remote session…");
    send("disconnect");
  } else (next || home)();
}
function playbackFailed(text) {
  leave(() => show("Display unavailable", text));
}
function waitingForPicture() {
  if (!active || afterClose) return;
  enableInput(false);
  show("Connected", "Waiting for the display. Check screen recording permissions or the HDMI signal.");
}
function shown() {
  if (!active || afterClose || !screen.ready) return;
  $("overlay").hidden = true;
  enableInput(control);
  $("picture").focus();
}
async function connect(d, action = d.view ? "watch" : "connect", pairing = false, again = false) {
  if (waiting || !ready) return;
  const current = ++attempt;
  const compatible = !d.hdmi || await canDecodeHDMI();
  if (current !== attempt || waiting || !ready || (pairing && (preview !== d || !$("pair").open))) return;
  if (!compatible) {
    const text = "This browser can’t decode NanoKVM video. Use a browser with HEVC support in WebCodecs or the Apple app.";
    if ($("pair").open) $("invalid").textContent = text;
    else message(text);
    return;
  }
  $("pair").close();
  message("");
  clear();
  if (!again) retry = 0;
  waiting = true;
  display = d;
  // Only a fresh click may displace another controller.
  intent = action === "take" ? "connect" : action;
  $("name").textContent = d.name;
  document.title = `${d.name} · Vein Remote`;
  $("home").hidden = true;
  $("remote").hidden = false;
  show(again ? "Reconnecting" : "Connecting", d.address);
  send(pairing ? "pair" : "connect", {id:d.id, address:d.address, intent:action});
}
function ended(state, text) {
  const wasLive = active;
  waiting = false;
  clear();
  if (afterClose) {
    const next = afterClose;
    afterClose = null;
    next();
    return;
  }
  if (state === "closed") { home(); return; }
  // Our last ACK can reach an idle desktop well after its last heartbeat
  // reached us. A lost goodbye then leaves our old slot occupied for up to
  // five seconds. Retry normally, never with takeover, during that window.
  if (wasLive) lostAt = performance.now();
  const occupied = state === "busy" || state === "full";
  const expiring = occupied && retry > 0 && performance.now() - lostAt < 5250;
  if ((state === "error" || expiring) && (wasLive || retry) && retry < 3 && !stopped) {
    const delay = 1000 * 2 ** retry++;
    show("Connection lost", `Reconnecting in ${delay/1000}s · Attempt ${retry} of 3`, ["retry"]);
    timer = setTimeout(() => connect(display, intent, false, true), delay);
  } else if (state === "busy") {
    show("In use", "Watch alongside the other device, or move control here. Taking over disconnects the other controller.", ["join","take"]);
  } else if (state === "full") {
    show("Viewer limit reached", "Three devices are already watching. Try again when one disconnects.", ["retry"]);
  } else if (state === "moved") {
    show("Control moved", "Another device took over. You can still watch.", ["join"]);
  } else if (state === "revoked") {
    show("Access ended", "Sharing stopped or access was revoked. Check with the owner before reconnecting.");
  } else {
    show("Can’t connect", `${display.address} · ${text}`, ["retry"]);
  }
}

$("join").onclick = () => connect(display, "watch");
$("take").onclick = () => connect(display, "take");
$("retry").onclick = () => connect(display, intent);
$("watch").onclick = () => {
  const next = control ? "watch" : "connect";
  leave(() => connect(display, next));
};
$("close").onclick = $("leave").onclick = () => leave();
$("fullscreen").onclick = async () => {
  if (document.fullscreenElement) await document.exitFullscreen();
  else await $("remote").requestFullscreen();
  $("picture").focus();
};
document.onfullscreenchange = () => {
  $("fullscreen").textContent = document.fullscreenElement ? "Exit full screen" : "Full screen";
};
if (!document.fullscreenEnabled) $("fullscreen").hidden = true;
document.addEventListener("keydown", e => {
  if (!active || !e.ctrlKey || !e.altKey || e.getModifierState("AltGraph") || !["KeyF","KeyQ"].includes(e.code)) return;
  e.preventDefault();
  e.stopPropagation();
  if (e.repeat) return;
  if (e.code === "KeyQ") leave();
  else if (document.fullscreenEnabled) $("fullscreen").click();
}, true);

socket.onopen = async () => {
  if (!token) { socket.close(); return; }
  socket.send(token);
  try {
    await prepare();
    if (stopped) return;
    ready = true;
    saved(library);
    for (const id of ["add","find","update"]) $(id).disabled = false;
  } catch {
    if (!stopped) message("The decoder could not start. Reload this tab or use a current browser with WebAssembly SIMD enabled.");
  } finally {
    $("opening").hidden = true;
  }
};
socket.onclose = e => {
  stopped = true;
  ready = false;
  home();
  $("pair").close();
  $("edit").close();
  // On reload Firefox closes with Going Away before firing pagehide.
  // Only a real helper disconnect should invalidate this tab's launch.
  if (!leaving && e.code !== 1001) {
    try { sessionStorage.removeItem("launch"); } catch {}
  }
  $("saved").replaceChildren();
  $("opening").hidden = true;
  $("discovery").hidden = $("library").hidden = true;
  for (const id of ["add","find","update"]) $(id).disabled = true;
  message("The local viewer is closed. Open Vein Remote again to connect.");
};
socket.onmessage = e => {
  if (typeof e.data !== "string") {
    if (!waiting || afterClose) return;
    try {
      screen.receive(e.data, display.hdmi);
    } catch (err) { playbackFailed(err.message); }
    return;
  }
  const m = JSON.parse(e.data);
  if (m.review !== undefined && m.review !== review) return;
  if (m.displays) {
    $("version").textContent = `LOCAL VIEWER · ${m.version}`;
    library = m.displays;
    if (ready) saved(library);
  } else if (m.edited) {
    if (m.edited !== editing?.id) return;
    $("save").disabled = false;
    if (m.error) $("edit-error").textContent = m.error;
    else { $("edit").close(); message("Saved on this computer."); }
  } else if (m.error) {
    if (waiting) ended("error", m.error);
    else if ($("pair").open) {
      $("invalid").textContent = m.error;
      $("accept").disabled = false;
    } else message(m.error);
  } else if (m.preview && $("pair").open) {
    preview = m.preview;
    $("hint").textContent = `${preview.name} · ${preview.address} · ${preview.view ? "View only" : "Remote control"}${preview.pending ? "" : " · Legacy shared key"}. Only connect if you recognise this computer.`;
    if (suggestion && !advertises(suggestion, preview.address)) {
      $("invalid").textContent = `The nearby display advertised ${suggestion.address}. This link will use ${preview.address}. Confirm the address with the owner.`;
    }
    $("accept").disabled = false;
    $("accept").textContent = "Pair and connect";
  } else if (m.nearby) {
    $("find").disabled = false;
    nearby = m.nearby;
    showNearby();
  } else if (m.update) {
    $("update").disabled = false;
    message(m.update);
  } else if (m.connecting) {
    display = m.connecting;
  } else if (m.state === "connected") {
    if (afterClose) return;
    active = true;
    control = m.control;
    trying = setTimeout(() => { retry = 0; }, 15000);
    $("watch").hidden = m.server === "legacy" || display.view || (!control && intent !== "watch");
    $("watch").textContent = control ? "View only" : "Request control";
    if (!m.control) intent = "watch";
    $("access").textContent = `${m.control ? "Control" : "View only"} · Server ${m.server}`;
    if (screen.ready) shown();
    else waitingForPicture();
  } else if (m.state) ended(m.state);
};
