// KeyboardEvent.code describes physical keys. Send Linux evdev positions so
// the sharing computer's own keyboard layout and modifiers remain in charge.
const codes = {
  Escape: 1, Minus: 12, Equal: 13, Backspace: 14, Tab: 15, BracketLeft: 26,
  BracketRight: 27, Enter: 28, ControlLeft: 29, Semicolon: 39, Quote: 40,
  Backquote: 41, ShiftLeft: 42, Backslash: 43, Comma: 51, Period: 52,
  Slash: 53, ShiftRight: 54, NumpadMultiply: 55, AltLeft: 56, Space: 57,
  CapsLock: 58, NumLock: 69, ScrollLock: 70, NumpadSubtract: 74, NumpadAdd: 78,
  NumpadDecimal: 83, IntlBackslash: 86, F11: 87, F12: 88, NumpadEnter: 96,
  ControlRight: 97, NumpadDivide: 98, PrintScreen: 99, AltRight: 100, Home: 102,
  ArrowUp: 103, PageUp: 104, ArrowLeft: 105, ArrowRight: 106, End: 107,
  ArrowDown: 108, PageDown: 109, Insert: 110, Delete: 111, Pause: 119,
  MetaLeft: 125, MetaRight: 126, ContextMenu: 127
};
for (const [start, row] of [[16,"QWERTYUIOP"], [30,"ASDFGHJKL"], [44,"ZXCVBNM"]]) {
  [...row].forEach((key, i) => codes["Key" + key] = start + i);
}
for (let i = 0; i < 10; i++) {
  codes["Digit" + (i + 1) % 10] = 2 + i;
  codes["F" + (i + 1)] = 59 + i;
  codes["Numpad" + i] = [82,79,80,81,75,76,77,71,72,73][i];
}

export function controls(canvas, send) {
  const held = new Map();
  const buttons = [272,273,274,275,276]; // PointerEvent.buttons bit order
  let enabled = false, moving, queued, pointer;
  const emit = (dev, events) => { if (enabled) send([...events, [dev, 0, 0, 0]]); };
  function press(dev, code, down) {
    if (down) held.set(code, dev);
    else if (!held.delete(code)) return;
    emit(dev, [[dev, 1, code, Number(down)]]);
  }
  function release() {
    cancelAnimationFrame(moving);
    moving = queued = null;
    pointer = null;
    for (const [code, dev] of held) press(dev, code, false);
  }
  for (const type of ["keydown","keyup"]) {
    canvas.addEventListener(type, e => {
      if (!enabled || !codes[e.code]) return;
      e.preventDefault();
      if (!e.repeat) press(0, codes[e.code], type === "keydown");
    });
  }
  const axis = (coord, max) => Math.min(32767, Math.max(0, Math.round(32767 * coord / Math.max(1,max-1))));
  function coords(e) {
    const r = canvas.getBoundingClientRect();
    return [[1, 3, 0, axis(e.clientX-r.left,r.width)], [1, 3, 1, axis(e.clientY-r.top,r.height)]];
  }
  // A mouse only emits pointerdown for the first button and pointerup for
  // the last. Intermediate presses and releases arrive as pointermove.
  for (const type of ["pointerdown","pointermove","pointerup"]) {
    canvas.addEventListener(type, e => {
      if (!enabled || !e.isPrimary || (pointer != null && e.pointerId !== pointer)) return;
      e.preventDefault();
      if (type === "pointerdown") {
        canvas.focus();
        canvas.setPointerCapture(e.pointerId);
        pointer = e.pointerId;
      }
      const events = coords(e);
      if (pointer === e.pointerId) {
        for (let i = 0; i < buttons.length; i++) {
          const code = buttons[i], down = !!(e.buttons & (1 << i));
          if (down === held.has(code)) continue;
          if (down) held.set(code, 1);
          else held.delete(code);
          events.push([1, 1, code, Number(down)]);
        }
        if (type === "pointerup") pointer = null;
      }
      if (events.length > 2) {
        queued = null;
        emit(1, events);
      } else {
        queued = events;
        if (!moving) moving = requestAnimationFrame(() => {
          moving = null;
          if (queued) emit(1, queued);
          queued = null;
        });
      }
    });
  }
  canvas.addEventListener("wheel", e => {
    if (!enabled) return;
    e.preventDefault();
    queued = null;
    const events = coords(e);
    if (e.deltaY) events.push([1,2,8,-Math.sign(e.deltaY)]);
    if (e.deltaX) events.push([1,2,6,Math.sign(e.deltaX)]);
    emit(1, events);
  }, {passive:false});
  canvas.addEventListener("contextmenu", e => e.preventDefault());
  canvas.addEventListener("lostpointercapture", e => { if (pointer === e.pointerId) release(); });
  canvas.addEventListener("pointercancel", release);
  canvas.addEventListener("blur", release);
  window.addEventListener("blur", release);
  return on => { release(); enabled = on; };
}
