// =============================================================================
//  The web panel (single page, no external resources — works offline in the
//  setup access point). Served from flash.
// =============================================================================
#pragma once

#include <Arduino.h>

static const char WEB_PAGE[] PROGMEM = R"HTML(<!DOCTYPE html>
<html lang="en"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1,viewport-fit=cover">
<meta name="theme-color" content="#111215" media="(prefers-color-scheme:dark)"><meta name="theme-color" content="#f3f4f6" media="(prefers-color-scheme:light)">
<link rel="icon" href="data:image/svg+xml,%3Csvg xmlns='http://www.w3.org/2000/svg' viewBox='0 0 100 100'%3E%3Ctext y='.9em' font-size='90'%3E📻%3C/text%3E%3C/svg%3E">
<title>ESP32 Webradio Streamer</title>
<style>
:root{--bg:#f3f4f6;--card:#fff;--fg:#1d1f23;--dim:#6b7280;--line:#e2e4e8;--acc:#1a66d9;--acc-fg:#fff;--ok:#18794e;--warn:#a15c00;--bad:#c5221f;--hi:#e8f0fe}
@media(prefers-color-scheme:dark){:root{--bg:#111215;--card:#1b1d21;--fg:#e8eaed;--dim:#9aa0a6;--line:#2d3036;--acc:#8ab4f8;--acc-fg:#0b1a33;--ok:#81c995;--warn:#fdd663;--bad:#f28b82;--hi:#1f2a3d}}
*{box-sizing:border-box}
html{-webkit-text-size-adjust:100%;text-size-adjust:100%}
body{margin:0;background:var(--bg);color:var(--fg);font:15px/1.45 system-ui,-apple-system,Segoe UI,Roboto,sans-serif;padding:0 env(safe-area-inset-right) env(safe-area-inset-bottom) env(safe-area-inset-left)}
button,input,select,label{touch-action:manipulation;-webkit-tap-highlight-color:transparent}
header{max-width:780px;margin:auto;padding:18px 14px 6px;display:flex;flex-wrap:wrap;gap:6px;align-items:center}
h1{font-size:1.3em;margin:0 auto 0 0}
.chip{font-size:.78em;padding:3px 10px;border-radius:99px;background:var(--card);border:1px solid var(--line);white-space:nowrap;overflow:hidden;text-overflow:ellipsis;max-width:100%}
.chip.ok{color:var(--ok)}.chip.warn{color:var(--warn)}.chip.bad{color:var(--bad)}
main{max-width:780px;margin:auto;padding:0 10px 40px;display:flex;flex-direction:column}
section{background:var(--card);border:1px solid var(--line);border-radius:10px;padding:16px;margin:8px 0}
h2{font-size:1.05em;margin:0 0 10px;display:flex;align-items:center;gap:8px}
h2 .msg{margin-left:auto;font-weight:400;font-size:.8em}
label{display:block;margin:10px 0 3px;color:var(--dim);font-size:.84em}
label.check{display:flex;align-items:center;gap:8px;color:var(--fg);font-size:.95em}
input,select{width:100%;padding:8px 9px;border:1px solid var(--line);border-radius:6px;background:var(--bg);color:var(--fg);font:inherit;min-width:0}
input[type=checkbox]{width:auto;flex:none}
input[type=range]{padding:0;accent-color:var(--acc)}
button{padding:8px 14px;border:1px solid var(--line);border-radius:6px;background:var(--bg);color:var(--fg);font:inherit;cursor:pointer}
button:hover{border-color:var(--dim)}
button.pri{background:var(--acc);border-color:var(--acc);color:var(--acc-fg)}
button.danger{color:var(--bad)}
button.icon{padding:6px 9px;line-height:1}
button:disabled{opacity:.45;cursor:default}
.grid{display:grid;grid-template-columns:repeat(auto-fit,minmax(160px,1fr));gap:0 12px}
.actions{display:flex;gap:8px;flex-wrap:wrap;margin-top:14px}
.dim{color:var(--dim)}.small{font-size:.85em}
.banner{background:var(--hi);border:1px solid var(--acc);border-radius:10px;padding:12px 16px;margin:8px 0}
.now{display:flex;gap:14px;align-items:center;flex-wrap:wrap}
.now .big{font-size:1.35em;font-weight:600;overflow-wrap:anywhere}
.now .title{color:var(--dim);min-height:1.4em;overflow-wrap:anywhere}
.transport{display:flex;gap:6px;align-items:center;margin-left:auto}
.vol{display:flex;gap:10px;align-items:center;margin-top:12px}
.vol input{flex:1}
.quick{display:flex;flex-wrap:wrap;gap:6px;margin-top:12px}
.quick button{font-size:.88em}
.quick button.on{background:var(--hi);border-color:var(--acc)}
.st{display:grid;grid-template-columns:1.8em minmax(90px,1fr) 2.2fr auto;gap:6px;align-items:center;margin:5px 0}
.st .n{text-align:right;color:var(--dim);font-variant-numeric:tabular-nums}
.st .b{display:flex;gap:3px}
@media(max-width:600px){.st{grid-template-columns:1.8em 1fr auto}.st .u{grid-column:2/4}}
.nets{display:flex;flex-direction:column;gap:4px;margin-top:8px;max-height:240px;overflow:auto}
.nets button{display:flex;justify-content:space-between;text-align:left}
.nets span{color:var(--dim);font-size:.85em}
.blk{display:flex;flex-direction:column;gap:4px;margin-top:6px}
.blk div{display:flex;gap:8px;align-items:center;justify-content:space-between;border-bottom:1px solid var(--line);padding:3px 0}
.blk div:last-child{border-bottom:0}
.blk span{overflow-wrap:anywhere}
.blk button{padding:4px 10px;font-size:.85em;flex:none}
.blk .b{display:flex;gap:6px;flex:none}
.okc{color:var(--ok)}
.hint{font-size:.85em;color:var(--dim);margin-top:6px}
table.kv{border-collapse:collapse;font-size:.9em}
table.kv td{padding:2px 14px 2px 0;vertical-align:top;overflow-wrap:anywhere}
.hide{display:none!important}
/* touch screens: finger-sized targets */
@media(pointer:coarse){
 button{min-height:44px}
 button.icon{min-width:44px;padding:8px 12px;font-size:1.1em}
 input,select{min-height:44px}
 input[type=checkbox]{width:22px;height:22px;min-height:0;flex:none}
 input[type=range]{height:36px}
 .quick button{padding:10px 14px}
 .nets button{padding:12px 14px}
}
/* phones */
@media(max-width:600px){
 input,select{font-size:16px}  /* iOS zooms into anything smaller */
 header{padding:12px 10px 4px}
 header h1{flex-basis:100%;margin-bottom:4px}
 main{padding:0 6px 24px}
 section,.banner{padding:14px 12px;margin:6px 0}
 .transport{margin-left:0;width:100%;justify-content:center;gap:12px}
 .transport button.icon{flex:1;max-width:90px;font-size:1.25em}
 .vol{margin-top:14px}
 .actions button{flex:1 1 auto}
 .st{grid-template-columns:1.6em 1fr auto;gap:6px;padding:8px 0;border-bottom:1px solid var(--line);margin:0}
 .st:last-child{border-bottom:0}
 .st .b{grid-row:1;grid-column:3}
 #savedList>div{flex-wrap:wrap;padding:6px 0}  /* speaker name on one line, controls below */
 #savedList>div>span:first-child{flex:1 1 100%}
 #savedList .b{flex:1 1 100%}
 #savedList .b select{flex:1;width:auto}
 table.kv{width:100%}
}
</style></head><body>
<header><h1>📻 ESP32 Webradio Streamer</h1><span id="chipWifi" class="chip">WiFi</span><span id="chipBt" class="chip">Bluetooth</span><span id="chipStream" class="chip">Stream</span></header>
<main>
<div id="setupBanner" class="banner hide"><b>Setup mode.</b> The radio couldn't join a WiFi network (or the BOOT button was held), so it opened its own access point. Choose a network under <i>WiFi</i>; saving restarts the radio. Other settings can be changed here too and take effect after the restart.</div>

<section id="secPlayer">
 <div class="now">
  <div style="flex:1;min-width:180px"><div class="big" id="nowLabel">—</div><div class="title" id="nowTitle"></div></div>
  <div class="transport"><button class="icon" id="btnPrev" title="Previous station">⏮</button><button class="icon" id="btnMute" title="Mute / unmute">🔇</button><button class="icon" id="btnNext" title="Next station">⏭</button></div>
 </div>
 <div class="vol"><span class="dim small">Volume</span><input type="range" id="vol" min="0" max="127"><span id="volVal" class="dim small" style="width:2.5em;text-align:right"></span></div>
 <div class="quick" id="quick"></div>
</section>

<section id="secStations">
 <h2>Stations <span class="msg" id="msgStations"></span></h2>
 <div class="hint">MP3 or AAC / HE-AAC streams over http:// or https:// (direct stream URLs, not .m3u / .pls playlists). The number is what the announcement plays; the speaker's ⏭ / ⏮ buttons step through the list.</div>
 <div id="stList"></div>
 <div class="actions"><button id="btnAddSt">+ Add station</button></div>
 <div class="grid">
  <div><label>On power-up play</label><select id="startMode"><option value="last">Last played station</option><option value="fixed">A fixed station…</option></select></div>
  <div id="startWrap"><label>Fixed station</label><select id="startStation"></select></div>
 </div>
 <div class="actions"><button class="pri" id="btnSaveSt">Save stations</button><button id="btnResetSt">Discard changes</button></div>
</section>

<section id="secInd">
 <h2>Station announcement <span class="msg" id="msgInd"></span></h2>
 <div class="hint">Played on the speaker before a station starts, so you know which number you're on.</div>
 <div class="grid">
  <div><label>Style</label><select id="indMode"></select></div>
  <div id="indWaveWrap"><label>Sound</label><select id="indWave"><option value="sine">Soft (sine)</option><option value="triangle">Mellow (triangle)</option><option value="square">Buzzy (square)</option></select></div>
 </div>
 <div class="hint" id="indDesc"></div>
 <div class="grid" id="indVoiceWrap">
  <div id="indPrefixWrap"><label class="check" style="margin:8px 0 0"><input type="checkbox" id="indPrefix"> Say “Station” first</label></div>
  <div id="indLangWrap"><label>Name language (e.g. en, de, fr)</label><input id="indLang" maxlength="10" placeholder="en"></div>
 </div>
 <div class="grid" id="indParams">
  <div id="indFreqWrap"><label>Pitch (Hz)</label><input type="number" id="indFreq" min="100" max="4000"></div>
  <div id="indToneWrap"><label id="indToneLbl">Tone length (ms)</label><input type="number" id="indTone" min="10" max="2000"></div>
  <div id="indGapWrap"><label>Gap (ms)</label><input type="number" id="indGap" min="0" max="2000"></div>
  <div><label>Pause before music (ms)</label><input type="number" id="indPause" min="0" max="5000"></div>
  <div><label>Level <span id="indLevelVal"></span></label><input type="range" id="indLevel" min="1" max="100"></div>
 </div>
 <label class="check"><input type="checkbox" id="indConn"> Also announce when the speaker connects</label>
 <div class="actions"><button class="pri" id="btnSaveInd">Save</button><button id="btnTestInd">▶ Preview on speaker</button><button id="btnPresetInd">Reset to style defaults</button></div>
</section>

<section id="secBt">
 <h2>Bluetooth speaker <span class="msg" id="msgBt"></span></h2>
 <table class="kv"><tr><td class="dim">Status</td><td id="btState">—</td></tr></table>
 <label>Saved speakers</label>
 <div class="blk" id="savedList"></div>
 <div class="hint"><i>Use</i> picks which saved speaker the radio plays on; the other saved speakers are turned away even if they try to connect. <i>Delete</i> removes the pairing — to use that speaker again, pair it anew.</div>
 <div class="actions"><button id="btnPair">Pair a new speaker…</button><button id="btnPairStop" class="hide">Stop scan</button><button class="danger" id="btnBlockCur">Block current speaker</button></div>
 <div id="pairBox" class="hide"><div class="dim small" id="pairState" style="margin-top:8px"></div><div class="nets" id="btNets"></div></div>
 <div class="hint">To pair: put the speaker into pairing mode, press <i>Pair a new speaker</i> and pick it from the list. The scan runs for 90 s; meanwhile the current speaker is disconnected but stays saved — if nothing is paired, the radio goes back to it.</div>
 <label class="check" style="margin-top:14px"><input type="checkbox" id="btAuto"> Pair automatically: whenever no speaker is connected, adopt any nearby speaker that is in pairing mode</label>
 <div class="grid">
  <div><label>Minimum signal to pair (dBm)</label><input type="number" id="btRssi" min="-100" max="-30"></div>
  <div><label>Name shown on the speaker</label><input id="btName" maxlength="32"></div>
 </div>
 <div class="hint">-70 dBm ≈ same room. Lower (e.g. -85) reaches further but may pick up a neighbour's speaker.</div>
 <div class="actions"><button class="pri" id="btnSaveBt">Save</button></div>
 <h2 style="margin-top:18px">Blocked speakers <span class="msg" id="msgBlk"></span></h2>
 <div class="hint">These are never paired or connected, even with automatic pairing on — e.g. a neighbour's speaker. Block by address (aa:bb:cc:dd:ee:ff) or by exact name.</div>
 <div class="blk" id="blkList"></div>
 <div class="actions"><input id="blkNew" maxlength="64" placeholder="Address or speaker name" style="flex:1 1 200px;width:auto"><button id="btnBlkAdd">Block</button></div>
 <label>Speakers in pairing mode seen recently</label>
 <div class="blk" id="seenList"></div>
</section>

<section id="secWifi">
 <h2>WiFi <span class="msg" id="msgWifi"></span></h2>
 <div class="dim small" id="wifiNow"></div>
 <div class="actions"><button id="btnScan">Scan for networks</button></div>
 <div class="nets" id="nets"></div>
 <div class="grid">
  <div><label>Network name (SSID)</label><input id="wifiSsid" maxlength="32" autocomplete="off"></div>
  <div><label>Password</label><input id="wifiPass" type="password" maxlength="64" autocomplete="new-password"></div>
 </div>
 <div class="hint" id="wifiPassHint"></div>
 <label>Hostname</label><input id="wifiHost" maxlength="32">
 <div class="hint">The panel is also reachable as http://<span id="hostEcho">webradio</span>.local/ (mDNS).</div>
 <div class="actions"><button class="pri" id="btnSaveWifi">Save &amp; restart</button></div>
</section>

<section id="secSys">
 <h2>System <span class="msg" id="msgSys"></span></h2>
 <table class="kv" id="sysInfo"></table>
 <label>Panel password (user “admin”; leave empty for none)</label>
 <input id="panelPass" type="password" maxlength="64" autocomplete="new-password">
 <div class="hint" id="panelPassHint">If you forget it: hold BOOT while resetting the radio to open setup mode without a password.</div>
 <div class="actions"><button class="pri" id="btnSaveSys">Save password</button><button id="btnRestart">Restart</button><button class="danger" id="btnFactory">Factory reset</button></div>
</section>
</main>
<script>
const $=id=>document.getElementById(id);
const MODES={
 off:{name:'Off',desc:'No announcement — the station just starts.',p:{}},
 beeps:{name:'Beeps',desc:'One short beep per station number (3 = beep beep beep).',p:{freq:500,tone:50,gap:100,pause:500,wave:'sine'}},
 longshort:{name:'Long & short',desc:'A long, lower beep counts 5, a short beep counts 1 (7 = long + short + short). Quick to count for bigger lists.',p:{freq:600,tone:60,gap:120,pause:500,wave:'sine'}},
 morse:{name:'Morse digits',desc:'The number in Morse code, digit by digit (12 = ·−−−− ··−−−). Tone length is the dot length.',p:{freq:700,tone:70,gap:0,pause:600,wave:'sine'}},
 chime:{name:'Chime',desc:'One bell-like “ding” per station number — gentler than beeps. Tone length is the ring time.',p:{freq:880,tone:350,gap:40,pause:400,wave:'sine'}},
 scale:{name:'Rising scale',desc:'One note per number, climbing a major scale (do-re-mi…). The note you end on tells you where you are.',p:{freq:440,tone:130,gap:30,pause:500,wave:'triangle'}},
 voice:{name:'Spoken number',desc:'A recorded voice says the station number (“Station twelve”).',p:{pause:300}},
 name:{name:'Spoken name',desc:'An online voice (Google Translate text-to-speech) reads the station name. Needs internet access to Google; if that fails, the number is spoken instead.',p:{pause:300}}
};
let cfg=null,st=null,stations=[],scanTimer=null,volBusy=false;

async function api(path,body){
 const o=body===undefined?{}:{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify(body)};
 const r=await fetch(path,o);let j=null;try{j=await r.json()}catch(e){}
 if(!r.ok)throw new Error((j&&j.error)||('HTTP '+r.status));
 if(!j||typeof j!=='object')throw new Error('Radio sent an empty or broken reply (busy?) — try again');return j;
}
function flash(id,text,bad){const e=$(id);e.textContent=text;e.style.color=bad?'var(--bad)':'var(--ok)';clearTimeout(e._t);e._t=setTimeout(()=>{e.textContent=''},bad?8000:3500)}
async function run(msg,fn,okText){try{await fn();if(msg)flash(msg,okText||'Saved ✓')}catch(e){if(msg)flash(msg,e.message,true);else alert(e.message)}}
function el(tag,props,...kids){const e=document.createElement(tag);Object.assign(e,props||{});for(const k of kids)e.append(k);return e}
function chip(id,text,cls){const c=$(id);c.textContent=text;c.className='chip '+(cls||'')}
const setupMode=()=>st&&st.mode==='setup';

/* ---------- status ---------- */
async function poll(){
 // A busy radio can send an empty or partial status: skip that poll, keep the last good one.
 let n;try{n=await api('/api/status')}catch(e){chip('chipWifi','offline','bad');return}
 if(!n.wifi||!n.bt||!n.stream||!n.heap)return;
 st=n;
 const w=st.wifi,b=st.bt,s=st.stream;
 $('setupBanner').classList.toggle('hide',!setupMode());
 $('secPlayer').classList.toggle('hide',setupMode());
 $('secWifi').style.order=setupMode()?-1:0;
 chip('chipWifi',setupMode()?'Setup AP “'+w.apSsid+'”':'WiFi '+w.ssid+' · '+w.rssi+' dBm',setupMode()?'warn':(w.rssi>-75?'ok':'warn'));
 if(!b.running)chip('chipBt','Bluetooth off (setup)','');
 else if(b.connected)chip('chipBt','🔊 '+(b.speaker||b.address),'ok');
 else chip('chipBt',b.pairing>0?'Pairing… '+b.pairing+' s':'Searching for speaker','warn');
 chip('chipStream',s.state==='playing'?(s.muted?'Muted':'Playing')+(s.codec?' · '+s.codec+(s.rate?' '+(s.rate/1000)+' kHz'+(s.channels===1?' mono':''):''):''):s.state,s.state==='playing'?'ok':(s.state==='error'?'bad':''));
 if(!setupMode()){
  $('nowLabel').textContent=s.label?('#'+(s.index+1)+'  '+s.label):'—';
  $('nowTitle').textContent=s.state==='playing'?(s.title||''):(b.connected?s.state:'Waiting for the speaker…');
  if(!volBusy){$('vol').value=s.volume;$('volVal').textContent=s.volume}
  $('btnMute').textContent=s.muted?'🔇':'🔈';
  $('btnMute').title=s.muted?'Unmute':'Mute';
  for(const x of $('quick').children)x.classList.toggle('on',+x.dataset.i===s.index);
  for(const id of ['btnPrev','btnNext','btnMute','vol','btnTestInd'])$(id).disabled=!b.connected;
 } else $('btnTestInd').disabled=true;
 $('btState').textContent=!b.running?'Bluetooth is off in setup mode':b.connected?'connected':b.pairing>0?'pairing window open — '+b.pairing+' s left':'not connected, searching';
 $('btnPair').disabled=!b.running;
 renderSaved(b);
 $('btnBlockCur').disabled=!b.running||!b.address;
 renderSeen(b.seen||[]);
 renderScan(b);
 $('wifiNow').textContent=setupMode()?('Saved network: '+(cfg&&cfg.wifi.ssid||'none')):('Connected to '+w.ssid+' — IP '+w.ip+' — '+w.rssi+' dBm');
 const h=st.heap,kb=v=>(v/1024).toFixed(0)+' KB';
 $('sysInfo').replaceChildren(...[['Uptime',fmtUp(st.uptime)],['Internal RAM free',kb(h.internalFree)+' (lowest '+kb(h.internalMin)+', largest block '+kb(h.largestBlock)+')'],['PSRAM free',kb(h.psramFree)]].map(([k,v])=>el('tr',{},el('td',{className:'dim',textContent:k}),el('td',{textContent:v}))));
}
function fmtUp(s){const d=Math.floor(s/86400),h=Math.floor(s%86400/3600),m=Math.floor(s%3600/60);return(d?d+'d ':'')+h+'h '+m+'m'}

/* ---------- config ---------- */
async function loadConfig(){
 cfg=await api('/api/config');
 stations=cfg.stations.list.map(x=>({...x}));renderStations();renderQuick();
 $('startMode').value=cfg.stations.resumeLast?'last':'fixed';$('startStation').value=cfg.stations.startStation;startModeChanged();
 fillInd(cfg.indicator);
 renderBlocked();
 $('btAuto').checked=cfg.bt.autoPair;$('btRssi').value=cfg.bt.minRssi;$('btName').value=cfg.bt.localName;
 $('wifiSsid').value=cfg.wifi.ssid;$('wifiPass').value='';$('wifiHost').value=cfg.wifi.hostname;$('hostEcho').textContent=cfg.wifi.hostname;wifiPassHint();
 $('panelPass').value='';$('panelPass').placeholder=cfg.system.hasPanelPass?'(password set — type a new one or leave empty to remove)':'';
}

/* ---------- player ---------- */
function renderQuick(){
 $('quick').replaceChildren(...cfg.stations.list.map((s,i)=>{const b=el('button',{textContent:(i+1)+' · '+s.label});b.dataset.i=i;b.onclick=()=>run(null,()=>api('/api/play',{index:i}).then(poll));return b}));
}
$('btnPrev').onclick=()=>run(null,()=>api('/api/play',{delta:-1}).then(poll));
$('btnNext').onclick=()=>run(null,()=>api('/api/play',{delta:1}).then(poll));
$('btnMute').onclick=()=>run(null,()=>api('/api/mute',{muted:!st.stream.muted}).then(poll));
$('vol').oninput=()=>{volBusy=true;$('volVal').textContent=$('vol').value};
$('vol').onchange=()=>run(null,()=>api('/api/volume',{volume:+$('vol').value}).finally(()=>{volBusy=false;poll()}));

/* ---------- stations ---------- */
function collectStations(){stations=[...$('stList').children].map(r=>({label:r.querySelector('.l').value,url:r.querySelector('.u').value}))}
function renderStations(){
 $('stList').replaceChildren(...stations.map((s,i)=>{
  const mv=(d)=>()=>{collectStations();const j=i+d;if(j<0||j>=stations.length)return;[stations[i],stations[j]]=[stations[j],stations[i]];renderStations()};
  const del=()=>{collectStations();stations.splice(i,1);renderStations()};
  return el('div',{className:'st'},el('span',{className:'n',textContent:i+1}),
   el('input',{className:'l',value:s.label,placeholder:'Name',maxLength:48}),
   el('input',{className:'u',value:s.url,placeholder:'http://…',maxLength:256}),
   el('span',{className:'b'},el('button',{className:'icon',textContent:'↑',title:'Move up',disabled:i==0,onclick:mv(-1)}),el('button',{className:'icon',textContent:'↓',title:'Move down',disabled:i==stations.length-1,onclick:mv(1)}),el('button',{className:'icon danger',textContent:'✕',title:'Remove',onclick:del})));
 }));
 const sel=$('startStation'),cur=sel.value;
 sel.replaceChildren(...stations.map((s,i)=>el('option',{value:i,textContent:(i+1)+' · '+(s.label||'(unnamed)')})));
 sel.value=cur<stations.length?cur:0;
}
function startModeChanged(){$('startWrap').classList.toggle('hide',$('startMode').value!=='fixed')}
$('startMode').onchange=startModeChanged;
$('btnAddSt').onclick=()=>{collectStations();stations.push({label:'',url:''});renderStations();$('stList').lastChild.querySelector('.l').focus()};
$('btnResetSt').onclick=()=>{stations=cfg.stations.list.map(x=>({...x}));renderStations()};
$('btnSaveSt').onclick=()=>run('msgStations',async()=>{collectStations();
 await api('/api/stations',{list:stations,resumeLast:$('startMode').value==='last',startStation:+$('startStation').value});
 await loadConfig();poll()});

/* ---------- announcement ---------- */
$('indMode').replaceChildren(...Object.entries(MODES).map(([k,m])=>el('option',{value:k,textContent:m.name})));
function fillInd(c){$('indMode').value=c.mode;$('indLang').value=c.nameLang||'en';$('indPrefix').checked=c.sayPrefix!==false;$('indWave').value=c.wave;$('indFreq').value=c.freq;$('indTone').value=c.tone;$('indGap').value=c.gap;$('indPause').value=c.pause;$('indLevel').value=c.level;$('indConn').checked=c.onConnect;indModeUi()}
function readInd(){return{mode:$('indMode').value,wave:$('indWave').value,freq:+$('indFreq').value,tone:+$('indTone').value,gap:+$('indGap').value,pause:+$('indPause').value,level:+$('indLevel').value,onConnect:$('indConn').checked,nameLang:$('indLang').value.trim()||'en',sayPrefix:$('indPrefix').checked}}
function indModeUi(){const m=$('indMode').value;$('indDesc').textContent=MODES[m].desc;
 const v=m==='voice'||m==='name';
 $('indParams').classList.toggle('hide',m==='off');$('indWave').disabled=m==='off';
 $('indVoiceWrap').classList.toggle('hide',!v);
 $('indPrefixWrap').classList.toggle('hide',m!=='voice');$('indLangWrap').classList.toggle('hide',m!=='name');
 for(const id of ['indWaveWrap','indFreqWrap','indToneWrap'])$(id).classList.toggle('hide',v);
 $('indGapWrap').classList.toggle('hide',m==='morse'||v);
 $('indToneLbl').textContent=m==='morse'?'Dot length (ms)':m==='chime'?'Ring time (ms)':m==='longshort'?'Short beep (ms) — long is 4×':'Tone length (ms)';
 $('indLevelVal').textContent=$('indLevel').value+' %'}
function applyPreset(){const p=MODES[$('indMode').value].p;for(const k of ['freq','tone','gap','pause'])if(p[k]!=null)$('ind'+k[0].toUpperCase()+k.slice(1)).value=p[k];if(p.wave)$('indWave').value=p.wave;indModeUi()}
$('indMode').onchange=applyPreset;$('btnPresetInd').onclick=applyPreset;$('indLevel').oninput=indModeUi;
$('btnSaveInd').onclick=()=>run('msgInd',async()=>{await api('/api/indicator',readInd());cfg.indicator=readInd()});
$('btnTestInd').onclick=()=>run('msgInd',()=>api('/api/indicator/test',readInd()),'Playing…');

/* ---------- bluetooth ---------- */
$('btnSaveBt').onclick=()=>run('msgBt',()=>api('/api/bt',{autoPair:$('btAuto').checked,minRssi:+$('btRssi').value,localName:$('btName').value}));
$('btnPair').onclick=()=>{if((st&&st.bt.pairing>0)||confirm('Scan for speakers in pairing mode?\n\nThe current speaker is disconnected during the scan but stays saved. If you don\'t pair a new one, the radio goes back to it.'))run('msgBt',()=>api('/api/bt/pair',{}).then(poll),'Scanning…')};
$('btnPairStop').onclick=()=>run('msgBt',()=>api('/api/bt/pair/cancel',{}).then(poll),'Scan stopped');
let pairTarget='';
function renderScan(b){
 const on=b.running&&b.pairing>0,list=(b.scan||[]).slice().sort((x,y)=>y.rssi-x.rssi);
 if(pairTarget&&!b.pairingWith){flash('msgBt',b.connected&&b.address===pairTarget?'Paired ✓':'Could not pair — is it still in pairing mode?',!(b.connected&&b.address===pairTarget))}
 pairTarget=b.pairingWith||'';
 $('pairBox').classList.toggle('hide',!on);
 $('btnPairStop').classList.toggle('hide',!on);
 $('btnPair').textContent=on?'Scan again':'Pair a new speaker…';
 if(!on)return;
 $('pairState').textContent=(pairTarget?'Pairing with '+pairTarget+'… ':'Scanning — click the speaker to pair. ')+b.pairing+' s left';
 $('btNets').replaceChildren(...(list.length?list.map(x=>el('button',{disabled:x.blocked||!!pairTarget,
  onclick:()=>run('msgBt',()=>api('/api/bt/pair/with',{address:x.address}).then(poll),'Pairing with '+(x.name||x.address)+'…')},
  (x.name||'unnamed')+' ('+x.address+')',
  el('span',{textContent:(x.address===pairTarget?'pairing… · ':'')+x.rssi+' dBm'+(x.saved?' · saved':'')+(x.blocked?' · blocked':'')}))):
  [el('span',{className:'dim small',textContent:'Searching… put the speaker into pairing mode near the radio.'})]));
}
const VOL_MODES={auto:'Volume: auto',speaker:'Volume: speaker',software:'Volume: radio'};
function volModeSelect(x,b){
 const s=el('select',{title:'Who sets the loudness. Auto: the speaker if it supports Bluetooth volume, otherwise the radio scales the audio. Radio: always scale the audio (for speakers whose volume can\'t be set over Bluetooth).',disabled:!b.running},
  ...Object.entries(VOL_MODES).map(([v,t])=>el('option',{value:v,textContent:t,selected:x.volMode===v})));
 s.onchange=()=>run('msgBt',()=>api('/api/bt/volmode',{address:x.address,mode:s.value}).then(poll),'Volume mode saved');
 return s;
}
function renderSaved(b){
 const f=document.activeElement;if(f&&f.tagName==='SELECT'&&$('savedList').contains(f))return; // don't close an open dropdown
 const l=b.saved||[],nm=x=>x.name||'unnamed';
 $('savedList').replaceChildren(...(l.length?l.map(x=>el('div',{},
  el('span',{},nm(x)+' ('+x.address+')',x.active?el('b',{className:'okc',textContent:b.connected?' · connected':' · in use, searching'}):'',
   x.active&&b.connected&&b.volumeControl?el('span',{className:'dim small',textContent:' · volume: '+(b.volumeControl==='software'?'radio':'speaker')}):''),
  el('span',{className:'b'},
   volModeSelect(x,b),
   el('button',{textContent:'Use',disabled:x.active||!b.running,onclick:()=>run('msgBt',()=>api('/api/bt/use',{address:x.address}).then(poll),'Switching to '+nm(x)+'…')}),
   el('button',{className:'danger',textContent:'Delete',disabled:!b.running,onclick:()=>{if(confirm('Delete the pairing with '+nm(x)+' ('+x.address+')?'+(x.active?'\n\nIt is the speaker in use — the radio disconnects from it.':'')+'\n\nTo use it again, pair it anew.'))run('msgBt',()=>api('/api/bt/delete',{address:x.address}).then(poll),'Deleted')}})))
 ):[el('span',{className:'dim small',textContent:'None yet — pair a speaker.'})]));
}
function renderBlocked(){
 const l=cfg.bt.blocked||[];
 $('blkList').replaceChildren(...(l.length?l.map(e=>el('div',{},el('span',{textContent:e}),el('button',{textContent:'Unblock',onclick:()=>saveBlocked(l.filter(x=>x!==e),'Unblocked')}))):[el('span',{className:'dim small',textContent:'None.'})]));
}
function renderSeen(list){
 $('seenList').replaceChildren(...(list.length?list.map(x=>el('div',{},el('span',{textContent:(x.name||'unnamed')+' ('+x.address+') · '+x.rssi+' dBm · '+fmtAgo(x.ago)}),x.blocked?el('span',{className:'dim small',textContent:'blocked'}):el('button',{className:'danger',textContent:'Block',onclick:()=>blockEntry(x.address)}))):[el('span',{className:'dim small',textContent:'None yet — only speakers in pairing mode show up here.'})]));
}
function fmtAgo(s){return s<60?s+' s ago':s<3600?Math.floor(s/60)+' min ago':Math.floor(s/3600)+' h ago'}
async function saveBlocked(list,okText){
 await run('msgBlk',async()=>{await api('/api/bt/blocked',{blocked:list});cfg.bt.blocked=(await api('/api/config')).bt.blocked;renderBlocked();await poll()},okText);
}
function blockEntry(e){
 e=e.trim();if(!e)return;
 const l=cfg.bt.blocked||[];
 if(l.some(x=>x.toLowerCase()===e.toLowerCase()))return flash('msgBlk','Already blocked',true);
 saveBlocked([...l,e],'Blocked');
}
$('btnBlkAdd').onclick=()=>{blockEntry($('blkNew').value);$('blkNew').value=''};
$('blkNew').onkeydown=e=>{if(e.key==='Enter')$('btnBlkAdd').click()};
$('btnBlockCur').onclick=()=>{const b=st.bt;if(b.address&&confirm('Block '+(b.speaker||b.address)+'? It is forgotten and will never be connected again (until unblocked).'))blockEntry(b.address)};

/* ---------- wifi ---------- */
function wifiPassHint(){const same=cfg&&$('wifiSsid').value===cfg.wifi.ssid&&cfg.wifi.hasPass;$('wifiPassHint').textContent=same?'Leave the password empty to keep the saved one.':'Leave empty for an open network.';}
$('wifiSsid').oninput=wifiPassHint;
$('wifiHost').oninput=()=>$('hostEcho').textContent=$('wifiHost').value||'webradio';
async function scan(start){
 clearTimeout(scanTimer);
 try{const r=await api('/api/wifi/scan'+(start?'?start=1':''));
  if(r.running){$('nets').replaceChildren(el('span',{className:'dim small',textContent:'Scanning…'}));scanTimer=setTimeout(()=>scan(false),1200);return}
  $('nets').replaceChildren(...(r.networks.length?r.networks.map(n=>el('button',{onclick:()=>{$('wifiSsid').value=n.ssid;wifiPassHint();$('wifiPass').focus()}},n.ssid,el('span',{textContent:n.rssi+' dBm'+(n.open?' · open':'')}))):[el('span',{className:'dim small',textContent:'No networks found.'})]));
 }catch(e){flash('msgWifi',e.message,true)}
}
$('btnScan').onclick=()=>{if(!setupMode()&&!confirm('Scanning interrupts WiFi for a few seconds — the music may stutter briefly. Scan now?'))return;scan(true)};
$('btnSaveWifi').onclick=()=>{
 const body={ssid:$('wifiSsid').value.trim(),hostname:$('wifiHost').value.trim()};
 const same=cfg&&body.ssid===cfg.wifi.ssid&&cfg.wifi.hasPass;
 if($('wifiPass').value||!same)body.pass=$('wifiPass').value;
 if(!confirm('Save and restart the radio? It will join “'+body.ssid+'”. If that fails, the setup access point opens again.'))return;
 run('msgWifi',()=>api('/api/wifi',body),'Saved — restarting…');
};

/* ---------- system ---------- */
$('btnSaveSys').onclick=()=>run('msgSys',async()=>{await api('/api/system',{panelPass:$('panelPass').value});await loadConfig()});
$('btnRestart').onclick=()=>{if(confirm('Restart the radio?'))run('msgSys',()=>api('/api/restart',{}),'Restarting…')};
$('btnFactory').onclick=()=>{if(confirm('Erase ALL settings (WiFi, stations, speaker, announcement) and restart in setup mode?'))run('msgSys',()=>api('/api/factory-reset',{}),'Erased — restarting…')};

(async()=>{try{await loadConfig()}catch(e){alert('Could not load settings: '+e.message)}await poll();if(setupMode())scan(true);setInterval(poll,2000)})();
</script></body></html>
)HTML";
