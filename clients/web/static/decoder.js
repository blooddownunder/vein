// The same Blood tile decoder as the desktop clients. Create a new instance
// on a mode change so no old tile numbers or failed allocations carry over.
let module;
async function loadDecoder() {
  const response = await fetch("vein.wasm");
  if (!response.ok) throw new Error("Missing decoder");
  return response.arrayBuffer();
}
export async function prepare() {
  // A network change can interrupt even a loopback fetch. Retry the local
  // file once, before any invitation can be submitted.
  const bytes = await loadDecoder().catch(async error => {
    if (!(error instanceof TypeError)) throw error;
    await new Promise(resolve => setTimeout(resolve, 300));
    return loadDecoder();
  });
  module = await WebAssembly.compile(bytes);
}

class Tiles {
  constructor(canvas, width, height, shown) {
    const e = this.e = new WebAssembly.Instance(module).exports;
    e.__wasm_call_ctors?.();
    this.canvas = canvas;
    this.shown = shown;
    this.ctx = canvas.getContext("2d", {alpha: false});
    this.w = width;
    this.h = height;
    this.bytes = width * height * 4;
    this.count = Math.ceil(width / 16) * Math.ceil(height / 16);
    const alloc = n => {
      const p = e.blood_alloc(n, 16) >>> 0;
      if (!p) throw new Error("Not enough memory for this display.");
      return p;
    };
    this.packet = alloc(1500);
    this.fb = alloc(this.bytes);
    this.seen = alloc(this.count * 8);
    this.dirty = alloc(16);
    const mem = e.memory.buffer;
    this.src = new Uint8Array(mem, this.packet, 1500);
    this.pixels = new Uint32Array(mem, this.fb, this.bytes / 4);
    this.box = new Uint32Array(mem, this.dirty, 4);
    this.box.fill(0);
    new Uint8Array(mem, this.seen, this.count * 8).fill(0);
    this.image = this.ctx.createImageData(width, height);
    this.rgba = new Uint32Array(this.image.data.buffer);
  }

  apply(number, data) {
    this.src.set(data);
    const result = this.e.vein_decode_packet(this.packet, data.length, number, this.w, this.h,
      this.w * 4, this.fb, this.bytes, this.seen, this.count, this.dirty);
    if (result === -1) throw new Error("Invalid screen update.");
    if (result && !this.painting) this.painting = requestAnimationFrame(() => this.paint());
  }

  paint() {
    this.painting = null;
    const [x0, y0, x1, y1] = this.box;
    if (x1 <= x0 || y1 <= y0) return;
    for (let y = y0; y < y1; y++) {
      const stop = y * this.w + x1;
      for (let i = y * this.w + x0; i < stop; i++) {
        const p = this.pixels[i];
        this.rgba[i] = (p & 0xff00ff00) | ((p >> 16) & 255) | ((p & 255) << 16);
      }
    }
    this.ctx.putImageData(this.image, 0, 0, x0, y0, x1 - x0, y1 - y0);
    this.box.fill(0);
    this.shown();
  }

  close() { cancelAnimationFrame(this.painting); }
}

// NanoKVM has a whole-picture HEVC encoder, without a tile fallback.
// Reassemble its bounded Annex B access units before submitting to WebCodecs.
const hevc = {codec: "hev1.1.6.L120.B0", optimizeForLatency: true};
export async function canDecodeHDMI() {
  try { return (await VideoDecoder.isConfigSupported(hevc)).supported; }
  catch { return false; }
}

class HDMI {
  constructor(canvas, mode, keyframe, fail, shown) {
    this.canvas = canvas;
    this.mode = mode;
    this.keyframe = keyframe;
    this.fail = fail;
    this.shown = shown;
    this.waiting = true;
    this.next = 0;
    this.last = -1;
    this.parts = new Map();
    this.open();
    // A MODE can arrive after the first key picture was already lost.
    this.repair();
  }

