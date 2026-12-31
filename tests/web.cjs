// Run after building codec, qemu, access and web. Only synthetic pixels and
// disposable, loopback-only device stores are used.
const playwright = require("playwright-core");
const assert = require("node:assert/strict");
const {spawn, execFileSync} = require("node:child_process");
const {existsSync, mkdtempSync, rmSync, readFileSync, readdirSync, writeFileSync} = require("node:fs");
const {tmpdir} = require("node:os");
const {join} = require("node:path");
const {once} = require("node:events");
const dgram = require("node:dgram");
const readline = require("node:readline");
const engine = process.env.VEIN_BROWSER || "chromium";
assert(["chromium", "firefox", "webkit"].includes(engine), "Unknown VEIN_BROWSER");
const dir = mkdtempSync(join(tmpdir(), "vein-web-"));
const children = [], problems = [];
const helpers = new WeakMap();
let browser;

function run(name, args, config) {
  const p = spawn(`build/${name}`, args, {
    env: {...process.env, HOME:dir, XDG_CONFIG_HOME: config || dir},
    stdio:["pipe","pipe","inherit"]
  });
  children.push(p);
  return p;
}
function first(p) {
  const lines = readline.createInterface({input:p.stdout});
  return Promise.race([once(lines,"line").then(([line]) => line),
    once(p,"exit").then(() => { throw new Error("process exited before ready"); })]);
}
function manage(...args) {
  return execFileSync("build/veind",["--devices",dir,...args],{encoding:"utf8"}).trim();
}
async function open(name, interruptDecoder = false) {
  const p = run("vein-viewer",["--no-open"],join(dir,name));
  const page = await browser.newPage();
  helpers.set(page,p);
  page.on("pageerror", e => { console.error(e.message); problems.push(e); });
  page.on("console", e => { if (e.type() === "error") console.error(e.text().slice(0,120)); });
  page.setDefaultTimeout(9000);
  if (interruptDecoder) {
    await page.addInitScript(() => {
      const fetch = window.fetch;
      window.decoderRequests = 0;
      window.fetch = function(url, options) {
        if (String(url).endsWith("vein.wasm") && ++window.decoderRequests === 1) {
          return Promise.reject(new TypeError("Network changed"));
        }
        return fetch.call(this,url,options);
      };
    });
  }
  await page.goto(await first(p));
  await page.waitForFunction(() => !document.getElementById("add").disabled || !document.getElementById("message").hidden);
  assert.equal(await page.textContent("#message"),"");
  assert(await page.locator("#opening").isHidden());
  if (interruptDecoder) assert.equal(await page.evaluate(() => window.decoderRequests),2);
  return page;
}
async function pair(page, name, port, view=false, key=manage(...(view ? ["--view-only"] : []),"invite",name)) {
  await page.click("#add");
  await page.fill("#link",`vein://127.0.0.1:${port}?name=Lab&invite=${key}&role=${view?"view":"control"}`);
  await page.click("#accept");
  await page.getByText("Pair and connect",{exact:true}).click();
}
// Keep CI off the host's LAN. Substitute only the network announcement, then
// exercise the real helper's link review and saved connection over loopback.
async function nearby(page, port) {
  await page.evaluate(port => {
    const send = WebSocket.prototype.send;
    WebSocket.prototype.send = function(data) {
      if (typeof data !== "string" || !data.startsWith("{") || JSON.parse(data).action !== "nearby") {
        return send.call(this,data);
      }
      WebSocket.prototype.send = send;
      const rows = [
        {name:"Lab",address:`[fd00::1]:${port}`,aliases:[`127.0.0.1:${port}`],version:"0.2.0"},
        {name:"Lab",address:`192.0.2.35:${port}`},
      ];
      this.dispatchEvent(new MessageEvent("message",{data:JSON.stringify({nearby:rows})}));
    };
  },port);
  await page.click("#find");
  const rows = page.locator("#nearby .row");
  assert.equal(await rows.count(),2);
  assert((await rows.first().textContent()).includes(`127.0.0.1:${port}`));
  assert.equal(await rows.last().getByText("Connect saved").count(),0);
  for (const [row, host, mismatch] of [[rows.first(),"127.0.0.1",false],[rows.first(),"[fd00::1]",false],[rows.last(),"127.0.0.1",true]]) {
    await row.getByText("Pair",{exact:true}).click();
    if (!mismatch) await text(page,"hint",`127.0.0.1:${port}`);
    await page.fill("#link",`vein://${host}:${port}?invite=${"aa".repeat(32)}&role=view`);
    await page.click("#accept");
    await page.getByText("Pair and connect",{exact:true}).waitFor();
    assert.equal((await page.textContent("#invalid")).includes("advertised"),mismatch);
    await text(page,"hint",`${host}:${port}`);
    await page.click("#cancel");
  }
  await rows.first().getByText("Connect saved",{exact:true}).click();
}
async function text(page,id,value) {
  await page.waitForFunction(([id,value]) => document.getElementById(id).textContent.includes(value),[id,value]);
}
async function reload(page) {
  assert(await page.evaluate(() => !!sessionStorage.getItem("launch")));
  await page.reload();
  assert(await page.evaluate(() => !!sessionStorage.getItem("launch")), "Viewer lost its launch token on reload");
  await page.waitForFunction(() => !document.getElementById("add").disabled ||
    !document.getElementById("message").hidden);
  assert.equal(await page.textContent("#message"),"");
}
async function pixel(page,rgb,w=640,h=480) {
  await page.waitForFunction(([rgb,w,h]) => {
    const c = document.getElementById("picture");
    if (c.width !== w || c.height !== h || !document.getElementById("overlay").hidden) return false;
    const data = c.getContext("2d").getImageData(0,0,w,h).data;
    for (let y = 0; y < h; y++) for (let x = 0; x < w; x++) {
      const i = (y*w+x)*4;
      if ((data[i]<<16 | data[i+1]<<8 | data[i+2]) !== (rgb ^ ((x%16)*(y%16)))) return false;
    }
    return true;
  },[rgb,w,h]);
}
async function pointer(page,x,y) {
  await page.waitForFunction(([x,y]) => {
    const p = document.getElementById("pointer"), c = document.getElementById("picture");
    const r = p.getBoundingClientRect(), screen = c.getBoundingClientRect(), k = screen.width / c.width;
    const px = p.getContext("2d").getImageData(0,0,1,1).data;
    return !p.hidden && px[0] === 0xdd && px[1] === 0x77 && px[2] === 0x55 &&
      Math.abs(r.x - screen.x - (x-1)*k) < 1.5 && Math.abs(r.y - screen.y - (y-2)*k) < 1.5;
  },[x,y]);
}

