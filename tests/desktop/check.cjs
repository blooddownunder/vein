"use strict";
// Runs inside the disposable guest. Each viewer gets its own saved devices.
const {once} = require("node:events");
const fs = require("node:fs");
const {spawn} = require("node:child_process");
const {createInterface} = require("node:readline");
const assert = require("node:assert/strict");
const {setTimeout: delay} = require("node:timers/promises");
const playwright = require("playwright-core");
const engine = process.argv[2];
const family = fs.readFileSync("/run/vein-family", "utf8").trim();
const version = fs.readFileSync("/opt/test/VERSION", "utf8").trim();
assert.ok(["chromium","firefox"].includes(engine));
const folder = "status-" + engine;
const addr = family === "ipv6" ? "[fd00:314::45]:4900" : "192.168.100.45:4900";
let b;
const pages = [], errors = [], helpers = new Map();
async function desk(step) {
  const f = `${folder}/${step}`;
  fs.writeFileSync(f,"");
  for (let n = 0; n < 200; ++n) {
    if (fs.existsSync(f+".ack")) return;
    await delay(50);
  }
  throw new Error("Desktop action timed out: "+step);
}
async function launch(name) {
  const exe = name === "primary" ? "/usr/bin/vein-viewer" : "/home/laptop/.local/bin/vein-viewer";
  const p = spawn(exe,["--no-open"],{env:{...process.env,XDG_CONFIG_HOME:`/home/laptop/${folder}/${name}-config`},stdio:["ignore","pipe","inherit"]});
  const lines = createInterface({input:p.stdout});
  const first = Promise.race([once(lines,"line").then(([l])=>l),once(p,"exit").then(()=>{throw new Error("Viewer exited")})]);
  const page = await b.newPage({viewport:name==="primary"?{width:390,height:844}:{width:1280,height:800}});
  pages.push(page);
  helpers.set(page,p);
  page.setDefaultTimeout(8500);
  page.on("pageerror",e=>{errors.push(e.message); console.error(e.message)});
  await page.goto(await first);
  await page.waitForFunction(()=>!document.querySelector("#add").disabled);
  assert.ok((await page.textContent("#version")).includes(version));
  return page;
}
async function text(page,id,part) {
  await page.waitForFunction(([id,part])=>document.getElementById(id).textContent.includes(part), [id,part]);
}
async function find(p) {
  const start=performance.now();
  await p.click("#find");
  await p.waitForSelector("#nearby .row");
  const entries = await p.locator("#nearby .row").allTextContents();
  console.log(engine, "discovery", entries, Math.round(performance.now()-start), "ms");
  assert.equal(entries.length,1);
  for (const value of ["office-desk",version,addr]) assert.ok(entries[0].includes(value));
}
async function pair(p,name) {
  if (name==="primary") {
    await find(p);
    await p.locator("#nearby").getByText("Pair",{exact:true}).click();
  } else await p.click("#add");
  const link = fs.readFileSync(name,"utf8").trim();
  fs.unlinkSync(name);
  await p.fill("#link",link);
  await p.click("#accept");
  const accept = p.getByText("Pair and connect",{exact:true});
  await accept.waitFor();
  await text(p, "hint",addr);
  await text(p,"hint",name==="observer"?"View only":"Remote control");
  assert.equal(await p.textContent("#invalid"),"");
  const start = performance.now();
  await accept.click();
  return start;
}
async function picture(p,control,w=800,h=600) {
  await text(p,"access",`${control?"Control":"View only"} · Server ${version}`);
  await p.waitForFunction(([w,h])=>{
    const c=document.getElementById("picture");
    if (c.width!==w || c.height!==h || !document.getElementById("overlay").hidden) return false;
    const px=c.getContext("2d").getImageData(0,0,w,h).data;
    let count=0;
    for(let i=0;i<px.length;i+=4) if(px[i]!==22 || px[i+1]!==61 || px[i+2]!==133) if(++count>1024) return false;
    return true;
  },[w,h]);
}
async function exact(step,...screens) {
  await desk(step);
  const truth=fs.readFileSync(`/run/${engine}-${step}.rgb`,"utf8").trim();
  await Promise.all(screens.map(p=>p.waitForFunction(async hash=>{
    const c=document.getElementById("picture"), raw=c.getContext("2d").getImageData(0,0,c.width,c.height).data;
    const rgb=new Uint8Array(c.width*c.height*3);
    for(let i=0,j=0;i<raw.length;i+=4) {rgb[j++]=raw[i];rgb[j++]=raw[i+1];rgb[j++]=raw[i+2];}
    const digest=await crypto.subtle.digest("SHA-256",rgb);
    return [...new Uint8Array(digest)].map(b=>b.toString(16).padStart(2,"0")).join("")===hash;
  },truth,{polling:160})));
}
async function input(p) {
  await p.bringToFront();
  await p.click("#picture",{position:{x:125,y:105}});
  await p.keyboard.press("F8");
}
async function close(p) {
  await p.click("#leave");
  await p.waitForSelector("#saved .row");
  await p.close();
  helpers.get(p).kill();
}
async function run() {
  const exe = engine==="chromium"?"/opt/test/chromium/chrome-headless-shell":"/opt/test/firefox/firefox";
  b=await playwright[engine].launch({executablePath:exe,timeout:11500});
  console.log(engine,b.version());
  let [a,l,v]=await Promise.all(["primary","second","observer"].map(launch));
  const first=await pair(a,"primary");
  await picture(a,true);
  console.log(engine,"QR confirmation to full picture:",Math.round(performance.now()-first),"ms");
  await exact("first",a);
  await pair(l,"second");
  await text(l,"phase","In use");
  await l.click("#join");
  await picture(l,false);
  await pair(v,"observer");
  await picture(v,false);
  assert.ok(await v.locator("#watch").isHidden());
  await input(v);
  await input(l);
  await exact("viewing",a,l,v);
  await input(a);
  await desk("typed");
  await Promise.all([picture(a,true,1024,768),picture(l,false,1024,768),picture(v,false,1024,768)]);
  await exact("larger",a,l,v);
  await desk("resized");
  await Promise.all([picture(a,true),picture(l,false),picture(v,false)]);
  await exact("original",a,l,v);
  await l.click("#watch");
  await text(l,"phase","In use");
  await l.click("#take");
  await text(a,"phase","Control moved");
  await a.click("#join");
  await Promise.all([picture(a,false),picture(l,true),picture(v,false)]);
  await input(l);
  await desk("handed");
  console.log(engine,"three independent pairings, exact pixels before and after two resizes, keyboard, pointer, watch and takeover passed");
  await desk("revoked");
  await text(a,"phase","Access ended");
  await a.click("#close");
  await a.waitForSelector("#saved .row");
  await a.close();
  helpers.get(a).kill();
  await picture(v,false);
  await close(v);
  await close(l);
  l=await launch("second");
  const saved = l.locator("#saved").getByText("Connect",{exact:true});
  await saved.waitFor();
  const start = performance.now();
  await saved.click();
  await picture(l,true);
  console.log(engine,"one click to full picture in a new viewer process:",Math.round(performance.now()-start),"ms");
  await exact("saved",l);
  await input(l);
  await desk("reconnected");
  await close(l);
  await desk("restart");
  l=await launch("second");
  await find(l);
  await l.locator("#nearby").getByText("Connect saved",{exact:true}).click();
  await picture(l,true);
  v=await launch("observer");
  await v.locator("#saved").getByText("View",{exact:true}).click();
  await picture(v,false);
  const idle=family==="ipv4"?700:1450;
  console.log(engine, "disconnecting after",idle,"ms idle");
  await delay(idle);
  await desk("offline");
  await Promise.all([text(l,"phase","Connection lost"),text(v,"phase","Connection lost")]);
  await desk("online");
  await Promise.all([picture(l,true),picture(v,false)]);
  await exact("restored",l,v);
  await input(l);
  await desk("finish");
  await close(l);
  await close(v);
  assert.deepEqual(errors,[]);
  console.log(engine,"revocation, service restart, nearby saved display, dropped link, automatic reconnect with independent permissions and input passed");
}
run().catch(async e=>{
  console.error(String(e.stack || e).replace(/vein:\/\/\S+|#[-_a-zA-Z0-9]{20,}/g, "[redacted]"));
  for (const p of pages) if (!p.isClosed()) {
    console.log(await p.evaluate(()=>{
      const c=document.getElementById("picture");
      const px=c.getContext("2d").getImageData(0,0,c.width,c.height).data;
      const colors=new Map();
      for(let i=0;i<px.length;i+=4) {
        const color=(px[i]<<16|px[i+1]<<8|px[i+2]).toString(16);
        colors.set(color,(colors.get(color)||0)+1);
      }
      return JSON.stringify({...Object.fromEntries(["nearby","phase","access","size","detail","message"].map(id=>[id,document.getElementById(id).textContent])),
         hidden:document.getElementById("overlay").hidden,colors:[...colors.entries()].sort((a,b)=>b[1]-a[1]).slice(0,5)});
    }).catch(()=>{}));
  }
  process.exitCode=1;
}).finally(async ()=>{
  for(const p of helpers.values()) p.kill();
  await b?.close();
});
