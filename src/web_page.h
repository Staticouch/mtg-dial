// The setup page the Dial serves over its own Wi-Fi. Kept tiny: plain HTML + a bit of JS,
// no outside files, so it works with no internet at all.
#pragma once

static const char WEB_PAGE[] PROGMEM = R"HTML(<!doctype html>
<html><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>MTG Dial setup</title>
<style>
:root{color-scheme:dark}
body{font-family:system-ui,-apple-system,Segoe UI,Roboto,sans-serif;background:#111;color:#eee;margin:0;padding:16px;max-width:520px;margin:auto}
h1{font-size:22px;margin:4px 0 2px}.sub{color:#999;font-size:13px;margin-bottom:14px}
fieldset{border:1px solid #333;border-radius:10px;margin:0 0 14px;padding:10px 12px}
legend{color:#f5c846;font-weight:600;padding:0 6px}
label{display:flex;justify-content:space-between;align-items:center;gap:10px;padding:7px 0;border-bottom:1px solid #222}
label:last-child{border-bottom:0}
input,select{background:#222;color:#eee;border:1px solid #444;border-radius:6px;padding:7px;font-size:15px;min-width:0;width:55%}
input[type=checkbox]{width:auto;transform:scale(1.4)}
.hint{color:#888;font-size:12px;margin:4px 0 0}
button{width:100%;padding:12px;border:0;border-radius:8px;font-size:16px;font-weight:600;background:#f5c846;color:#111;margin-top:4px}
button.sec{background:#333;color:#eee}
#msg{position:sticky;bottom:8px;margin-top:12px;padding:10px;border-radius:8px;display:none;text-align:center}
.ok{background:#1d4d2a;display:block!important}.err{background:#5a1d1d;display:block!important}
progress{width:100%;margin-top:8px;display:none}
</style></head><body>
<h1>MTG Dial setup</h1><div class="sub" id="ver">Loading...</div>
<form id="f">
<fieldset><legend>Player</legend>
<label>Name <input name="name" maxlength="8" placeholder="(uses your color)"></label>
<label>Color <select name="seat"></select></label>
<label>Partner commanders <input type="checkbox" name="partner"></label>
</fieldset>
<fieldset><legend>Game</legend>
<label>Starting life <select name="startLife"><option>20</option><option>30</option><option>40</option></select></label>
<label>Mode <select name="mode"><option value="0">Solo</option><option value="1">Table</option><option value="2">Pod</option><option value="3">Watch</option></select></label>
<label>Pod code <input name="pod" type="number" min="1" max="99"></label>
<label>Opponents (Solo/Table) <input name="opps" type="number" min="1" max="5"></label>
<label>Turn timer <select name="turn"><option value="0">Count up</option><option value="1">1 min</option><option value="2">2 min</option><option value="3">3 min</option><option value="4">5 min</option><option value="5">10 min</option></select></label>
</fieldset>
<fieldset><legend>Display &amp; power</legend>
<label>Life view <select name="view"><option value="0">Classic</option><option value="1">Ring</option></select></label>
<label>Font <select name="font"></select></label>
<label>Life background <select name="bg"></select></label>
<label>Brightness <input name="bright" type="range" min="16" max="255"></label>
<label>Sound / haptics <input type="checkbox" name="sound"></label>
<label>Auto sleep <select name="idle"><option value="0">Off</option><option value="1">15 min</option><option value="2">30 min</option><option value="3">60 min</option></select></label>
</fieldset>
<fieldset id="updbox"><legend>Update over Wi-Fi</legend>
<label>Home Wi-Fi name <input name="wssid" maxlength="32" autocomplete="off"></label>
<label>GitHub repo <input name="repo" maxlength="100" placeholder="owner/name"></label>
<label>Wi-Fi password <input id="wpass" type="password" maxlength="64" autocomplete="off"></label>
<p class="hint">The password is used once for this update and never saved on the Dial.
The Dial leaves this page, joins your Wi-Fi and shows the progress on its screen.</p>
<button type="button" class="sec" id="updnow">Check for update</button>
</fieldset>
<button type="submit">Save</button>
</form>
<fieldset style="margin-top:14px"><legend>Game history</legend>
<p class="hint" id="histinfo">The last 10 games, as a spreadsheet file.</p>
<a href="/history.csv" download><button type="button" class="sec">Download history (CSV)</button></a>
</fieldset>
<fieldset style="margin-top:14px"><legend>Install firmware file</legend>
<p class="hint">Pick an <b>-ota.bin</b> file from a release. The Dial restarts when it's done.</p>
<input type="file" id="bin" accept=".bin" style="width:100%;margin:8px 0">
<button class="sec" id="up">Install</button><progress id="pr" max="100" value="0"></progress>
</fieldset>
<button class="sec" id="done">Done (restart the Dial)</button>
<div id="msg"></div>
<script>
const f=document.getElementById('f'),msg=document.getElementById('msg');
function say(t,ok){msg.textContent=t;msg.className=ok?'ok':'err';clearTimeout(say.t);say.t=setTimeout(()=>msg.className='',4000)}
const seats=['Red','Blue','Green','Yellow','Purple','White'];
f.seat.innerHTML=seats.map((s,i)=>`<option value="${i}">${s}</option>`).join('');
fetch('/api/state').then(r=>r.json()).then(s=>{
 let o='<option value="-1">None</option>';
 for(let i=0;i<s.nbg;i++)if(s.bgs&(1<<i))o+=`<option value="${i}">Background ${i+1}</option>`;
 f.bg.innerHTML=o;
 for(const [id,name] of s.fonts)f.font.add(new Option(name,id));
 if(s.upd){const b=document.getElementById('updbox');b.style.borderColor='#f5c846';b.scrollIntoView();document.getElementById('wpass').focus();}
 document.getElementById('histinfo').textContent=s.hist?`${s.hist} saved game${s.hist>1?'s':''} (the Dial keeps the last 10).`:'No games saved yet.';
 document.getElementById('ver').textContent=`Firmware ${s.version} \u00b7 ${s.board} \u00b7 ${s.ap}`;
 for(const [k,v] of Object.entries(s)){const e=f.elements[k];if(!e)continue;
  if(e.type==='checkbox')e.checked=!!v;else e.value=v;}
}).catch(()=>say('Could not load settings',false));
f.onsubmit=e=>{e.preventDefault();const d=new URLSearchParams();
 for(const e of f.elements){if(!e.name)continue;d.append(e.name,e.type==='checkbox'?(e.checked?1:0):e.value);}
 fetch('/api/save',{method:'POST',body:d}).then(r=>r.text().then(t=>say(r.ok?'Saved':t,r.ok)))
 .catch(()=>say('Save failed',false));};
document.getElementById('up').onclick=()=>{const file=document.getElementById('bin').files[0];
 if(!file){say('Choose a .bin file first',false);return}
 const pr=document.getElementById('pr'),x=new XMLHttpRequest(),fd=new FormData();fd.append('bin',file);
 pr.style.display='block';x.upload.onprogress=e=>{if(e.lengthComputable)pr.value=100*e.loaded/e.total};
 x.onload=()=>say(x.status==200?'Installed. The Dial is restarting.':'Install failed: '+x.responseText,x.status==200);
 x.onerror=()=>say('Upload failed',false);x.open('POST','/update');x.send(fd);};
document.getElementById('updnow').onclick=()=>{const d=new URLSearchParams();
 d.append('wssid',f.wssid.value);d.append('repo',f.repo.value);d.append('wpass',document.getElementById('wpass').value);
 fetch('/api/update',{method:'POST',body:d}).then(r=>r.text().then(t=>say(r.ok?'Checking for updates. Watch the Dial; this page will disconnect.':t,r.ok)))
 .catch(()=>say('Could not reach the Dial',false));};
document.getElementById('done').onclick=()=>fetch('/api/exit',{method:'POST'}).then(()=>say('Restarting the Dial. You can leave this page.',true));
</script></body></html>)HTML";
