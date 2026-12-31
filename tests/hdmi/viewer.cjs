// End-to-end WebCodecs test. No replacement decoder or synthetic JS frames.
const {webkit} = require("playwright-core");
const assert = require("node:assert/strict");
const {spawn} = require("node:child_process");
const {once} = require("node:events");
const {readFileSync, mkdtempSync, rmSync} = require("node:fs");
const {tmpdir} = require("node:os");
const {join} = require("node:path");
const {createInterface} = require("node:readline");
const dgram = require("node:dgram");

const [laptop, guest] = readFileSync(0,"utf8").trim().split("\n").map(link => new URL(link));
const port = Number(laptop.port);
const dir = mkdtempSync(join(tmpdir(),"vein-hdmi-"));
const proxy = dgram.createSocket("udp4");
const helpers = [], errors = [];
let browser, peer, requests = 0, dropped = 0;

async function open(name, invitation) {
  const p = spawn(process.env.VEIN_VIEWER, ["--no-open"], {
    env:{...process.env, HOME:dir, XDG_CONFIG_HOME:join(dir,name)}, stdio:["ignore","pipe","inherit"]
  });
  helpers.push(p);
  const [url] = await once(createInterface({input:p.stdout}), "line");
  const page = await browser.newPage();
  page.setDefaultTimeout(9000);
  page.on("pageerror", e => errors.push(e));
  await page.goto(url);
  assert(await page.evaluate(async () => (await import("/decoder.js")).canDecodeHDMI()),
    "Install WebKit with GStreamer HEVC parsing and decoding support");
  await page.click("#add");
  await page.fill("#link",invitation.href);
  await page.click("#accept");
  await page.getByText("Pair and connect",{exact:true}).click();
  return page;
}

async function picture(page, channel) {
  await page.waitForFunction(channel => {
    const c = document.getElementById("picture");
    if (c.width !== 640 || c.height !== 360 || !document.getElementById("overlay").hidden) return false;
    const rgb = c.getContext("2d").getImageData(32,32,1,1).data;
    return rgb[channel] > 200 && rgb[2-channel] < 50;
  }, channel);
}

async function test() {
  assert(laptop.hostname === "127.0.0.1" && guest.host === laptop.host && port);
  proxy.bind(0,"127.0.0.1");
  await once(proxy,"listening");
  // Drop the initial video and the first repair request. A second request
  // must arrive even with no video fragments in the browser.
  proxy.on("message",(data,from) => {
    if (from.port === port) {
      if (data[0] === 22 && requests < 2) { dropped++; return; }
      proxy.send(data,peer,"127.0.0.1");
    } else {
      peer = from.port;
      if (data[0] === 36 && ++requests === 1) return;
      proxy.send(data,port,"127.0.0.1");
    }
  });
  laptop.port = String(proxy.address().port);
  browser = await webkit.launch({executablePath: process.env.WEBKIT_PATH});
  const a = await open("laptop",laptop);
  await picture(a,0);
  assert(dropped > 1 && requests >= 2);
  await picture(a,2);
  assert.match(await a.textContent("#access"),/^Control/);
  await a.locator("#picture").press("a");
  const b = await open("guest",guest);
  await Promise.all([picture(a,0),picture(b,0)]);
  await Promise.all([picture(a,2),picture(b,2)]);
  assert.match(await b.textContent("#access"),/^View only/);
  assert(await b.locator("#watch").isHidden());
  await b.click("#leave");
  await b.getByRole("button",{name:"View",exact:true}).waitFor();
  await b.reload();
  await b.getByRole("button",{name:"View",exact:true}).click();
  await picture(b,2);
  assert.match(await b.textContent("#access"),/^View only/);
  await b.click("#leave");
  await a.click("#leave");
  await a.getByRole("button",{name:"Connect",exact:true}).waitFor();
  assert.deepEqual(errors,[]);
  console.log(`WebKit ${browser.version()}: HEVC key and predicted pixels, ${dropped} lost packets, shared viewing and saved reconnect passed.`);
}

test().catch(e => { console.error(e); process.exitCode = 1; }).finally(async () => {
  proxy.close();
  if (browser) await browser.close();
  for (const p of helpers) p.kill();
  rmSync(dir,{recursive:true,force:true});
});