async function shareWithPhone(page, server, port) {
  const phone = run("swift/test-session",[port,"--browser"],join(dir,"phone"));
  const exited = once(phone,"exit");
  const lines = readline.createInterface({input:phone.stdout})[Symbol.asyncIterator]();
  async function milestone(step) {
    assert.equal((await lines.next()).value,step);
  }
  const version = readFileSync("VERSION","utf8").trim();
  const invitation = manage("invite","SwiftPhone");
  phone.stdin.write(`${version}\nvein://127.0.0.1:${port}?name=Lab%20%2B%20caf%C3%A9%3B%20A%26B&invite=${invitation}&role=control\n`);
  await milestone("control");
  await pair(page,"WebLaptop",port);
  await text(page,"phase","In use");
  await page.click("#join");
  await pixel(page,0x163d85);
  await page.getByRole("button",{name:"Request control"}).click();
  await text(page,"phase","In use");
  await page.click("#take");
  await text(page,"access","Control");
  await pixel(page,0x163d85);
  phone.stdin.write("take\n");
  await milestone("watching");
  const stopped = once(server,"exit");
  server.kill();
  await stopped;
  server = run("test-display",[port,dir,join(dir,"key")]);
  assert.equal(await first(server),"ready");
  phone.stdin.write("restart\n");
  await milestone("reconnected");
  // The browser must not repeat its earlier takeover on automatic retry.
  await text(page,"phase","Connection lost");
  await text(page,"phase","In use");
  await page.click("#join");
  await pixel(page,0x163d85);
  const id = manage("devices").split("\n").find(r => r.endsWith("SwiftPhone")).slice(0,16);
  manage("revoke",id);
  phone.stdin.end("revoke\n");
  await milestone("revoked");
  assert.equal((await exited)[0],0);
  server.stdin.write("frame 556677\n");
  await pixel(page,0x556677);
  await page.getByRole("button",{name:"Request control"}).click();
  await text(page,"access","Control");
  await pixel(page,0x556677);
  await page.click("#leave");
  await page.getByRole("button",{name:"Connect",exact:true}).waitFor();
  await reload(page);
  await page.getByRole("button",{name:"Connect",exact:true}).click();
  await pixel(page,0x556677);
  await text(page,"access","Control");
  await page.click("#leave");
  console.log(`Swift and ${engine}: independent pairing, watching, takeover, restart without a second takeover, phone revocation and saved laptop reconnect passed.`);
}

