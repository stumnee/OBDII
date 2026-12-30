#pragma once
// Single-page UI served from flash at http://192.168.4.1/

static const char kIndexHtml[] = R"HTML(<!doctype html>
<html lang="en"><head>
<meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>OBD Scanner</title>
<style>
:root{--bg:#f5f5f2;--card:#fff;--ink:#1d1d1b;--mute:#6b6b66;--line:#e2e2dc;--acc:#c8102e;--ok:#1f7a3a;--warn:#b35c00}
@media(prefers-color-scheme:dark){:root{--bg:#141413;--card:#1e1e1c;--ink:#ecece8;--mute:#9a9a93;--line:#2e2e2b;--acc:#ff5468;--ok:#5cc47e;--warn:#f0a040}}
*{box-sizing:border-box}body{margin:0;background:var(--bg);color:var(--ink);font:15px/1.45 system-ui,sans-serif}
main{max-width:720px;margin:0 auto;padding:16px}
h1{font-size:20px;margin:4px 0}.mute{color:var(--mute);font-size:13px}
.card{background:var(--card);border:1px solid var(--line);border-radius:12px;padding:14px;margin:12px 0}
.row{display:flex;flex-wrap:wrap;gap:8px}
button{font:inherit;padding:10px 14px;border-radius:9px;border:1px solid var(--line);background:var(--card);color:var(--ink);cursor:pointer}
button.primary{background:var(--acc);border-color:var(--acc);color:#fff}button:disabled{opacity:.5}
h2{font-size:15px;margin:0 0 8px}
.code{font:600 16px ui-monospace,monospace}.sec{margin:10px 0;padding-top:8px;border-top:1px solid var(--line)}
.sec:first-child{border-top:0;padding-top:0}.err{color:var(--warn)}.none{color:var(--ok)}
table{width:100%;border-collapse:collapse}td{padding:6px 4px;border-bottom:1px solid var(--line)}td.v{text-align:right;font:600 15px ui-monospace,monospace}
input{font:14px ui-monospace,monospace;padding:8px;border-radius:8px;border:1px solid var(--line);background:var(--bg);color:var(--ink);width:7em}
input.wide{flex:1;min-width:10em}pre{white-space:pre-wrap;word-break:break-all;font:13px ui-monospace,monospace;margin:8px 0 0}
</style></head><body><main>
<h1>OBD Scanner</h1><div class="mute" id="bus">CAN: …</div>

<div class="card"><div class="row">
<button class="primary" onclick="readCodes()">Read codes</button>
<button onclick="scan(false)">Scan modules</button>
<button onclick="scan(true)">Scan body modules (~20 s)</button>
<button onclick="vin()">VIN</button>
<button onclick="clearCodes()">Clear codes</button>
</div><div id="msg" class="mute" style="margin-top:8px"></div></div>

<div class="card" id="ecuCard" hidden><h2>Modules found</h2><div id="ecus"></div></div>
<div class="card" id="dtcCard" hidden><h2>Trouble codes</h2><div id="dtcs"></div></div>

<div class="card"><div class="row" style="justify-content:space-between;align-items:center">
<h2 style="margin:0">Live data</h2><button id="liveBtn" onclick="toggleLive()">Start</button></div>
<table id="live"></table></div>

<div class="card"><h2>Raw request</h2>
<div class="row"><input id="rtx" placeholder="tx 7E0"><input id="rext" placeholder="ext (opt)">
<input id="rdata" class="wide" placeholder="hex e.g. 0902"><button onclick="raw()">Send</button></div>
<div class="mute">Response ID is tx+8. Read-only services are safe; avoid 11, 2E, 31, 34-37.</div>
<pre id="rout"></pre></div>
</main><script>
const $=id=>document.getElementById(id);
const el=(t,c,x)=>{const e=document.createElement(t);if(c)e.className=c;if(x!=null)e.textContent=x;return e};
let busy=false;
async function api(p,o){const r=await fetch(p,o);const j=await r.json();if(!r.ok)throw new Error(j.error||r.status);return j}
async function run(label,fn){if(busy)return;busy=true;$('msg').textContent=label+'…';
 document.querySelectorAll('button').forEach(b=>b.disabled=true);
 try{$('msg').textContent=(await fn())||''}catch(e){$('msg').textContent='Error: '+e.message}
 busy=false;document.querySelectorAll('button').forEach(b=>b.disabled=false)}
function showEcus(j){const c=$('ecus');c.replaceChildren();$('ecuCard').hidden=false;
 if(!j.ecus.length)c.append(el('div','err','No modules answered. Ignition on? Wiring?'));
 j.ecus.forEach(e=>{const d=el('div');d.append(el('span','code',e.addr+' '),el('span','',e.name));c.append(d)});
 if(j.obd.length)c.append(el('div','mute','OBD2 responders: '+j.obd.join(', ')))}
function scan(body){run(body?'Scanning body modules':'Scanning',async()=>showEcus(await api('/api/scan'+(body?'?body=1':''))))}
function readCodes(){run('Reading codes',async()=>{const j=await api('/api/dtcs');const c=$('dtcs');c.replaceChildren();$('dtcCard').hidden=false;
 j.sections.forEach(s=>{const d=el('div','sec');d.append(el('div','',s.title),el('div','mute',s.sub));
  if(s.err)d.append(el('div','err',s.err));else if(!s.codes.length)d.append(el('div','none','No codes'));
  s.codes.forEach(x=>{const r=el('div');r.append(el('span','code',x.c+' '),el('span','mute',x.n));d.append(r)});c.append(d)})})}
function clearCodes(){if(!confirm('Clear all trouble codes? Engine OFF, ignition ON. This also resets readiness monitors.'))return;
 run('Clearing',async()=>{const j=await api('/api/clear',{method:'POST'});$('dtcCard').hidden=false;const c=$('dtcs');c.replaceChildren();
  j.results.forEach(r=>c.append(el('div',r.ok?'none':'err',r.name+': '+r.msg)))})}
function vin(){run('Reading VIN',async()=>'VIN: '+(await api('/api/vin')).vin)}
let liveTimer=null;
async function liveTick(){if(busy)return;try{const j=await api('/api/live');const t=$('live');t.replaceChildren();
 if(!j.values.length){const r=el('tr');r.append(el('td','err','No live data (engine ECU not answering?)'));t.append(r)}
 j.values.forEach(v=>{const r=el('tr');r.append(el('td','',v.name),el('td','v',v.value+' '+v.unit));t.append(r)})}catch(e){}}
function toggleLive(){if(liveTimer){clearInterval(liveTimer);liveTimer=null;$('liveBtn').textContent='Start';return}
 liveTick();liveTimer=setInterval(liveTick,1000);$('liveBtn').textContent='Stop'}
function raw(){run('Sending',async()=>{const q=new URLSearchParams({tx:$('rtx').value,ext:$('rext').value,data:$('rdata').value});
 const j=await api('/api/raw?'+q);$('rout').textContent=j.error?('Error: '+j.error):j.hex})}
async function bus(){try{$('bus').textContent='CAN: '+(await api('/api/status')).can}catch(e){}}
bus();setInterval(bus,3000);
</script></body></html>)HTML";
