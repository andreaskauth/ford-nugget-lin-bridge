/*
 * Ford Nugget LIN-Bus MITSCHNITT v1.0  (nur mithoeren, sendet nie)
 *
 * Zweck: Den Busverkehr des Originaldisplays vollstaendig aufzeichnen
 *        (jedes Byte mit Zeitstempel), um Zeitplan, Pruefsummen und
 *        Kodierungen fuer die neue Master-Firmware zu belegen.
 *
 * Hardware wie v10.3: ESP32-DevKitC + FST T151 (TJA1020)
 *   Modul TX  -> GPIO16 (Empfang)
 *   Modul RX  <- GPIO17 (wird hier dauerhaft HIGH gehalten = Bus frei)
 *   Modul SLP <- GPIO4  (HIGH = Transceiver wach)
 *
 * Sicherheit:
 *   - Der UART wird OHNE Sendepin gestartet, es gibt keinen Sendecode.
 *   - GPIO17 ist ein normaler Ausgang auf HIGH. Der Transceiver bleibt
 *     damit rezessiv, auch wenn die Leitung GPIO17 -> Modul gesteckt ist.
 *
 * WLAN: nutzt die im ESP gespeicherten Zugangsdaten der v10.3.
 *       Ohne Verbindung nach 60 s: Hotspot "NuggetMitschnitt" / nugget12,
 *       Seite dann unter http://192.168.4.1
 * Web:  http://nugget.local   (Live-Ansicht, Marker, Download, OTA)
 * OTA:  http://nugget.local/update  (zurueck zur v10.3 auf demselben Weg)
 *
 * Kein MQTT: die Home-Assistant-Entitaeten sind waehrend des Mitschnitts
 * "nicht verfuegbar".
 */

#include <WiFi.h>
#include <WebServer.h>
#include <ESPmDNS.h>
#include <Update.h>
#include <esp_ota_ops.h>

#define FW_VERSION   "Mitschnitt v1.0"

#define LIN_RX_PIN   16
#define LIN_TX_PIN   17     // nur als HIGH-Ausgang, nie am UART
#define LIN_SLP_PIN   4
#define LIN_BAUD     19200

// Nur noetig, falls im ESP keine WLAN-Daten gespeichert sind:
#define FALLBACK_SSID ""
#define FALLBACK_PASS ""

#define AP_SSID      "NuggetMitschnitt"
#define AP_PASS      "nugget12"

// ------------------------------------------------------------------
// Ringpuffer: ein 32-Bit-Wort je Ereignis
//   Bit  0..7   Byte (bei Sonder-Eintrag: Typ/Marker-Nummer)
//   Bit  8      Break wurde vor diesem Byte erkannt
//   Bit  9      UART-Fehler (Frame/Parity/Overflow) vor diesem Byte
//   Bit 10      Sonder-Eintrag (kein Busbyte): Byte 0 = Zeit-Tick,
//               Byte 1..255 = Marker-Nummer
//   Bit 11..31  Zeit seit vorigem Eintrag in Mikrosekunden (max ~2,09 s)
// ------------------------------------------------------------------
#define RING_SIZE   8192u            // Zweierpotenz
#define RING_MASK   (RING_SIZE - 1u)
#define DT_MAX      0x1FFFFFu
#define REC_MAX     1500u            // Eintraege je Abruf

static uint32_t*         ring      = nullptr;
static volatile uint32_t ringHead  = 0;      // laufende Nummer des naechsten Eintrags
static volatile uint32_t lastUs    = 0;
static volatile uint8_t  pendFlags = 0;
static volatile uint32_t cntBytes  = 0, cntBreaks = 0, cntErrs = 0;
static portMUX_TYPE      ringMux   = portMUX_INITIALIZER_UNLOCKED;

static uint32_t outBuf[4 + REC_MAX];

WebServer server(80);
static bool          apActive    = false;
static bool          mdnsStarted = false;
static unsigned long bootMs      = 0;

// Muss mit gehaltenem ringMux aufgerufen werden
static inline void pushLocked(uint8_t b, uint8_t flags, uint32_t nowUs) {
  uint32_t dt = nowUs - lastUs;
  lastUs = nowUs;
  if (dt > DT_MAX) dt = DT_MAX;
  ring[ringHead & RING_MASK] = (dt << 11) | ((uint32_t)(flags & 0x07) << 8) | b;
  ringHead++;
}