// Substitute just the decoder, retaining real chunks, frames, canvas and mode
// handling. tests/hdmi/run.sh also exercises a real WebCodecs HEVC decoder.
async function hdmi(page) {
  await page.evaluate(async () => {
    const {Screen} = await import("/decoder.js");
    const native = window.VideoDecoder;
    const decoders = [], received = [], failures = [];
    window.VideoDecoder = class {
      constructor(callbacks) {
        this.callbacks = callbacks;
        this.decodeQueueSize = 0;
        decoders.push(this);
      }
      configure() { this.state = "configured"; }
      close() { this.state = "closed"; }
      decode(chunk) {
        const data = new Uint8Array(chunk.byteLength);
        chunk.copyTo(data);
        const id = chunk.timestamp / 33333;
        if (this.state !== "configured" || data.length !== 2 || data[0] !== id || data[1] !== 42) throw Error("chunk reassembly");
        received.push(`${chunk.type}:${id}`);
      }
      output(id, color) {
        const c = document.createElement("canvas");
        c.width = c.height = 16;
        const ctx = c.getContext("2d");
        ctx.fillStyle = color;
        ctx.fillRect(0,0,16,16);
        const frame = new VideoFrame(c,{timestamp:id*33333});
        this.callbacks.output(frame);
        if (frame.codedWidth) throw Error("unreleased frame");
      }
      error() { this.close(); this.callbacks.error(); }
    };
    const parent = document.createElement("div"), canvas = document.createElement("canvas");
    parent.append(canvas);
    let shown = 0, waiting = 0, asks = 0, number = 0n;
    const screen = new Screen(canvas, document.createElement("canvas"), document.createElement("span"),
      () => asks++, error => failures.push(error), () => shown++, () => waiting++);
    const send = (kind, body) => {
      const b = new Uint8Array(body.length+11), header = new DataView(b.buffer);
      header.setUint16(0,body.length+9,true);
      header.setUint8(2,kind);
      header.setBigUint64(3,++number,true);
      b.set(body,11);
      screen.receive(b.buffer,true);
    };
    const mode = id => send(18, [id,0,0,0,16,0,16,0,0,0,0,0]);
    const picture = (id, mode, key, part) => {
      const tail = [id,0,0,0,1,0,2,0,42];
      if (part !== 0) { send(22,tail); send(22,tail); }
      if (part !== 1) send(22,[id,0,0,0,0,0,2,0, ...Array(8).fill(0), mode,0,0,0,1,0,1,0,
        +key,0,0,0,+key,0,0,0,...(key ? [1] : []),id]);
    };
    const wait = () => new Promise(resolve => setTimeout(resolve,260));
    try {
      mode(1);
      await wait();
      if (!asks || shown || screen.ready) throw Error("lost initial key did not request repair");
      const initial = asks;
      picture(7,1,true,1);
      picture(8,1,false);
      if (received.length) throw Error("submitted a delta before the key");
      picture(7,1,true,0);
      picture(10,1,false);
      picture(9,1,false);
      picture(9,1,false);
      if (received.join() !== "key:7,delta:8,delta:9,delta:10" || shown) throw Error("picture ordering");
      decoders[0].output(10,"red");
      decoders[0].output(9,"blue");
      if (canvas.getContext("2d").getImageData(0,0,1,1).data[0] !== 255 || shown !== 1) throw Error("old output replaced current picture");
      await wait();
      if (asks !== initial) throw Error("requested repair after successful reordering");
      mode(2);
      decoders[0].error();
      decoders[0].output(11,"red");
      if (shown !== 1 || screen.ready || waiting !== 1 || failures.length) throw Error("old mode crossed resize");
      picture(11,1,true);
      picture(12,2,false);
      picture(65,2,true);
      if (received.length !== 5 || received.at(-1) !== "key:65") throw Error("HDMI mode recovery");
      decoders[1].error();
      decoders[1].output(65,"red");
      if (shown !== 1 || failures.length || decoders.length !== 3) throw Error("asynchronous decode error");
      await wait();
      if (asks === initial) throw Error("failed decode did not request repair");
      picture(66,2,false);
      picture(67,2,true);
      decoders[2].output(67,"green");
      if (!screen.ready || shown !== 2 || received.length !== 6 || received.at(-1) !== "key:67") throw Error("key recovery");
      for (let id=68; id<90; id++) picture(id,2,false,1);
      if (screen.video.parts.size > 8) throw Error("unbounded fragments");
      picture(90,2,true);
      if (received.at(-1) !== "key:90") throw Error("large gap recovery");
      picture(91,2,false,1);
      screen.reset();
      const stopped = asks;
      await wait();
      if (screen.ready || asks !== stopped || decoders.some(d => d.state !== "closed")) throw Error("decoder survived disconnect");
    } finally {
      screen.reset();
      window.VideoDecoder = native;
    }
  });
  console.log("Browser: WebCodecs chunk ordering, late output, lost key, resize, decoder recovery and disconnect passed.");
}