  open() {
    const canvas = this.canvas, ctx = canvas.getContext("2d", {alpha: false});
    const decoder = new VideoDecoder({
      output: frame => {
        try {
          if (this.closed || this.decoder !== decoder || frame.timestamp <= this.last) return;
          ctx.drawImage(frame, 0, 0, canvas.width, canvas.height);
          this.last = frame.timestamp;
          this.retrying = false;
          this.shown();
        } finally { frame.close(); }
      },
      error: () => {
        if (this.closed || this.decoder !== decoder) return;
        // WebCodecs closes the decoder after an asynchronous error.
        if (!this.retrying) {
          this.retrying = this.waiting = true;
          this.parts.clear();
          try { this.open(); this.repair(); return; } catch {}
        }
        this.fail("HEVC playback failed. Check your browser’s video decoder or use the Apple app.");
      }
    });
    this.decoder = decoder;
    decoder.configure(hevc);
  }

  repair() {
    // Leave time for the board's packet repair, and retry if a KEY is lost.
    if (this.timer || this.closed) return;
    this.timer = setTimeout(() => {
      this.timer = null;
      this.keyframe();
      this.repair();
    }, 200);
  }

  apply(v, data) {
    if (data.length < 9) return;
    const id = v.getUint32(0, true), part = v.getUint16(4, true), parts = v.getUint16(6, true);
    if (!id || id < this.next || part >= parts || parts > 1024) return;
    if (this.parts.size >= 8 && !this.parts.has(id)) {
      this.parts.clear();
      this.waiting = true;
    }
    let p = this.parts.get(id);
    if (!p) {
      p = {fragments: Array(parts), count: 0, len: 0};
      this.parts.set(id, p);
      this.repair();
    }
    if (p.chunk || p.fragments.length !== parts || p.fragments[part]) return;
    p.fragments[part] = data.slice(8);
    p.len += data.length - 8;
    if (++p.count !== parts) return;
    this.parts.delete(id);
    const bytes = new Uint8Array(p.len);
    let offset = 0;
    for (const fragment of p.fragments) { bytes.set(fragment, offset); offset += fragment.length; }
    const h = new DataView(bytes.buffer);
    if (p.len < 24 || h.getUint32(8, true) !== this.mode) return;
    const key = h.getUint32(16, true), mask = h.getUint32(20, true);
    const cols = Math.ceil(this.canvas.width / 16), rows = Math.ceil(this.canvas.height / 16);
    if (key > 1 || mask + 24 >= p.len || h.getUint16(12, true) !== cols || h.getUint16(14, true) !== rows ||
        ((key || mask) && mask !== Math.ceil(cols * rows / 8))) return;
    // A later picture can finish first. Queue the complete chunk until its
    // predecessor arrives, or skip the gap at the next independent picture.
    this.parts.set(id, {chunk: new EncodedVideoChunk({
      type: key ? "key" : "delta", timestamp: id * 33333, data: bytes.subarray(24 + mask)
    })});
    if (key) {
      this.waiting = false;
      this.next = id;
      for (const old of this.parts.keys()) if (old < id) this.parts.delete(old);
    }
    while (!this.waiting && this.parts.get(this.next)?.chunk) {
      if (this.decoder.decodeQueueSize > 6) {
        this.parts.clear();
        this.waiting = true;
        return;
      }
      this.decoder.decode(this.parts.get(this.next).chunk);
      this.parts.delete(this.next++);
    }
    if (!this.waiting && !this.parts.size) {
      clearTimeout(this.timer);
      this.timer = null;
    }
  }

  close() {
    this.closed = true;
    clearTimeout(this.timer);
    this.parts.clear();
    if (this.decoder.state !== "closed") this.decoder.close();
  }
}

export class Screen {
  constructor(canvas, pointer, size, keyframe, fail, shown, waiting) {
    this.canvas = canvas;
    this.pointer = pointer;
    this.size = size;
    this.keyframe = keyframe;
    this.fail = fail;
    this.waiting = waiting;
    this.shown = () => {
      if (this.ready) return;
      this.ready = true;
      this.move();
      shown();
    };
    this.cursor = new ImageData(64, 64);
    this.reset();
    new ResizeObserver(() => this.resize()).observe(canvas.parentElement);
  }