// ------------------------------------------------------------------
// UART-Empfang (laeuft in der UART-Ereignis-Task des Arduino-Kerns)
// ------------------------------------------------------------------
static void onLinRx() {
  uint32_t now = micros();
  while (Serial2.available()) {
    int v = Serial2.read();
    if (v < 0) break;
    portENTER_CRITICAL(&ringMux);
    pushLocked((uint8_t)v, pendFlags & 0x03, now);
    pendFlags = 0;
    portEXIT_CRITICAL(&ringMux);
    cntBytes++;
  }
}

static void onLinErr(hardwareSerial_error_t e) {
  portENTER_CRITICAL(&ringMux);
  if (e == UART_BREAK_ERROR) { pendFlags |= 0x01; cntBreaks++; }
  else                       { pendFlags |= 0x02; cntErrs++;   }
  portEXIT_CRITICAL(&ringMux);
}

// ------------------------------------------------------------------
// HTTP: Rohdaten abholen   GET /rec?from=<laufende Nummer>
// Antwort binaer: 4 x uint32 Kopf (from, count, head, lost) + count x uint32
// ------------------------------------------------------------------
static void handleRec() {
  uint32_t from = (uint32_t)strtoul(server.arg("from").c_str(), nullptr, 10);
  uint32_t lost = 0, count = 0, head;
  portENTER_CRITICAL(&ringMux);
  head = ringHead;
  if (from > head) from = head;                       // nach Neustart des ESP
  if (head - from > RING_SIZE) { lost = head - from - RING_SIZE; from = head - RING_SIZE; }
  count = head - from;
  if (count > REC_MAX) count = REC_MAX;
  for (uint32_t i = 0; i < count; i++) outBuf[4 + i] = ring[(from + i) & RING_MASK];
  portEXIT_CRITICAL(&ringMux);
  outBuf[0] = from; outBuf[1] = count; outBuf[2] = head; outBuf[3] = lost;
  server.sendHeader("Cache-Control", "no-store");
  server.send_P(200, "application/octet-stream", (const char*)outBuf, (4 + count) * 4);
}

static void handleStat() {
  char buf[320];
  snprintf(buf, sizeof(buf),
    "{\"fw\":\"%s\",\"head\":%u,\"bytes\":%u,\"breaks\":%u,\"errs\":%u,"
    "\"uptime\":%lu,\"rssi\":%d,\"heap\":%u,\"ap\":%s,\"ip\":\"%s\"}",
    FW_VERSION, (unsigned)ringHead, (unsigned)cntBytes, (unsigned)cntBreaks, (unsigned)cntErrs,
    (unsigned long)(millis() / 1000UL), (int)WiFi.RSSI(), (unsigned)ESP.getFreeHeap(),
    apActive ? "true" : "false",
    (WiFi.status() == WL_CONNECTED ? WiFi.localIP() : WiFi.softAPIP()).toString().c_str());
  server.sendHeader("Cache-Control", "no-store");
  server.send(200, "application/json", buf);
}

// Marker in den Datenstrom setzen   GET /mark?id=1..255
static void handleMark() {
  int id = server.arg("id").toInt();
  if (id < 1 || id > 255) { server.send(400, "application/json", "{\"ok\":false}"); return; }
  uint32_t seq;
  portENTER_CRITICAL(&ringMux);
  seq = ringHead;
  pushLocked((uint8_t)id, 0x04, micros());
  portEXIT_CRITICAL(&ringMux);
  char buf[48]; snprintf(buf, sizeof(buf), "{\"ok\":true,\"seq\":%u}", (unsigned)seq);
  server.send(200, "application/json", buf);
}

static void handleRestart() {
  server.send(200, "application/json", "{\"ok\":true}");
  delay(300);
  ESP.restart();
}