async function test() {
  const s = dgram.createSocket("udp4");
  s.bind(0,"127.0.0.1");
  await once(s,"listening");
  const port = String(s.address().port);
  s.unref();
  execFileSync("build/veind",["--genkey",join(dir,"key")]);
  browser = await playwright[engine].launch({
    executablePath: process.env.BROWSER_PATH || (engine === "chromium" ? process.env.CHROME_PATH : undefined)
  });
  console.log(`Testing ${engine} ${browser.version()}`);
  const a = await open("a",true);
  await hdmi(a);
  await a.click("#add");
  await a.fill("#link","vein://other:4900?invite=incomplete");
  await a.click("#accept");
  await text(a,"invalid","complete private");
  await a.click("#cancel");
  // A missing HEVC decoder should leave the invitation usable on another
  // device. Refuse before enrolling or sending anything to the board.
  await a.evaluate(() => { window.savedDecoder = window.VideoDecoder; window.VideoDecoder = undefined; });
  await a.click("#add");
  await a.fill("#link",`vein://127.0.0.1:${port}?name=NanoKVM&invite=${"ab".repeat(32)}&role=view&video=hevc`);
  await a.click("#accept");
  await a.getByText("Pair and connect",{exact:true}).click();
  await text(a,"invalid","HEVC support");
  await a.click("#cancel");
  await a.evaluate(() => { window.VideoDecoder = window.savedDecoder; delete window.savedDecoder; });
  assert.equal(await a.locator("#saved .row").count(),0);
  assert.equal(readdirSync(join(dir,"a","Vein Remote","viewer")).length,0);
  const token = manage("invite","Laptop");
  // Cancel during the handshake. Re-pasting this same link must resume the
  // original device key, and work on either side of an interrupted claim.
  const hello = once(s,"message");
  await pair(a,"Laptop",port,false,token);
  await hello;
  await a.click("#leave");
  await a.getByText("Finish pairing",{exact:true}).waitFor({timeout:1500});
  const folder = join(dir,"a","Vein Remote","viewer");
  const path = join(folder,readdirSync(folder)[0]);
  const pending = JSON.parse(readFileSync(path));
  assert(pending.pending && pending.invite === token);
  await new Promise(resolve => s.close(resolve));
  let server = run("test-display",[port,dir,join(dir,"key")]);
  assert.equal(await first(server),"ready");
  let output = "";
  server.stdout.on("data", b => output += b);
  await pair(a,"Laptop",port,false,token);
  await text(a,"access","Control");
  await pixel(a,0x163d85);
  await pointer(a,123,145);
  const record = JSON.parse(readFileSync(path));
  assert(!record.pending && !record.invite && record.key === pending.key);
  await a.click("#leave");
  await a.getByRole("button",{name:"Connect",exact:true}).waitFor();
  writeFileSync(path,JSON.stringify(pending));
  await reload(a);
  await a.getByText("Finish pairing",{exact:true}).click();
  await pixel(a,0x163d85);
  await a.locator("#picture").press("s");
  const b = await open("b");
  // Delay real screen data while allowing mode, cursor and access messages
  // through. The viewer must wait for pixels again after a resolution change.
  const relay = dgram.createSocket("udp4");
  relay.bind(0,"127.0.0.1");
  await once(relay,"listening");
  relay.unref();
  let hold = true, peer, outage;
  relay.on("message",(msg,from) => {
    // A quiet desktop sends one heartbeat per second. The viewer can
    // still send several acknowledgements after the last one it received.
    if (outage && (from.port === Number(port) || performance.now() - outage >= 700)) return;
    if (from.port === Number(port)) {
      if (!hold || msg[0] !== 16) relay.send(msg,peer,"127.0.0.1");
    } else {
      peer = from.port;
      relay.send(msg,Number(port),"127.0.0.1");
    }
  });
  await pair(b,"Browser",relay.address().port);
  await text(b,"phase","In use");
  await b.click("#join");
  await text(b,"access","View only");
  await text(b,"size","640 × 480");
  assert.equal(await b.locator("#overlay").isVisible(),true);
  assert.equal(await b.locator("#pointer").isHidden(),true);
  hold = false;
  await pixel(b,0x163d85);
  await pointer(b,123,145);
  // Fill all three viewer slots. A manual fourth connection should explain
  // the limit and still save the pairing. A reconnect should wait for its
  // own previous session to expire without disturbing anybody else.
  const [c,d,e] = await Promise.all(["c","d","e"].map(name => open(name)));
  await Promise.all([pair(d,"Viewer 2",port,true),pair(e,"Viewer 3",port,true)]);
  await Promise.all([pixel(d,0x163d85),pixel(e,0x163d85)]);
  await pair(c,"Guest",port,true);
  await text(c,"phase","Viewer limit reached");
  assert(await c.locator("#take").isHidden());
  await c.click("#close");
  await c.getByRole("button",{name:"View",exact:true}).waitFor();
  outage = performance.now();
  await text(b,"phase","Connection lost");
  outage = null;
  await text(b,"access","View only");
  await pixel(b,0x163d85);
  server.stdin.write("frame 384f7d\n");
  await Promise.all([a,b,d,e].map(p => pixel(p,0x384f7d)));
  await text(a,"access","Control");
  for (const p of [d,e]) {
    await text(p,"access","View only");
    await p.click("#leave");
    await p.waitForSelector("#saved .row");
    await p.close();
    helpers.get(p).kill();
  }
  console.log("Browser: recovered a full viewer slot and preserved control and the other viewers.");
  await b.locator("#picture").press("d");
  server.stdin.write("pointer 83 59\nresize 507 365 59a183\n");
  await Promise.all([pixel(a,0x59a183,507,365),pixel(b,0x59a183,507,365)]);
  await b.setViewportSize({width:820,height:542});
  await Promise.all([pointer(a,83,59),pointer(b,83,59)]);
  await b.locator("#picture").click({button:"middle"});
  server.stdin.write("frame af6126\n");
  await Promise.all([pixel(a,0xaf6126),pixel(b,0xaf6126)]);
  await b.getByRole("button",{name:"Request control"}).click();
  await text(b,"phase","In use");
  await b.click("#take");
  await text(a,"phase","Control moved");
  await text(b,"access","Control");
  await pixel(b,0xaf6126);
  await b.locator("#picture").press("g");
  await b.locator("#picture").hover();
  await b.mouse.down({button:"left"});
  await b.mouse.down({button:"right"});
  await b.mouse.up({button:"left"});
  await b.mouse.up({button:"right"});
  await b.keyboard.down("Shift");
  await b.mouse.down({button:"middle"});
  hold = true;
  server.stdin.write("resize 520 384 718391\n");
  await text(b,"size","520 × 384");
  assert.equal(await b.locator("#overlay").isVisible(),true);
  assert.equal(await b.locator("#pointer").isHidden(),true);
  await b.locator("#picture").press("d");
  await b.mouse.up({button:"middle"});
  await b.keyboard.up("Shift");
  hold = false;
  await pixel(b,0x718391,520,384);
  server.stdin.write("frame af6126\n");
  await pixel(b,0xaf6126);
  // Keep the server alive and drop the link between heartbeats, including
  // the client's goodbye. The old controller must expire before auto-retry.
  outage = performance.now();
  await text(b,"phase","Connection lost");
  outage = null;
  await text(b,"access","Control");
  await pixel(b,0xaf6126);
  console.log("Browser: recovered control after an idle network outage without a takeover.");
  await a.click("#join");
  await pixel(a,0xaf6126);
  const id = manage("devices").split("\n").find(r=>r.endsWith("Browser")).slice(0,16);
  manage("revoke",id);
  await text(b,"phase","Access ended");
  relay.close();
  await a.click("#leave");
  await nearby(a,port);
  await text(a,"access","Control");
  await pixel(a,0xaf6126);
  await a.click("#watch");
  await text(a,"access","View only");
  await a.click("#watch");
  await text(a,"access","Control");
  // The guest whose first attempt met the limit needs no new invitation.
  await reload(c);
  await c.getByRole("button",{name:"View",exact:true}).click();
  await text(c,"access","View only");
  await pixel(c,0xaf6126);
  assert(await c.locator("#watch").isHidden());
  assert.match(output,/key 31 1/);
  assert.match(output,/key 34 1/);
  assert.match(output,/key 272 1\nkey 273 1\nkey 272 0\nkey 273 0/);
  assert.match(output,/key 42 1\nkey 274 1\nkey 42 0\nkey 274 0/);
  assert.equal(output.match(/key 274 /g)?.length,2);
  assert.doesNotMatch(output,/key 32/);
  // Lose a server without a clean disconnect. Both clients must recover
  // without rescanning, and the guest must stay read-only.
  const exit = once(server,"exit");
  server.kill();
  await exit;
  server = run("test-display",[port,dir,join(dir,"key")]);
  assert.equal(await first(server),"ready");
  await Promise.all([pixel(a,0x163d85),pixel(c,0x163d85)]);
  await text(a,"access","Control");
  await text(c,"access","View only");
  assert.equal(readdirSync(folder).length,1);
  assert.equal(JSON.parse(readFileSync(join(folder,readdirSync(folder)[0]))).key,record.key);
  await c.click("#leave");
  await a.locator("#picture").press("Control+Alt+q");
  await a.getByText("Edit",{exact:true}).click();
  await a.fill("#nickname","Office");
  await a.fill("#address","127.0.0.1:65536");
  a.once("dialog", dialog => dialog.accept());
  await a.click("#save");
  await text(a,"edit-error","UDP port");
  assert.equal(JSON.parse(readFileSync(path)).address,record.address);
  const next = dgram.createSocket("udp4");
  next.bind(0,"127.0.0.1");
  await once(next,"listening");
  const moved = String(next.address().port);
  await new Promise(resolve => next.close(resolve));
  await a.fill("#address",`127.0.0.1:${moved}`);
  a.once("dialog", dialog => dialog.dismiss());
  await a.click("#save");
  assert.equal(JSON.parse(readFileSync(path)).address,record.address);
  a.on("dialog", dialog => dialog.accept());
  await a.click("#save");
  await text(a,"saved",`127.0.0.1:${moved}`);
  await text(a,"saved","Office");
  const stopped = once(server,"exit");
  server.kill();
  await stopped;
  server = run("test-display",[moved,dir,join(dir,"key")]);
  assert.equal(await first(server),"ready");
  await reload(a);
  await a.getByRole("button",{name:"Connect",exact:true}).click();
  await pixel(a,0x163d85);
  await text(a,"name","Office");
  assert.equal(JSON.parse(readFileSync(path)).key,record.key);
  await a.click("#leave");
  await a.getByText("Forget",{exact:true}).click();
  await a.waitForSelector("#saved .row",{state:"detached"});
  assert.equal(readdirSync(folder).length,0);
  if (existsSync("build/swift/test-session")) await shareWithPhone(a,server,moved);
  helpers.get(a).kill();
  await text(a,"message","The local viewer is closed");
  assert(await a.locator("#add").isDisabled());
  assert(await a.evaluate(() => sessionStorage.getItem("launch") === null));
  assert.deepEqual(problems,[]);
  console.log("Browser: interrupted pairing, nearby address checks, cancel, 3 devices, exact pixels, delayed pictures on join and resize, pointer, input, watch, takeover, revocation, restart and address change passed.");
}
test().catch(err => {console.error(err);process.exitCode=1;}).finally(async () => {
  if (browser) await browser.close();
  for (const p of children) p.kill();
  rmSync(dir,{recursive:true,force:true});
});