  resetPicture() {
    this.tiles?.close();
    this.video?.close();
    this.tiles = this.video = null;
    this.mode = 0;
    this.ready = false;
  }

  reset() {
    this.resetPicture();
    this.visible = false;
    this.pointer.hidden = true;
    this.canvas.width = this.canvas.height = 1;
    this.size.textContent = "";
    this.x = this.y = this.hotX = this.hotY = this.mask = this.cursorID = 0;
    this.lastPosition = 0n;
  }

  resize() {
    if (!this.mode) return;
    const c = this.canvas, area = c.parentElement;
    const scale = Math.min(area.clientWidth / c.width, area.clientHeight / c.height);
    c.style.width = `${c.width * scale}px`;
    c.style.height = `${c.height * scale}px`;
    this.move();
  }

  move() {
    this.pointer.hidden = !this.ready || !this.visible || !this.lastPosition ||
      this.x < 0 || this.y < 0 || this.x >= this.canvas.width || this.y >= this.canvas.height;
    if (this.pointer.hidden) return;
    const c = this.canvas, scale = c.clientWidth / c.width;
    this.pointer.style.width = `${64 * scale}px`;
    this.pointer.style.left = `${c.offsetLeft + (this.x - this.hotX) * scale}px`;
    this.pointer.style.top = `${c.offsetTop + (this.y - this.hotY) * scale}px`;
  }

  shape(v, data) {
    const id = v.getUint32(0, true), offset = v.getUint16(8, true);
    if (id !== this.cursorID) { this.cursorID = id; this.mask = 0; }
    if (!v.getUint16(10, true)) { this.visible = false; this.move(); return; }
    for (let i = 0; i < 1024; i++) {
      this.cursor.data[offset + i] = data[12 + (i & 1 ? i : i ^ 2)];
    }
    this.mask |= 1 << (offset / 1024);
    if (this.mask === 65535) {
      this.hotX = v.getUint16(4, true);
      this.hotY = v.getUint16(6, true);
      this.pointer.getContext("2d").putImageData(this.cursor, 0, 0);
      this.visible = true;
      this.move();
    }
  }

  receive(buffer, hdmi) {
    const batch = new DataView(buffer);
    for (let start = 0; start < buffer.byteLength;) {
      const len = batch.getUint16(start, true);
      const type = batch.getUint8(start + 2), number = batch.getBigUint64(start + 3, true);
      const data = new Uint8Array(buffer, start + 11, len - 9);
      const v = new DataView(buffer, start + 11, len - 9);
      start += 2 + len;
      if (type === 18) {
        // Cursor shape and position have lifetimes independent of the mode.
        if (this.ready) this.waiting();
        this.resetPicture();
        this.mode = v.getUint32(0, true);
        const w = v.getUint16(4, true), h = v.getUint16(6, true);
        if (!w || !h || w > 8192 || h > 8192 || w * h > 16777216) throw new Error("Display too large for this browser.");
        this.canvas.width = w;
        this.canvas.height = h;
        this.size.textContent = `${w} × ${h}`;
        this.resize();
        if (hdmi) this.video = new HDMI(this.canvas, this.mode, this.keyframe, this.fail, this.shown);
      } else if (type === 16 && this.mode) {
        this.tiles ??= new Tiles(this.canvas, this.canvas.width, this.canvas.height, this.shown);
        this.tiles.apply(number, data);
      } else if (type === 19) {
        this.shape(v, data);
      } else if (type === 20 && data.length === 8 && number > this.lastPosition) {
        this.lastPosition = number;
        this.x = v.getInt32(0, true);
        this.y = v.getInt32(4, true);
        this.move();
      } else if (type === 22 && this.video) {
        this.video.apply(v, data);
      }
    }
  }
}