// ------------------------------------------------------------------
// OTA (wie v10.3)
// ------------------------------------------------------------------
static const char OTA_PAGE[] PROGMEM = R"rawhtml(<!DOCTYPE html>
<html><head><meta charset="UTF-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>OTA Update</title>
<style>body{font-family:-apple-system,Segoe UI,Roboto,sans-serif;background:#0f1524;color:#e7ecf5;padding:24px}
.box{background:#1a2234;border:1px solid rgba(255,255,255,.08);border-radius:14px;padding:20px;max-width:480px}
a{color:#f59e0b}button{background:#f59e0b;color:#1a1204;border:none;border-radius:10px;padding:10px 18px;font-weight:700;cursor:pointer}
input{color:#e7ecf5;margin:14px 0;display:block}progress{width:100%;height:18px}#msg{margin-top:10px;font-size:13px}</style></head><body>
<p><a href="/">&larr; Zur&uuml;ck</a></p>
<div class="box"><h2>Firmware per OTA</h2>
<p>.bin ausw&auml;hlen (z.&nbsp;B. die v10.3, um zur&uuml;ckzukehren).</p>
<input type="file" id="bin" accept=".bin"><button onclick="up()">Flashen</button>
<div id="p" style="display:none;margin-top:14px"><progress id="bar" value="0" max="100"></progress><div id="msg"></div></div></div>
<script>
function up(){const f=document.getElementById('bin').files[0];if(!f)return;
const fd=new FormData();fd.append('firmware',f);document.getElementById('p').style.display='block';
const x=new XMLHttpRequest();x.open('POST','/update',true);
x.upload.onprogress=e=>{if(e.lengthComputable){const p=Math.round(e.loaded/e.total*100);document.getElementById('bar').value=p;document.getElementById('msg').textContent=p+' %';}};
x.onload=()=>{document.getElementById('msg').textContent=x.status===200?'OK, Neustart...':'Fehler: '+x.responseText;if(x.status===200)setTimeout(()=>location.href='/',8000);};
x.onerror=()=>{document.getElementById('msg').textContent='Verbindungsfehler';};x.send(fd);}
</script></body></html>)rawhtml";

static void handleUpdateGet() { server.send_P(200, "text/html", OTA_PAGE); }

static void handleUpdatePost() {
  if (Update.hasError()) {
    server.send(500, "text/plain", String("Update fehlgeschlagen: ") + Update.errorString());
  } else {
    server.send(200, "text/plain", "OK");
    delay(500);
    ESP.restart();
  }
}

static void handleUpdateUpload() {
  HTTPUpload& up = server.upload();
  if (up.status == UPLOAD_FILE_START) {
    Serial.printf("[OTA] Start: %s\n", up.filename.c_str());
    Update.begin(UPDATE_SIZE_UNKNOWN);
  } else if (up.status == UPLOAD_FILE_WRITE) {
    Update.write(up.buf, up.currentSize);
  } else if (up.status == UPLOAD_FILE_END) {
    if (Update.end(true)) Serial.printf("[OTA] OK: %u Bytes\n", (unsigned)up.totalSize);
  }
}

// ------------------------------------------------------------------
// Hauptseite
// ------------------------------------------------------------------
static const char MAIN_PAGE[] PROGMEM = R"rawhtml(<!DOCTYPE html>
<html lang="de"><head><meta charset="UTF-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>Nugget LIN Mitschnitt</title>
<style>
:root{--bg:#0f1524;--card:#1a2234;--card2:#232d44;--line:rgba(255,255,255,.08);--acc:#f59e0b;--ok:#34d399;--err:#f87171;--mut:#8b96ab;
--mono:ui-monospace,Consolas,'Cascadia Code',monospace}
*{box-sizing:border-box}body{font-family:-apple-system,'Segoe UI',Roboto,sans-serif;background:var(--bg);color:#e7ecf5;margin:0;padding:14px}
h1{font-size:19px;margin:0 0 4px}.sub{color:var(--mut);font-size:12px;margin-bottom:12px}
.row{display:flex;gap:8px;flex-wrap:wrap;margin-bottom:12px}
.stat{background:var(--card);border:1px solid var(--line);border-radius:10px;padding:7px 12px;font-size:12px;color:var(--mut)}
.stat b{color:#fff;font-family:var(--mono)}
button,.btn{background:var(--card2);color:#e7ecf5;border:1px solid var(--line);border-radius:10px;padding:10px 14px;font-size:13px;font-weight:600;cursor:pointer;text-decoration:none}
button.pri{background:var(--acc);border-color:var(--acc);color:#1a1204}
button.rec{background:#b91c1c;border-color:#b91c1c;color:#fff}
.card{background:var(--card);border:1px solid var(--line);border-radius:14px;padding:12px;margin-bottom:12px}
.card h3{margin:0 0 8px;font-size:13px;color:var(--acc)}
table{width:100%;border-collapse:collapse;font-family:var(--mono);font-size:12px}
th{text-align:left;color:var(--mut);font-size:10.5px;text-transform:uppercase;letter-spacing:.5px;padding:6px 8px;border-bottom:1px solid var(--line)}
td{padding:5px 8px;border-bottom:1px solid rgba(255,255,255,.04);white-space:nowrap}
.g{color:var(--ok)}.r{color:var(--err)}.m{color:var(--mut)}
.marks button{margin:0 6px 6px 0}
#marklog{font-family:var(--mono);font-size:12px;color:var(--mut);max-height:120px;overflow:auto}
.warn{background:rgba(251,191,36,.08);border:1px solid rgba(251,191,36,.35);color:#fbbf24;border-radius:10px;padding:8px 12px;font-size:12px;margin-bottom:12px}
</style></head><body>
<h1>Nugget LIN-Bus Mitschnitt</h1>
<div class="sub">Nur mith&ouml;ren. Dieses Programm sendet nicht auf den Bus. <span id="fw"></span></div>
<div class="row">
  <div class="stat">Aufnahme: <b id="recState">l&auml;uft</b></div>
  <div class="stat">Dauer: <b id="dur">0 s</b></div>
  <div class="stat">Bytes: <b id="nb">0</b></div>
  <div class="stat">Frames: <b id="nf">0</b></div>
  <div class="stat">Frames/s: <b id="fps">0</b></div>
  <div class="stat">Breaks: <b id="brk">0</b></div>
  <div class="stat">UART-Fehler: <b id="uerr">0</b></div>
  <div class="stat">Verloren: <b id="lost">0</b></div>
  <div class="stat">WLAN: <b id="rssi">--</b></div>
</div>
<div id="lostWarn" class="warn" style="display:none">Es gingen Daten verloren (Seite zu lange nicht abgerufen). F&uuml;r einen sauberen Mitschnitt &bdquo;Neu starten&ldquo; dr&uuml;cken und die Seite offen lassen.</div>
<div class="row">
  <button class="pri" onclick="resetCap()">Neu starten</button>
  <button id="btnPause" onclick="togglePause()">Aufnahme anhalten</button>
  <button onclick="dlRaw()">Download Rohdaten (CSV)</button>
  <button onclick="dlFrames()">Download Frames (CSV)</button>
  <a class="btn" href="/update">OTA Update</a>
</div>
<div class="card"><h3>Marker setzen (direkt vor der Bedienung am Display dr&uuml;cken)</h3>
  <div class="marks" id="marks"></div>
  <div class="row" style="margin:6px 0 8px"><input id="mtxt" placeholder="eigener Marker" style="flex:1;min-width:160px;background:var(--card2);border:1px solid var(--line);border-radius:10px;color:#e7ecf5;padding:9px 12px">
  <button onclick="markCustom()">Setzen</button></div>
  <div id="marklog"></div>
</div>
<div class="card"><h3>Frames nach ID</h3>
<div style="overflow-x:auto"><table><thead><tr><th>ID</th><th>Anzahl</th><th>Abstand ms</th><th>Bytes</th><th>Letzte Daten</th><th>Pr&uuml;fsumme</th><th>Antwort nach</th></tr></thead>
<tbody id="tb"></tbody></table></div></div>
<script>
'use strict';
const PRE=['Licht AN','Licht AUS','Pumpe AN','Pumpe AUS','Kuehlbox Stufe 1','Kuehlbox Stufe 3','Kuehlbox Stufe 5','Kuehlbox AUS',
 'Heizung Soll 20','Heizung Soll 22','Heizung AN','Heizung AUS','Zuendung AN','Zuendung AUS','Landstrom AN','Landstrom AUS'];
let next=0,paused=false,lostTotal=0,tAbs=0,started=false;
let R_t=[],R_b=[],R_f=[];            // Rohdaten: Zeit us, Byte, Flags
let frames=[],cur=null,lastByteT=0,markers=[],markLabels={},markCnt=0,stats={};
function hex(v){return v.toString(16).toUpperCase().padStart(2,'0');}
function pidOk(p){const i=p&0x3f;const p0=((i)^(i>>1)^(i>>2)^(i>>4))&1;const p1=(~((i>>1)^(i>>3)^(i>>4)^(i>>5)))&1;return p===(i|(p0<<6)|(p1<<7));}
function csum(bytes,start){let s=start;for(const b of bytes){s+=b;if(s>255)s-=255;}return (~s)&0xff;}
function closeFrame(){
  if(!cur)return;
  const f=cur;cur=null;
  if(f.bytes.length<1){return;}
  f.pid=f.bytes[0];f.id=f.pid&0x3f;f.par=pidOk(f.pid);
  const rest=f.bytes.slice(1);
  f.n=Math.max(0,rest.length-1);f.data=rest.slice(0,f.n);f.cs=rest.length?rest[rest.length-1]:null;
  f.cl=(f.cs!==null&&f.n>0)?(csum(f.data,0)===f.cs):false;
  f.en=(f.cs!==null&&f.n>0)?(csum(f.data,f.pid)===f.cs):false;
  frames.push(f);
  let s=stats[f.id];if(!s){s=stats[f.id]={c:0,last:0,sumdt:0,ndt:0,cl:0,en:0,bad:0,hdr:0};}
  if(s.c>0){s.sumdt+=(f.t-s.last);s.ndt++;}
  s.c++;s.last=f.t;s.f=f;
  if(rest.length===0)s.hdr++;else if(f.cl&&f.en){s.cl++;s.en++;}else if(f.cl)s.cl++;else if(f.en)s.en++;else s.bad++;
}
function addData(t,b,gap){
  if(!cur)return;
  if(cur.bytes.length===1&&cur.resp===null)cur.resp=gap;
  if(cur.bytes.length<12){cur.bytes.push(b);cur.tl=t;}
}
// Frame-Anfang = 0x00 gefolgt von 0x55, davor Break-Meldung oder Pause.
// Ein 0x00 wird deshalb erst beim naechsten Byte eingeordnet (cand).
let cand=null;
function feed(t,b,fl){
  if(fl&4){ if(b>0){markers.push({t:t,id:b,label:markLabels[b]||('Marker '+b)});} return; }
  const gap=t-lastByteT;lastByteT=t;
  if(cand){
    const c=cand;cand=null;
    const brk=(c.fl&1)||(fl&1);
    if(b===0x55&&gap<3000&&(brk||c.gap>1500||!cur)){closeFrame();cur={t:c.t,bytes:[],tl:t,resp:null};return;}
    addData(c.t,0x00,c.gap);
  }
  if(cur&&gap>8000)closeFrame();
  if(b===0x55&&(fl&1)){closeFrame();cur={t:t,bytes:[],tl:t,resp:null};return;}
  if(b===0x00){cand={t:t,gap:gap,fl:fl};return;}
  addData(t,b,gap);
}
async function poll(){
  if(paused){setTimeout(poll,400);return;}
  try{
    const r=await fetch('/rec?from='+next);const buf=await r.arrayBuffer();const dv=new DataView(buf);
    const from=dv.getUint32(0,true),count=dv.getUint32(4,true),head=dv.getUint32(8,true),lost=dv.getUint32(12,true);
    if(!started){started=true;next=head;setTimeout(poll,150);return;}   // erst ab jetzt aufzeichnen
    if(lost>0){lostTotal+=lost;document.getElementById('lostWarn').style.display='block';}
    for(let i=0;i<count;i++){
      const w=dv.getUint32(16+i*4,true);const b=w&0xff,fl=(w>>>8)&7,dt=w>>>11;
      tAbs+=dt;R_t.push(tAbs);R_b.push(b);R_f.push(fl);feed(tAbs,b,fl);
    }
    next=from+count;
    setTimeout(poll,(head-next)>200?20:250);
  }catch(e){setTimeout(poll,1000);}
}
function render(){
  if(cur&&(tAbs-cur.tl)>8000)closeFrame();
  document.getElementById('nb').textContent=R_b.length;
  document.getElementById('nf').textContent=frames.length;
  document.getElementById('dur').textContent=(tAbs/1e6).toFixed(0)+' s';
  document.getElementById('lost').textContent=lostTotal;
  const win=frames.filter(f=>f.t>tAbs-5e6).length;document.getElementById('fps').textContent=(win/5).toFixed(1);
  let h='';
  Object.keys(stats).map(Number).sort((a,b)=>a-b).forEach(id=>{
    const s=stats[id],f=s.f;const per=s.ndt?(s.sumdt/s.ndt/1000).toFixed(0):'--';
    let cs='<span class="m">nur Kopf</span>';
    if(f.n>0){cs='';
      if(s.en>0&&s.en>=s.cl)cs='<span class="g">erweitert</span>';
      if(s.cl>s.en)cs='<span class="g">klassisch</span>';
      if(s.cl===s.en&&s.cl>0)cs='<span class="g">beide passen</span>';
      if(s.bad>0)cs+=' <span class="r">'+s.bad+' Fehler</span>';}
    h+='<tr><td>0x'+hex(id)+(f.par?'':' <span class="r">P!</span>')+'</td><td>'+s.c+'</td><td>'+per+'</td><td>'+f.n+'</td><td>'+
      f.data.map(hex).join(' ')+'</td><td>'+cs+'</td><td class="m">'+(f.resp!==null&&f.n>0?(f.resp/1000).toFixed(1)+' ms':'--')+'</td></tr>';
  });
  document.getElementById('tb').innerHTML=h||'<tr><td colspan="7" class="m">Noch keine Frames. L&auml;uft das Display als Master?</td></tr>';
}
async function stat(){
  try{const d=await (await fetch('/stat')).json();
    document.getElementById('brk').textContent=d.breaks;document.getElementById('uerr').textContent=d.errs;
    document.getElementById('rssi').textContent=d.ap?'Hotspot':(d.rssi+' dBm');document.getElementById('fw').textContent=d.fw;
  }catch(e){}
}
function resetCap(){R_t=[];R_b=[];R_f=[];frames=[];cur=null;cand=null;markers=[];stats={};tAbs=0;lastByteT=0;lostTotal=0;started=false;
  document.getElementById('lostWarn').style.display='none';document.getElementById('marklog').textContent='';render();}
function togglePause(){paused=!paused;if(!paused){started=false;}
  document.getElementById('btnPause').textContent=paused?'Aufnahme fortsetzen':'Aufnahme anhalten';
  document.getElementById('recState').textContent=paused?'angehalten':'läuft';}
async function mark(label){
  markCnt=(markCnt%255)+1;const id=markCnt;markLabels[id]=label;
  try{await fetch('/mark?id='+id);
    const d=document.getElementById('marklog');d.textContent=(tAbs/1e6).toFixed(1)+' s  '+label+'\n'+d.textContent;d.style.whiteSpace='pre';
  }catch(e){}
}
function markCustom(){const v=document.getElementById('mtxt').value.trim();if(v){mark(v);document.getElementById('mtxt').value='';}}
function save(name,txt){const a=document.createElement('a');a.href=URL.createObjectURL(new Blob([txt],{type:'text/csv'}));a.download=name;a.click();}
function stamp(){const d=new Date();const p=n=>String(n).padStart(2,'0');return d.getFullYear()+p(d.getMonth()+1)+p(d.getDate())+'_'+p(d.getHours())+p(d.getMinutes());}
function dlRaw(){
  const out=['t_us;byte;break;fehler;sonder;marker'];
  for(let i=0;i<R_b.length;i++){const fl=R_f[i];
    out.push(R_t[i]+';'+hex(R_b[i])+';'+(fl&1)+';'+((fl>>1)&1)+';'+((fl>>2)&1)+';'+((fl&4)&&R_b[i]>0?(markLabels[R_b[i]]||''):''));}
  save('nugget_mitschnitt_roh_'+stamp()+'.csv',out.join('\n'));
}
function dlFrames(){
  if(cur&&(tAbs-cur.tl)>8000)closeFrame();
  const rows=[];
  frames.forEach(f=>rows.push({t:f.t,s:(f.t/1000).toFixed(2)+';0x'+hex(f.id)+';'+hex(f.pid)+';'+(f.par?1:0)+';'+f.n+';'+f.data.map(hex).join(' ')+';'+
    (f.cs===null?'':hex(f.cs))+';'+(f.cl?1:0)+';'+(f.en?1:0)+';'+(f.resp!==null&&f.n>0?f.resp:'')+';'}));
  markers.forEach(m=>rows.push({t:m.t,s:(m.t/1000).toFixed(2)+';MARKER;;;;;;;;;'+m.label}));
  rows.sort((a,b)=>a.t-b.t);
  save('nugget_mitschnitt_frames_'+stamp()+'.csv','t_ms;id;pid;paritaet_ok;n;daten;pruefsumme;klassisch_ok;erweitert_ok;antwort_us;marker\n'+rows.map(r=>r.s).join('\n'));
}
const mk=document.getElementById('marks');PRE.forEach(l=>{const b=document.createElement('button');b.textContent=l;b.onclick=()=>mark(l);mk.appendChild(b);});
poll();setInterval(render,700);setInterval(stat,2000);stat();
</script></body></html>)rawhtml";

static void handleRoot() { server.send_P(200, "text/html", MAIN_PAGE); }

// ------------------------------------------------------------------
// WLAN
// ------------------------------------------------------------------
static void wifiStart() {
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  if (strlen(FALLBACK_SSID) > 0) WiFi.begin(FALLBACK_SSID, FALLBACK_PASS);
  else                           WiFi.begin();          // gespeicherte Zugangsdaten der v10.3
}

static void wifiTick() {
  static unsigned long lastChk = 0;
  unsigned long now = millis();
  if (now - lastChk < 2000) return;
  lastChk = now;
  if (WiFi.status() == WL_CONNECTED) {
    if (!mdnsStarted) {
      if (MDNS.begin("nugget")) { MDNS.addService("http", "tcp", 80); mdnsStarted = true; }
      Serial.println("[WiFi] Verbunden: " + WiFi.localIP().toString());
    }
    return;
  }
  mdnsStarted = false;
  if (!apActive && (now - bootMs) > 60000UL) {
    // Kein WLAN: Hotspot oeffnen, damit Seite und OTA erreichbar bleiben
    WiFi.mode(WIFI_AP_STA);
    WiFi.softAP(AP_SSID, AP_PASS);
    apActive = true;
    Serial.println("[WiFi] Hotspot " AP_SSID " aktiv: " + WiFi.softAPIP().toString());
  }
}

// ------------------------------------------------------------------
// SETUP / LOOP
// ------------------------------------------------------------------
void setup() {
  // Zuerst den Bus sichern: Sendeeingang des Transceivers auf rezessiv
  pinMode(LIN_TX_PIN, OUTPUT);
  digitalWrite(LIN_TX_PIN, HIGH);
  pinMode(LIN_SLP_PIN, OUTPUT);
  digitalWrite(LIN_SLP_PIN, HIGH);

  Serial.begin(115200);
  Serial.println("\n=== Nugget LIN " FW_VERSION " (nur mithoeren) ===");
  bootMs = millis();

  ring = (uint32_t*)malloc(RING_SIZE * sizeof(uint32_t));
  if (!ring) { Serial.println("[ERR] Kein Speicher fuer Ringpuffer"); delay(3000); ESP.restart(); }
  lastUs = micros();

  // UART nur mit Empfangspin. Jedes Byte soll sofort gemeldet werden.
  Serial2.setRxBufferSize(1024);
  Serial2.setRxFIFOFull(1);
  Serial2.begin(LIN_BAUD, SERIAL_8N1, LIN_RX_PIN, -1);
  Serial2.setRxFIFOFull(1);
  Serial2.onReceiveError(onLinErr);
  Serial2.onReceive(onLinRx, false);

  // Falls der Kern den Sendepin doch belegt hat: wieder als HIGH-Ausgang setzen
  pinMode(LIN_TX_PIN, OUTPUT);
  digitalWrite(LIN_TX_PIN, HIGH);

  wifiStart();

  server.on("/",        HTTP_GET, handleRoot);
  server.on("/rec",     HTTP_GET, handleRec);
  server.on("/stat",    HTTP_GET, handleStat);
  server.on("/mark",    HTTP_GET, handleMark);
  server.on("/restart", HTTP_GET, handleRestart);
  server.on("/update",  HTTP_GET,  handleUpdateGet);
  server.on("/update",  HTTP_POST, handleUpdatePost, handleUpdateUpload);
  server.begin();

  // Falls der Bootloader auf Bestaetigung wartet: Firmware als gueltig markieren
  esp_ota_mark_app_valid_cancel_rollback();
  Serial.println("[SYS] bereit");
}

void loop() {
  server.handleClient();
  wifiTick();

  // Zeit-Tick, damit die Zeitachse auch bei stillem Bus stimmt
  uint32_t now = micros();
  if ((uint32_t)(now - lastUs) > 1000000UL) {
    portENTER_CRITICAL(&ringMux);
    now = micros();
    if ((uint32_t)(now - lastUs) > 1000000UL) pushLocked(0, 0x04, now);
    portEXIT_CRITICAL(&ringMux);
  }
  delay(1);
}
