/*
 * Ford Nugget LIN-Bus  v11.0   (Neubau des Buskerns)
 *
 * Grundlage: Westfalia-Displayfirmware V020300 und zwei Mitschnitte am
 * Fahrzeug vom 06.12.2026 (siehe NUGGET_LIN_PROTOKOLL.md).
 *
 * Hardware wie bisher: ESP32-DevKitC + FST T151 (TJA1020)
 *   Modul TX  -> GPIO16 (Empfang)
 *   Modul RX  <- GPIO17 (Senden)
 *   Modul SLP <- GPIO4  (HIGH = Transceiver wach)
 *   Frostkontakt (optional): GPIO27 gegen GND, Oeffner.
 *     geschlossen = kein Frost, offen = Frost ODER Drahtbruch.
 *   Summer (optional): GPIO26 ueber Transistor, aktiv oder passiv.
 *   Nachtschalter (optional): GPIO gegen GND, geschlossen = Nachtmodus.
 *     Drahtbruch = Normalbetrieb, Alarme bleiben hoerbar.
 *
 * Was anders ist als in v10.3
 *   - Der Bus laeuft in einer eigenen Task, unabhaengig von WLAN/MQTT/Web.
 *   - Zeitplan, Laengen und Pruefsummen wie das Originaldisplay.
 *   - Jeder Frame wird geprueft (Paritaet, Laenge, Pruefsumme). Ungueltiges
 *     wird verworfen. Jeder Wert hat ein Alter; alte Werte gelten als
 *     "unbekannt" und werden nie an die Heizung weitergegeben.
 *   - Nie zwei Master: Solange ein anderer Master sendet (Originaldisplay),
 *     hoert der ESP nur zu. Erst nach 8 s Ruhe uebernimmt er.
 *   - Sollwert Heizung: (T + 20) * 2. Raumtemperatur ohne Offset.
 *   - Heizungsstart wird ueber die Rueckmeldung 0x3A geprueft.
 *   - Pumpe: Schalter = Freigabe, Pumpe laeuft nur bei offenem Hahn.
 *   - Ladegeraet bekommt die Vorgabe des Batteriesensors (0x18).
 *   - Frostwaechter im ESP (Temperatur und/oder Kontakt), Vorrang vor allem.
 *   - Licht entfernt (im Fahrzeug nicht am Bus).
 *   - v11.1: Summer mit Tonmeldungen, Nachtmodus, Meldung "Stoerung" an HA.
 *   - MQTT-Namen und -Themen unveraendert. Unbekannte Werte = "unknown".
 *
 * Arduino IDE: Board "ESP32 Dev Module", Partition
 *   "Minimal SPIFFS (1.9MB APP with OTA)", Bibliothek "PubSubClient".
 *   WiFiManager wird nicht mehr benoetigt.
 * OTA: http://nugget.local/update   (Datei *.ino.bin)
 */

#include <WiFi.h>
#include <WebServer.h>
#include <ESPmDNS.h>
#include <Preferences.h>
#include <Update.h>
#include <PubSubClient.h>
#include <driver/uart.h>
#include <esp_ota_ops.h>
#include <esp_task_wdt.h>
#include <esp_timer.h>

#define FW_VERSION    "v11.1.1"

#define LIN_RX_PIN    16
#define LIN_TX_PIN    17
#define LIN_SLP_PIN    4
#define LIN_BAUD      19200

#define AP_SSID       "NuggetLIN"
#define AP_PASS       "nugget12"

#define MQTT_CLIENT   "nugget-lin-sniffer"
#define MQTT_PREFIX   "homeassistant"
#define MQTT_DEV      "nugget"

#define WDT_TIMEOUT_S 30

// Zeiten
#define MASTER_QUIET_MS   8000UL    // so lange muss der Bus fremdfrei sein
#define AGE_FAST_MS       3000UL    // Sensorwerte (kommen alle 0,17 bis 0,35 s)
#define AGE_HAHN_MS       1000UL
#define AGE_CHARGER_MS    1500UL
#define CYCLE_US          344000LL
#define PULSE_EVERY_MS    30000UL

// ------------------------------------------------------------------
// Einstellungen (NVS, Namensraum "nugcfg" wie v10.3)
// ------------------------------------------------------------------
struct NuggetCfg {
  bool    masterAuto;     // true: ESP uebernimmt, wenn kein anderer Master sendet
  bool    frostSw;        // Frostwaechter ueber Innentemperatur
  bool    frostKontakt;   // Frostwaechter ueber Kontakt
  uint8_t frostPin;       // GPIO des Kontakts
  int8_t  frostEin;       // Einschalten bei <= x Grad
  uint8_t frostSoll;      // Sollwert im Frostbetrieb
  uint8_t frostMinMin;    // Mindestlaufzeit in Minuten
  uint8_t bzTyp;          // Summer: 0 aus, 1 aktiv, 2 passiv
  uint8_t bzPin;          // GPIO des Summers
  uint8_t ntPin;          // GPIO des Nachtschalters, 0 = keiner
  char    mqttBroker[40];
  char    mqttPort[6];
  char    mqttUser[32];
  char    mqttPass[32];
};
NuggetCfg cfg;

// Bedienzustand
volatile bool    heizWunsch   = false;   // von Hand / HA
volatile bool    frostAktiv   = false;   // vom Frostwaechter
volatile uint8_t heizSollC    = 22;      // 15..28
volatile bool    heizIntensiv = false;
volatile uint8_t kuehlStufe   = 0;       // 0..5
uint8_t          kuehlLast    = 3;
volatile bool    pumpeFrei    = false;
volatile uint32_t heizSperreStart = 0;   // Neustart-Pause der Heizung: Beginn (millis)
volatile uint32_t heizSperreMs    = 0;   // Dauer, 0 = keine Pause
volatile uint8_t pulseFrames  = 3;

bool          saveDirty = false;
unsigned long saveDirtySince = 0;
unsigned long lastMqttPub = 0, lastMqttTry = 0;
WiFiClient    wifiClient;
PubSubClient  mqtt(wifiClient);

// GPIOs, wie sie beim Start gesetzt wurden (Aenderungen gelten nach Neustart)
uint8_t rtFrPin = 27, rtBzPin = 26, rtBzTyp = 0, rtNtPin = 0;

// ------------------------------------------------------------------
// Bus-Daten
// ------------------------------------------------------------------
struct FrameSt {
  uint8_t  d[8];
  uint8_t  n;
  bool     ok;
  uint32_t tOk;
  uint32_t cnt;
  uint32_t err;
};
FrameSt fr[64];
portMUX_TYPE frMux = portMUX_INITIALIZER_UNLOCKED;

struct BusStat {
  uint32_t headers, csErr, garbage, echoErr, txErr, fallbacks, masterStarts, cycles;
};
volatile BusStat bst;

#define BM_LISTEN 0
#define BM_MASTER 1
volatile uint8_t  busMode       = BM_LISTEN;
volatile uint32_t lastForeignMs = 0;
volatile bool     foreignEver   = false;
volatile uint32_t chargerSince  = 0;
volatile uint32_t linBeat       = 0;

// ------------------------------------------------------------------
// LIN Grundfunktionen
// ------------------------------------------------------------------
uint8_t linPid(uint8_t id) {
  uint8_t p0 = ((id >> 0) ^ (id >> 1) ^ (id >> 2) ^ (id >> 4)) & 1;
  uint8_t p1 = (~((id >> 1) ^ (id >> 3) ^ (id >> 4) ^ (id >> 5))) & 1;
  return (id & 0x3F) | (p0 << 6) | (p1 << 7);
}

// erweiterte Pruefsumme (ueber PID und Daten) - am Fahrzeug fuer alle Frames belegt
uint8_t linCs(uint8_t pid, const uint8_t* d, uint8_t n) {
  uint16_t s = pid;
  for (uint8_t i = 0; i < n; i++) { s += d[i]; if (s > 0xFF) s -= 0xFF; }
  return (uint8_t)(~s);
}

int8_t knownLen(uint8_t id) {
  switch (id) {
    case 0x01: case 0x02: case 0x39: case 0x3A: return 8;
    case 0x04: return 3;
    case 0x18: return 4;
    case 0x19: return 2;
    case 0x22: return 7;
    case 0x25: case 0x26: return 6;
    default:   return -1;
  }
}

bool frFresh(uint8_t id, uint32_t maxAge) {
  return fr[id].ok && (uint32_t)(millis() - fr[id].tOk) < maxAge;
}

// kopiert die Daten, liefert true wenn frisch und lang genug
bool frGet(uint8_t id, uint8_t* out, uint8_t minLen, uint32_t maxAge) {
  bool ok;
  portENTER_CRITICAL(&frMux);
  ok = fr[id].ok && fr[id].n >= minLen && (uint32_t)(millis() - fr[id].tOk) < maxAge;
  if (ok) memcpy(out, fr[id].d, 8);
  portEXIT_CRITICAL(&frMux);
  return ok;
}

// ------------------------------------------------------------------
// Empfang und Auswertung (LIN-Task)
// ------------------------------------------------------------------
static uint8_t  rb[40];
static uint8_t  rn = 0;
static int64_t  lastRxUs = 0;
static int16_t  curOwn = -1;        // ID des selbst gesendeten Kopfes, sonst -1
static uint8_t  curTx[8];
static uint8_t  curTxN = 0;         // >0: wir haben auch Daten gesendet
static uint8_t  troubleCnt = 0;
static uint32_t troubleWin = 0;

static void drainRx() {
  bool got = false;
  while (Serial2.available()) {
    int b = Serial2.read();
    if (b < 0) break;
    if (rn < sizeof(rb)) rb[rn++] = (uint8_t)b;
    got = true;
  }
  if (got) lastRxUs = esp_timer_get_time();
}

// Stoerung im Master-Betrieb: nach 4 Ereignissen in 2 s zurueck ins Mithoeren
static void trouble() {
  if (busMode != BM_MASTER) return;
  uint32_t now = millis();
  if ((uint32_t)(now - troubleWin) > 2000) { troubleWin = now; troubleCnt = 0; }
  if (++troubleCnt >= 4) {
    busMode = BM_LISTEN;
    lastForeignMs = now;
    bst.fallbacks = bst.fallbacks + 1;
    troubleCnt = 0;
  }
}

static void storeFrame(uint8_t id, const uint8_t* d, uint8_t n) {
  uint32_t now = millis();
  if (id == 0x19 && (!fr[id].ok || (uint32_t)(now - fr[id].tOk) > AGE_CHARGER_MS)) chargerSince = now;
  portENTER_CRITICAL(&frMux);
  memcpy(fr[id].d, d, n);
  for (uint8_t i = n; i < 8; i++) fr[id].d[i] = 0;
  fr[id].n = n; fr[id].tOk = now; fr[id].ok = true; fr[id].cnt++;
  portEXIT_CRITICAL(&frMux);
}

// wertet den Puffer aus (ein oder mehrere Frames) und leert ihn
static void evalBuf() {
  uint8_t i = 0;
  bool sawOwn = false;
  while (i < rn) {
    // Break (0x00) und bis zu 3 Stoerbytes vor dem Sync ueberspringen
    uint8_t skip = 0;
    while (i < rn && !(rb[i] == 0x55 && i + 1 < rn && linPid(rb[i + 1] & 0x3F) == rb[i + 1])) {
      if (rb[i] != 0x00) skip++;
      i++;
    }
    if (i >= rn) { if (skip) { bst.garbage = bst.garbage + 1; trouble(); } break; }
    if (skip > 3)  { bst.garbage = bst.garbage + 1; trouble(); }
    uint8_t pid = rb[i + 1], id = pid & 0x3F;
    i += 2;
    bst.headers = bst.headers + 1;
    bool own = (curOwn == (int16_t)id) && !sawOwn;
    if (own) sawOwn = true;
    else { lastForeignMs = millis(); foreignEver = true; trouble(); }

    uint8_t rest = rn - i;
    if (rest == 0) break;                                   // Kopf ohne Antwort
    bool nextHdr = (rest >= 2 && rb[i] == 0x00 && rb[i + 1] == 0x55);
    int8_t kl = knownLen(id);
    uint8_t n;
    if (kl > 0) {
      if (rest >= (uint8_t)(kl + 1)) n = (uint8_t)kl;
      else if (nextHdr) continue;
      else { fr[id].err++; bst.csErr = bst.csErr + 1; break; }
    } else {
      if (nextHdr) continue;
      if (rest < 2 || rest > 9) { fr[id].err++; bst.csErr = bst.csErr + 1; break; }
      n = rest - 1;
    }
    if (linCs(pid, rb + i, n) == rb[i + n]) {
      storeFrame(id, rb + i, n);
      if (own && curTxN && memcmp(rb + i, curTx, n) != 0) { bst.txErr = bst.txErr + 1; trouble(); }
    } else {
      fr[id].err++; bst.csErr = bst.csErr + 1;
      if (own && curTxN) { bst.txErr = bst.txErr + 1; trouble(); }
    }
    i += n + 1;
  }
  if (curOwn >= 0 && !sawOwn) { bst.echoErr = bst.echoErr + 1; trouble(); }   // eigenes Senden nicht gehoert
  rn = 0; curOwn = -1; curTxN = 0;
}

// wartet bis Zeitpunkt t; wertet Frames aus, sobald der Bus 1,5 ms still ist
// (nur im Mithoer-Betrieb; als Master wird erst vor dem naechsten Senden ausgewertet,
//  damit eine spaete Antwort nicht vom eigenen Kopf getrennt wird)
static void waitUntilUs(int64_t t) {
  for (;;) {
    drainRx();
    int64_t now = esp_timer_get_time();
    if (busMode == BM_LISTEN && rn && now - lastRxUs > 1500) evalBuf();
    if (now >= t) return;
    vTaskDelay(1);
  }
}

// ------------------------------------------------------------------
// Senden (nur im Master-Betrieb)
// ------------------------------------------------------------------
static void linSend(uint8_t id, const uint8_t* d, uint8_t n) {
  drainRx();
  if (rn || curOwn >= 0) evalBuf();
  if (busMode != BM_MASTER) return;

  uint8_t pid = linPid(id);
  // Break: 0x00 bei halber Baudrate = 9 Bit low = 18 Bitzeiten
  uart_set_baudrate(UART_NUM_2, LIN_BAUD / 2);
  Serial2.write((uint8_t)0x00);
  uart_wait_tx_done(UART_NUM_2, pdMS_TO_TICKS(20));
  uart_set_baudrate(UART_NUM_2, LIN_BAUD);
  delayMicroseconds(300);

  uint8_t buf[11]; uint8_t k = 0;
  buf[k++] = 0x55; buf[k++] = pid;
  if (d) { memcpy(buf + k, d, n); k += n; buf[k++] = linCs(pid, d, n); memcpy(curTx, d, n); curTxN = n; }
  else curTxN = 0;
  curOwn = id;
  Serial2.write(buf, k);
  uart_wait_tx_done(UART_NUM_2, pdMS_TO_TICKS(20));
  lastRxUs = esp_timer_get_time();
}

// 0x01: Display -> IO-Box
static void build01(uint8_t* d) {
  memset(d, 0, 8);
  uint8_t s[8];
  bool hahn = frGet(0x02, s, 8, AGE_HAHN_MS) && (s[7] & 0x01);
  if (pumpeFrei && hahn) d[0] |= 0x02;                       // Pumpe nur bei offenem Hahn
  if (pulseFrames) { d[0] |= 0x01; pulseFrames = pulseFrames - 1; }
  d[1] = (uint8_t)((kuehlStufe & 0x07) << 4);
  uint32_t now = millis();
  if (frFresh(0x19, AGE_CHARGER_MS) && (uint32_t)(now - chargerSince) > 3000) d[2] = 0x04;
}

// 0x18: Vorgabe an das Ladegeraet, nur solange es antwortet
static bool build18(uint8_t* d) {
  uint8_t a[8], b[8];
  if (!frFresh(0x19, AGE_CHARGER_MS)) return false;
  if (!frGet(0x25, a, 4, AGE_FAST_MS) || !frGet(0x22, b, 5, AGE_FAST_MS)) return false;
  d[0] = a[3]; d[1] = b[3]; d[2] = b[4]; d[3] = 0;
  return true;
}

bool heizEffektiv() {
  if (!(heizWunsch || frostAktiv)) return false;
  if (heizSperreMs && (uint32_t)(millis() - heizSperreStart) < heizSperreMs) return false;
  return true;
}

uint8_t heizSollEffektiv() {
  return frostAktiv && !heizWunsch ? cfg.frostSoll : heizSollC;
}

// 0x39: Befehl an die Heizung, wird immer gesendet
static void build39(uint8_t* d) {
  uint8_t s[8];
  bool an = heizEffektiv();
  uint16_t raum = 0xFFFE;                                    // ungueltig
  bool raumOk = frGet(0x02, s, 8, AGE_FAST_MS);
  if (raumOk) raum = (uint16_t)((120 - (int)s[0]) * 5 + 500); // T*10+500, T=(120-roh)/2
  d[0] = 0xFF;
  d[1] = an ? (raumOk ? 0x02 : 0x01) : 0x00;                 // Modus 1 = ohne Raumfuehler (aus Displaycode)
  d[2] = (uint8_t)((heizSollEffektiv() + 20) * 2);
  d[3] = raum & 0xFF; d[4] = raum >> 8;
  d[5] = 0; d[6] = 0;
  d[7] = heizIntensiv ? 0x80 : 0x00;
}

// Zeitplan wie das Originaldisplay (ohne die Teilnehmer, die es im Nugget nicht gibt)
struct PlanSlot { uint16_t offMs; uint8_t id; };
static const PlanSlot LIN_PLAN[] = {
  {  0, 0x01}, { 10, 0x02}, { 20, 0x04}, { 60, 0x18}, { 70, 0x19},
  {160, 0x01}, {170, 0x02}, {190, 0x22}, {200, 0x25}, {210, 0x26},
  {230, 0x39}, {240, 0x3A}
};

static void masterCycle() {
  int64_t t0 = esp_timer_get_time();
  for (uint8_t k = 0; k < sizeof(LIN_PLAN) / sizeof(LIN_PLAN[0]); k++) {
    waitUntilUs(t0 + (int64_t)LIN_PLAN[k].offMs * 1000);
    if (busMode != BM_MASTER) return;
    uint8_t d[8];
    switch (LIN_PLAN[k].id) {
      case 0x01: build01(d); linSend(0x01, d, 8); break;
      case 0x18: if (build18(d)) linSend(0x18, d, 4); break;
      case 0x39: build39(d); linSend(0x39, d, 8); break;
      default:   linSend(LIN_PLAN[k].id, NULL, 0); break;
    }
  }
  waitUntilUs(t0 + CYCLE_US);
  bst.cycles = bst.cycles + 1;
}

void linTask(void*) {
  esp_task_wdt_add(NULL);
  for (;;) {
    esp_task_wdt_reset();
    linBeat = linBeat + 1;
    if (busMode == BM_LISTEN) {
      waitUntilUs(esp_timer_get_time() + 20000);
      uint32_t now = millis();
      if (cfg.masterAuto && now > MASTER_QUIET_MS && (uint32_t)(now - lastForeignMs) > MASTER_QUIET_MS) {
        drainRx(); rn = 0; curOwn = -1; curTxN = 0;
        troubleCnt = 0; troubleWin = now;
        pulseFrames = 3;
        bst.masterStarts = bst.masterStarts + 1;
        busMode = BM_MASTER;
      }
    } else {
      if (!cfg.masterAuto) { busMode = BM_LISTEN; lastForeignMs = millis(); continue; }
      masterCycle();
    }
  }
}

// ------------------------------------------------------------------
// Werte (aus den Frames berechnet, mit Gueltigkeit)
// ------------------------------------------------------------------
struct Werte {
  bool  okSens;  float tInnen, tAussen, tKuehl; int wFrisch, wGrau; bool hahn;
  bool  okStat;  bool zuendung, motor, kompressor;
  bool  okBatt;  float bVolt, bAmp, bTemp;
  bool  okSoc;   float bSoc, bSoh;
  bool  okCap;   float bMax, bCap; int bCfg; bool bCal;
  bool  okHeiz;  float tAuslass; uint8_t hB6, hErr, hSollRoh;
  bool  okLader; float lStrom; bool landstrom;
  bool  okCmd39; uint8_t c39Modus; uint8_t c39Soll;   // was auf dem Bus an die Heizung geht
  bool  okCmd01; uint8_t c01Stufe;
  uint8_t plaus;                                     // Bitmaske unplausibler Werte, 0 = alles gut
};
Werte W;

void berechne() {
  uint8_t d[8];
  Werte w; memset(&w, 0, sizeof(w));
  if ((w.okSens = frGet(0x02, d, 8, AGE_FAST_MS))) {
    w.tInnen = (120.0f - d[0]) / 2.0f; w.tAussen = (120.0f - d[1]) / 2.0f; w.tKuehl = 25.0f - d[4];
    w.wFrisch = (d[5] & 0x0F) * 25; w.wGrau = ((d[5] >> 4) & 0x0F) * 25; w.hahn = d[7] & 0x01;
    if (w.tInnen  < -40 || w.tInnen  > 60) w.plaus |= 0x01;
    if (w.tAussen < -40 || w.tAussen > 60) w.plaus |= 0x02;
    if (w.tKuehl  < -30 || w.tKuehl  > 40) w.plaus |= 0x04;
    if ((d[5] & 0x0F) > 4 || (d[5] >> 4) > 4) w.plaus |= 0x08;
    // Spruenge: Lufttemperaturen aendern sich nicht um 3 K in 0,5 s
    if (W.okSens && !(w.plaus & 0x03) &&
        (fabsf(w.tInnen - W.tInnen) > 3.0f || fabsf(w.tAussen - W.tAussen) > 3.0f)) w.plaus |= 0x40;
    if (w.plaus & 0x01) w.okSens = false;            // unplausibel = ungueltig
  }
  if ((w.okStat = frGet(0x04, d, 3, AGE_FAST_MS))) {
    w.zuendung = d[0] & 0x01; w.motor = d[0] & 0x04; w.kompressor = (d[1] == 0x02);
  }
  if ((w.okBatt = frGet(0x22, d, 6, AGE_FAST_MS))) {
    uint32_t raw = (uint32_t)d[0] | ((uint32_t)d[1] << 8) | ((uint32_t)d[2] << 16);
    w.bAmp = ((float)raw - 2000000.0f) / 1000.0f;
    w.bVolt = ((uint16_t)d[3] | ((uint16_t)d[4] << 8)) / 1000.0f;
    w.bTemp = d[5] / 2.0f - 40.0f;
    if (w.bVolt < 9.0f || w.bVolt > 16.5f || w.bTemp < -40 || w.bTemp > 80) w.plaus |= 0x10;
  }
  if ((w.okSoc = frGet(0x25, d, 2, AGE_FAST_MS))) {
    w.bSoc = d[0] / 2.0f; w.bSoh = d[1] / 2.0f;
    if (w.bSoc > 100 || w.bSoh > 100) w.plaus |= 0x20;
  }
  if ((w.okCap = frGet(0x26, d, 6, AGE_FAST_MS))) {
    w.bMax = ((uint16_t)d[0] | ((uint16_t)d[1] << 8)) / 10.0f;
    w.bCap = ((uint16_t)d[2] | ((uint16_t)d[3] << 8)) / 10.0f;
    w.bCfg = d[4]; w.bCal = d[5] & 0x01;
  }
  if ((w.okHeiz = frGet(0x3A, d, 8, AGE_FAST_MS))) {
    w.hErr = d[1]; w.tAuslass = d[2] - 40.0f; w.hSollRoh = d[4]; w.hB6 = d[6];
  }
  if ((w.okLader = frGet(0x19, d, 2, AGE_CHARGER_MS))) { w.lStrom = d[0] / 2.0f; w.landstrom = d[1] & 0x08; }
  if ((w.okCmd39 = frGet(0x39, d, 8, AGE_FAST_MS))) { w.c39Modus = d[1]; w.c39Soll = d[2]; }
  if ((w.okCmd01 = frGet(0x01, d, 8, AGE_FAST_MS))) { w.c01Stufe = (d[1] >> 4) & 0x07; }
  W = w;
}

const char* heizStatusText() {
  if (!W.okHeiz) return "unbekannt";
  switch (W.hB6) { case 0x50: return "AN"; case 0x40: return "NACHLAUF"; case 0x20: return "UMLUFT"; case 0x00: return "AUS"; }
  return "unbekannt";
}

const char* heizFehlerText() {
  if (!W.okHeiz) return "Keine Antwort";
  switch (W.hErr) {
    case 0x00: return "--";
    case 0x01: return "Service fällig";
    case 0x02: return "Unterspannung";
    case 0x03: return "Überspannung";
    case 0x04: return "Kraftstoff";
    case 0x05: return "Wärmekreislauf";
    case 0x06: return "Defekt / verriegelt";
    case 0x07: return "Temperatur";
  }
  return "Fehler";
}

// ------------------------------------------------------------------
// Frostwaechter und Start-Ueberwachung der Heizung
// ------------------------------------------------------------------
char          frostText[48] = "AUS";
char          heizUeberw[48] = "--";
unsigned long frostSeit = 0, frostLetzterAusloeser = 0;
unsigned long sensOkZuletzt = 0;
unsigned long kontaktOffenSeit = 0;
bool          kontaktFrost = false;
unsigned long heizAnSeit = 0;
bool          heizWarAn = false;
uint8_t       heizVersuche = 0;

void frostTick() {
  unsigned long now = millis();
  if (W.okSens) sensOkZuletzt = now;

  // Kontakt: Oeffner gegen GND, interner Pull-up. HIGH = offen = Frost oder Drahtbruch. 5 s entprellt.
  if (cfg.frostKontakt) {
    if (digitalRead(rtFrPin) == HIGH) {
      if (!kontaktOffenSeit) kontaktOffenSeit = now ? now : 1;
      kontaktFrost = (now - kontaktOffenSeit) >= 5000;
    } else { kontaktOffenSeit = 0; kontaktFrost = false; }
  } else kontaktFrost = false;

  bool swFrost  = cfg.frostSw && W.okSens && W.tInnen <= (float)cfg.frostEin;
  bool sensWeg  = cfg.frostSw && !W.okSens && now > 300000UL && (now - sensOkZuletzt) > 300000UL;
  bool ausloeser = kontaktFrost || swFrost || sensWeg;

  if (ausloeser) {
    frostLetzterAusloeser = now;
    if (!frostAktiv) { frostAktiv = true; frostSeit = now; }
  } else if (frostAktiv) {
    bool minLauf = (now - frostSeit) >= (unsigned long)cfg.frostMinMin * 60000UL;
    bool warm    = !cfg.frostSw || !W.okSens || W.tInnen >= (float)cfg.frostEin + 3.0f;
    if (minLauf && warm && (now - frostLetzterAusloeser) > 60000UL) frostAktiv = false;
  }

  if (!cfg.frostSw && !cfg.frostKontakt) strlcpy(frostText, "AUS", sizeof(frostText));
  else if (!frostAktiv)                  strlcpy(frostText, "BEREIT", sizeof(frostText));
  else if (busMode != BM_MASTER)         strlcpy(frostText, (W.okCmd39 && W.c39Modus != 0) ? "FROST: Display heizt" : "ALARM: Frost, ESP ist nicht Master", sizeof(frostText));
  else snprintf(frostText, sizeof(frostText), "FROST: %s",
                kontaktFrost ? "Kontakt offen" : sensWeg ? "Innenfühler ausgefallen" : swFrost ? "Temperatur" : "Mindestlaufzeit");
}

// Folgt die Heizung dem Befehl? B6 != 0 heisst: sie meldet sich nicht als "aus".
// (Am Fahrzeug gesehen: 0x50 etwa 0,4 s nach dem Einschaltbefehl. Ob sie in einer
//  Regelpause einen anderen Wert meldet, ist unbekannt; deshalb zaehlt alles ausser 0.)
bool heizFolgt() { return W.okHeiz && W.hB6 != 0x00 && W.hErr < 2; }

bool heizProblem = false;        // soll laufen, folgt aber nicht (fuer den Alarm)
bool heizStartGemeldet = false;
bool nachtAktiv();
void bzSpiel(int8_t m);

// prueft, ob die Heizung dem Befehl folgt; als Master bei Fehlstart 20 s aus und neu.
// Als Mithoerer wird nur beobachtet, was das Display befiehlt.
void heizTick() {
  unsigned long now = millis();
  bool master = busMode == BM_MASTER;
  bool soll = master ? (heizWunsch || frostAktiv) : (W.okCmd39 && W.c39Modus != 0);
  heizProblem = false;
  if (!soll) { heizWarAn = false; heizVersuche = 0; heizStartGemeldet = false; strlcpy(heizUeberw, "--", sizeof(heizUeberw)); return; }
  if (!heizWarAn) { heizWarAn = true; heizAnSeit = now; }
  if (heizSperreMs && (uint32_t)(now - heizSperreStart) >= heizSperreMs) heizSperreMs = 0;

  // Raum schon waermer als der Sollwert: Stillstand kann eine Regelpause sein
  int  sollC = master ? heizSollEffektiv() : (W.c39Soll / 2 - 20);
  bool regelpause = W.okHeiz && W.hErr < 2 && W.okSens && W.tInnen >= (float)sollC;
  // fuer den Alarm: ab Einschalten durchgehend, auch waehrend Warten und Neustarts
  heizProblem = !heizFolgt() && !regelpause;

  if (master && !heizEffektiv()) {
    heizAnSeit = now;
    snprintf(heizUeberw, sizeof(heizUeberw), "ALARM: kein Start, Neustart %d", heizVersuche);
    return;
  }

  if (heizFolgt()) {
    strlcpy(heizUeberw, master ? "bestätigt" : "bestätigt (Display)", sizeof(heizUeberw));
    if (master && !heizStartGemeldet) { heizStartGemeldet = true; if (!nachtAktiv()) bzSpiel(3); }   // Dit-dit
    if (now - heizAnSeit > 600000UL) heizVersuche = 0;
    return;
  }
  if (now - heizAnSeit < 60000UL) { strlcpy(heizUeberw, "wartet auf Rückmeldung", sizeof(heizUeberw)); return; }

  if (regelpause) { strlcpy(heizUeberw, "Regelpause (Raum warm)", sizeof(heizUeberw)); return; }

  const char* grund = !W.okHeiz ? "Heizung antwortet nicht" : (W.hErr >= 2 ? heizFehlerText() : "kein Start");
  if (!master) { snprintf(heizUeberw, sizeof(heizUeberw), "ALARM: %s (Display)", grund); return; }
  if (heizVersuche < 3) {
    heizVersuche++;
    heizSperreStart = now; heizSperreMs = 20000UL;
    snprintf(heizUeberw, sizeof(heizUeberw), "ALARM: %s, Versuch %d", grund, heizVersuche + 1);
  } else {
    snprintf(heizUeberw, sizeof(heizUeberw), "ALARM: %s", grund);
    if (now - heizAnSeit > 900000UL) { heizVersuche = 0; heizSperreStart = now; heizSperreMs = 20000UL; }   // alle 15 min neu
  }
}

// ------------------------------------------------------------------
// Summer
// ------------------------------------------------------------------
#define BZ_AUS     0
#define BZ_AKTIV   1
#define BZ_PASSIV  2
#define BZ_LEDC_CH 0            // nur Core 2.x
#define TON_LO     1800
#define TON_HI     2700

struct TonSchritt { uint16_t f; uint16_t ms; };     // f = 0: Pause
struct TonMuster  { const TonSchritt* s; uint8_t n; };
#define DUETOT {TON_HI,120},{0,40},{TON_LO,600}
static const TonSchritt T_DUEDIT[]  = {{TON_LO,90},{0,30},{TON_HI,160}};
static const TonSchritt T_DUEDOT[]  = {{TON_HI,90},{0,30},{TON_LO,240}};
static const TonSchritt T_DIT[]     = {{TON_HI,50}};
static const TonSchritt T_DITDIT[]  = {{TON_HI,45},{0,70},{TON_HI,45}};
static const TonSchritt T_DOT[]     = {{TON_LO,300}};
static const TonSchritt T_DOTDOT[]  = {{TON_LO,250},{0,150},{TON_LO,250}};
static const TonSchritt T_DUETOT[]  = {DUETOT};
static const TonSchritt T_DUETOT2[] = {DUETOT,{0,300},DUETOT};
static const TonSchritt T_DUETOT3[] = {DUETOT,{0,300},DUETOT,{0,300},DUETOT};
static const TonSchritt T_DOT3[]    = {{TON_LO,450},{0,200},{TON_LO,450},{0,200},{TON_LO,450}};
static const TonSchritt T_SIRENE[]  = {{TON_HI,250},{TON_LO,250},{TON_HI,250},{TON_LO,250},{TON_HI,250},{TON_LO,250},
                                       {TON_HI,250},{TON_LO,250},{TON_HI,250},{TON_LO,250},{TON_HI,250},{TON_LO,250}};
#define MU(x) { x, (uint8_t)(sizeof(x) / sizeof(x[0])) }
// Reihenfolge = Nummern in der Weboberflaeche
enum { M_DUEDIT, M_DUEDOT, M_DIT, M_DITDIT, M_DOT, M_DOTDOT, M_DUETOT, M_DUETOT2, M_DUETOT3, M_DOT3, M_SIRENE, M_ANZAHL };
static const TonMuster MUSTER[M_ANZAHL] = {
  MU(T_DUEDIT), MU(T_DUEDOT), MU(T_DIT), MU(T_DITDIT), MU(T_DOT), MU(T_DOTDOT),
  MU(T_DUETOT), MU(T_DUETOT2), MU(T_DUETOT3), MU(T_DOT3), MU(T_SIRENE)
};

portMUX_TYPE   bzMux = portMUX_INITIALIZER_UNLOCKED;
volatile int8_t bzQ[4];
volatile uint8_t bzQh = 0, bzQt = 0;
volatile int8_t bzAkt = -1;      // laufendes Muster, -1 frei, -2 Pause nach einem Muster
volatile bool   bzAbbruch = false;
static uint8_t  bzSchritt = 0;
static uint32_t bzT0 = 0;

static void bzOut(uint16_t f) {
  if (rtBzTyp == BZ_AKTIV) digitalWrite(rtBzPin, f ? HIGH : LOW);
  else if (rtBzTyp == BZ_PASSIV) {
#if ESP_ARDUINO_VERSION_MAJOR >= 3
    if (f) ledcWriteTone(rtBzPin, f); else ledcWrite(rtBzPin, 0);
#else
    if (f) ledcWriteTone(BZ_LEDC_CH, f); else ledcWrite(BZ_LEDC_CH, 0);
#endif
  }
}

void bzInit() {
  if (rtBzTyp == BZ_AUS) return;
  digitalWrite(rtBzPin, LOW);
  pinMode(rtBzPin, OUTPUT);
  if (rtBzTyp == BZ_PASSIV) {
#if ESP_ARDUINO_VERSION_MAJOR >= 3
    ledcAttach(rtBzPin, 2000, 10);
#else
    ledcSetup(BZ_LEDC_CH, 2000, 10);
    ledcAttachPin(rtBzPin, BZ_LEDC_CH);
#endif
  }
  bzOut(0);
}

// Muster anfordern (blockiert nie; volle Warteschlange = verwerfen)
void bzSpiel(int8_t m) {
  if (rtBzTyp == BZ_AUS || m < 0 || m >= M_ANZAHL) return;
  portENTER_CRITICAL(&bzMux);
  uint8_t nt = (bzQt + 1) & 3;
  if (nt != bzQh) { bzQ[bzQt] = m; bzQt = nt; }
  portEXIT_CRITICAL(&bzMux);
}

bool bzFrei() { return bzAkt == -1 && bzQh == bzQt; }

// laufenden Ton sofort beenden und Warteschlange leeren
void bzStopp() { bzAbbruch = true; }

void bzStep() {
  uint32_t now = millis();
  if (bzAbbruch) {
    bzAbbruch = false;
    portENTER_CRITICAL(&bzMux); bzQh = bzQt; portEXIT_CRITICAL(&bzMux);
    if (bzAkt >= 0) { bzOut(0); bzAkt = -2; bzT0 = now; }
  }
  if (bzAkt == -2) { if ((uint32_t)(now - bzT0) >= 400) bzAkt = -1; else return; }
  if (bzAkt == -1) {
    int8_t m = -1;
    portENTER_CRITICAL(&bzMux);
    if (bzQh != bzQt) { m = bzQ[bzQh]; bzQh = (bzQh + 1) & 3; }
    portEXIT_CRITICAL(&bzMux);
    if (m < 0) return;
    bzAkt = m; bzSchritt = 0; bzT0 = now;
    bzOut(MUSTER[m].s[0].f);
    return;
  }
  const TonMuster& mu = MUSTER[bzAkt];
  if ((uint32_t)(now - bzT0) < mu.s[bzSchritt].ms) return;
  if (++bzSchritt >= mu.n) { bzOut(0); bzAkt = -2; bzT0 = now; return; }
  bzT0 = now;
  bzOut(mu.s[bzSchritt].f);
}

// eigene Task: Tonlaengen stimmen auch, wenn WLAN oder MQTT die Hauptschleife aufhalten
void bzTask(void*) {
  for (;;) { bzStep(); vTaskDelay(pdMS_TO_TICKS(5)); }
}

// ------------------------------------------------------------------
// Nachtmodus
// ------------------------------------------------------------------
bool     nachtSw = false;        // per Web/HA, gespeichert
bool     nachtHw = false;        // Schalter, entprellt
uint32_t ntRohSeit = 0;
bool     ntRohAlt = false;

bool nachtAktiv() { return nachtSw || nachtHw; }

void nachtTick() {
  if (!rtNtPin) { nachtHw = false; return; }
  uint32_t now = millis();
  bool roh = digitalRead(rtNtPin) == LOW;            // geschlossen = Nacht
  if (roh != ntRohAlt) { ntRohAlt = roh; ntRohSeit = now; }
  if (roh != nachtHw && (uint32_t)(now - ntRohSeit) >= 1000) { nachtHw = roh; lastMqttPub = 0; }
}

// ------------------------------------------------------------------
// Meldungen (Stoerung, Summer)
// ------------------------------------------------------------------
enum { A_LANDSTROM, A_HEIZ_START, A_FROST, A_BATT_KRIT, A_HEIZ_WEG, A_BATT_NIEDRIG, A_WERTE, A_BUS, A_PLAUS, A_ANZAHL };
struct AlarmDef { const char* text; uint8_t muster; bool nachts; uint32_t einMs, ausMs, wiederMs; };
// Reihenfolge = Rangfolge beim Summer
static const AlarmDef ADEF[A_ANZAHL] = {
  // Text                              Ton        nachts  an nach  aus nach  Wiederholung
  {"Landstrom bei Zündung",            M_SIRENE,  true,        0,        0,         0},   // sofort, durchgehend
  {"Heizung startet nicht",            M_DUETOT3, true,   240000,    10000,    300000},
  {"Frost, Heizung nicht steuerbar",   M_DUETOT2, true,    60000,    30000,    900000},
  {"Batterie kritisch",                M_DOT3,    true,    60000,    60000,   1800000},
  {"Heizung antwortet nicht",          M_DUETOT,  true,    30000,    10000,   1800000},
  {"Batterie niedrig",                 M_DOTDOT,  false,  120000,    60000,   3600000},
  {"Sensorwerte fehlen",               M_DIT,     false,   10000,    10000,    900000},
  {"Bus gestört",                      M_DIT,     false,       0,    60000,    900000},
  {"Werte unplausibel",                M_DIT,     false,       0,    60000,    900000},
};
struct AlarmSt { bool cond, aktiv, quitt, getoent; uint32_t condSeit, freiSeit, letzterTon; };
AlarmSt AST[A_ANZAHL];
char    stoerText[220] = "--";
bool    nachtVorher = false;
bool    grauGemeldet = false;
uint32_t errRing[20]; uint8_t errPos = 0; bool errVoll = false;
uint32_t fallbackAlt = 0;
bool    landstromQuitt = false;  // gilt bis Zuendung aus

void alarmeQuittieren() {
  for (uint8_t i = 0; i < A_ANZAHL; i++) if (AST[i].aktiv) AST[i].quitt = true;
  if (AST[A_LANDSTROM].aktiv) { landstromQuitt = true; bzStopp(); }
  lastMqttPub = 0;
}

static void stoerTextBauen() {
  stoerText[0] = 0;
  for (uint8_t i = 0; i < A_ANZAHL; i++) if (AST[i].aktiv) {
    if (stoerText[0]) strlcat(stoerText, "; ", sizeof(stoerText));
    strlcat(stoerText, ADEF[i].text, sizeof(stoerText));
  }
  if (!stoerText[0]) strlcpy(stoerText, "--", sizeof(stoerText));
}

// alle 500 ms
void alarmTick() {
  uint32_t now = millis();
  bool master = busMode == BM_MASTER;
  bool c[A_ANZAHL];

  // Busfehler der letzten 10 s (Pruefsumme, Muell, Echo, Sendefehler)
  BusStat b; memcpy(&b, (const void*)&bst, sizeof(b));
  uint32_t errSum = b.csErr + b.garbage + b.echoErr + b.txErr;
  uint32_t errAlt = errVoll ? errRing[errPos] : (errPos ? errRing[0] : errSum);
  errRing[errPos] = errSum; errPos = (errPos + 1) % 20; if (!errPos) errVoll = true;
  bool rueckfall = b.fallbacks != fallbackAlt; fallbackAlt = b.fallbacks;

  bool displayHeizt = W.okCmd39 && W.c39Modus != 0;
  c[A_LANDSTROM]    = W.okLader && W.okStat && W.zuendung;          // Ladegeraet antwortet nur mit Landstrom
  c[A_HEIZ_START]   = heizProblem;
  c[A_FROST]        = frostAktiv && !master && !displayHeizt;
  c[A_BATT_KRIT]    = W.okBatt && W.bVolt < 11.3f && !W.okLader;
  c[A_HEIZ_WEG]     = now > 20000UL && !W.okHeiz && (W.okSens || W.okBatt);
  c[A_BATT_NIEDRIG] = !W.okLader && ((W.okBatt && W.bVolt < 11.8f) || (W.okSoc && W.bSoc < 30.0f));
  c[A_WERTE]        = now > 30000UL && (!W.okSens || !W.okBatt);
  c[A_BUS]          = (errSum - errAlt) >= 3 || rueckfall;
  c[A_PLAUS]        = W.plaus != 0;

  // Quittung der Landstrom-Sirene haelt bis die Zuendung aus war
  if (W.okStat && !W.zuendung) landstromQuitt = false;

  bool nacht = nachtAktiv();
  if (nacht && !nachtVorher) alarmeQuittieren();   // Nachtmodus ein = laufende Alarme gehoert
  nachtVorher = nacht;

  bool geaendert = false;
  for (uint8_t i = 0; i < A_ANZAHL; i++) {
    AlarmSt& a = AST[i];
    if (c[i]) {
      if (!a.cond) { a.cond = true; a.condSeit = now; }
      a.freiSeit = 0;
      if (!a.aktiv && (uint32_t)(now - a.condSeit) >= ADEF[i].einMs) {
        a.aktiv = true; a.quitt = (i == A_LANDSTROM) && landstromQuitt; a.getoent = false; geaendert = true;
      }
    } else {
      a.cond = false;
      if (a.aktiv) {
        if (!a.freiSeit) a.freiSeit = now ? now : 1;
        if ((uint32_t)(now - a.freiSeit) >= ADEF[i].ausMs) {
          a.aktiv = false; a.quitt = false; geaendert = true;
          if (i == A_LANDSTROM) bzStopp();          // Sirene sofort aus
        }
      }
    }
  }
  if (geaendert) { stoerTextBauen(); lastMqttPub = 0; }

  // Hinweis ohne Stoerung: Grauwasser voll
  if (W.okSens && W.wGrau >= 100 && !grauGemeldet) { grauGemeldet = true; if (!nacht) bzSpiel(M_DOT); }
  if (W.okSens && W.wGrau <= 50) grauGemeldet = false;

  // Summer: wichtigste faellige Meldung, nur wenn gerade nichts spielt
  if (!bzFrei()) return;
  for (uint8_t i = 0; i < A_ANZAHL; i++) {
    AlarmSt& a = AST[i];
    if (!a.aktiv || a.quitt) continue;
    if (nacht && !ADEF[i].nachts) continue;
    if (a.getoent && (uint32_t)(now - a.letzterTon) < ADEF[i].wiederMs) continue;
    bzSpiel(ADEF[i].muster); a.letzterTon = now; a.getoent = true;
    break;
  }
}

// Starton: Duedit = WLAN und MQTT verbunden, Duedot = nach 30 s noch nicht
bool startTonFertig = false;
void startTonTick() {
  if (startTonFertig) return;
  bool wlan = WiFi.status() == WL_CONNECTED;
  bool mq   = !cfg.mqttBroker[0] || mqtt.connected();
  if (wlan && mq)              { startTonFertig = true; if (!nachtAktiv()) bzSpiel(M_DUEDIT); }
  else if (millis() > 30000UL) { startTonFertig = true; if (!nachtAktiv()) bzSpiel(M_DUEDOT); }
}

// ------------------------------------------------------------------
// Speichern
// ------------------------------------------------------------------
Preferences prefs;

void loadAll() {
  prefs.begin("nugcfg", true);
  cfg.masterAuto   = prefs.getBool("master", true);
  cfg.frostSw      = prefs.getBool("fr_sw", false);
  cfg.frostKontakt = prefs.getBool("fr_kon", false);
  cfg.frostPin     = prefs.getUChar("fr_pin", 27);
  cfg.frostEin     = prefs.getChar("fr_ein", 4);
  cfg.frostSoll    = prefs.getUChar("fr_soll", 15);
  cfg.frostMinMin  = prefs.getUChar("fr_min", 30);
  cfg.bzTyp        = prefs.getUChar("bz_typ", 0);
  cfg.bzPin        = prefs.getUChar("bz_pin", 26);
  cfg.ntPin        = prefs.getUChar("nt_pin", 0);
  nachtSw          = prefs.getBool("nacht", false);
  cfg.mqttBroker[0] = cfg.mqttPort[0] = cfg.mqttUser[0] = cfg.mqttPass[0] = 0;
  prefs.getString("mqtt_broker", cfg.mqttBroker, sizeof(cfg.mqttBroker));
  prefs.getString("mqtt_port",   cfg.mqttPort,   sizeof(cfg.mqttPort));
  prefs.getString("mqtt_user",   cfg.mqttUser,   sizeof(cfg.mqttUser));
  prefs.getString("mqtt_pass",   cfg.mqttPass,   sizeof(cfg.mqttPass));
  uint8_t sc = prefs.getUChar("soll_c", 0);
  if (sc == 0) {                       // Uebernahme aus v10.3: dort Roh = (T+16)*2
    uint8_t alt = prefs.getUChar("heiz_soll", 76);
    sc = (uint8_t)(alt / 2 - 16);
  }
  heizSollC    = (sc >= 15 && sc <= 28) ? sc : 22;
  heizIntensiv = prefs.getUChar("heiz_int", 0) == 0x80;
  uint8_t kl   = prefs.getUChar("kuehl_last", 3);
  kuehlLast    = (kl >= 1 && kl <= 5) ? kl : 3;
  uint8_t ks   = prefs.getUChar("kuehl_on", 0);
  kuehlStufe   = (ks <= 5) ? ks : 0;
  pumpeFrei    = prefs.getBool("pumpe", false);
  prefs.end();
  clampCfg();
}

void clampCfg() {
  if (!cfg.mqttPort[0]) strlcpy(cfg.mqttPort, "1883", sizeof(cfg.mqttPort));
  if (cfg.frostSoll < 8 || cfg.frostSoll > 20) cfg.frostSoll = 15;
  if (cfg.frostEin < 0 || cfg.frostEin > 10)   cfg.frostEin = 4;
  if (cfg.frostMinMin < 5)                     cfg.frostMinMin = 30;
  const uint8_t okPins[] = {25, 26, 27, 32, 33};
  bool pinOk = false; for (uint8_t p : okPins) if (p == cfg.frostPin) pinOk = true;
  if (!pinOk) cfg.frostPin = 27;
  if (cfg.bzTyp > 2) cfg.bzTyp = 0;
  if (cfg.bzPin != 25 && cfg.bzPin != 26 && cfg.bzPin != 32 && cfg.bzPin != 33) cfg.bzPin = 26;
  if (cfg.ntPin != 0 && cfg.ntPin != 25 && cfg.ntPin != 26 && cfg.ntPin != 32 && cfg.ntPin != 33) cfg.ntPin = 0;
  if (cfg.bzTyp && cfg.bzPin == cfg.frostPin) cfg.bzTyp = 0;
  if (cfg.ntPin && (cfg.ntPin == cfg.frostPin || (cfg.bzTyp && cfg.ntPin == cfg.bzPin))) cfg.ntPin = 0;
}

void saveCfg() {
  prefs.begin("nugcfg", false);
  prefs.putBool("master", cfg.masterAuto);
  prefs.putBool("fr_sw", cfg.frostSw);
  prefs.putBool("fr_kon", cfg.frostKontakt);
  prefs.putUChar("fr_pin", cfg.frostPin);
  prefs.putChar("fr_ein", cfg.frostEin);
  prefs.putUChar("fr_soll", cfg.frostSoll);
  prefs.putUChar("fr_min", cfg.frostMinMin);
  prefs.putUChar("bz_typ", cfg.bzTyp);
  prefs.putUChar("bz_pin", cfg.bzPin);
  prefs.putUChar("nt_pin", cfg.ntPin);
  prefs.putString("mqtt_broker", cfg.mqttBroker);
  prefs.putString("mqtt_port",   cfg.mqttPort);
  prefs.putString("mqtt_user",   cfg.mqttUser);
  prefs.putString("mqtt_pass",   cfg.mqttPass);
  prefs.end();
}

void markDirty() { saveDirty = true; saveDirtySince = millis(); }

void setNacht(bool an) {
  if (nachtSw == an) return;
  nachtSw = an;
  prefs.begin("nugcfg", false); prefs.putBool("nacht", nachtSw); prefs.end();
  lastMqttPub = 0;
}

void saveCtrlTick() {
  if (!saveDirty || millis() - saveDirtySince < 10000UL) return;
  prefs.begin("nugcfg", false);
  prefs.putUChar("soll_c", heizSollC);
  prefs.putUChar("heiz_int", heizIntensiv ? 0x80 : 0x00);
  prefs.putUChar("kuehl_last", kuehlLast);
  prefs.putUChar("kuehl_on", kuehlStufe);
  prefs.putBool("pumpe", pumpeFrei);
  prefs.end();
  saveDirty = false;
}

// ------------------------------------------------------------------
// Bedienung (Web und MQTT nutzen dieselben Funktionen)
// ------------------------------------------------------------------
bool istMaster() { return busMode == BM_MASTER; }

void setHeizung(bool an)      { if (!istMaster()) return; heizWunsch = an; heizSperreMs = 0; pulseFrames = 3; }
void setSoll(int c)           { if (c < 15 || c > 28) return; heizSollC = (uint8_t)c; markDirty(); }
void setIntensiv(bool i)      { heizIntensiv = i; markDirty(); }
void setKuehl(int s)          { if (!istMaster() || s < 0 || s > 5) return; kuehlStufe = (uint8_t)s; if (s > 0) kuehlLast = (uint8_t)s; pulseFrames = 3; markDirty(); }
void setPumpe(bool an)        { if (!istMaster()) return; pumpeFrei = an; pulseFrames = 3; markDirty(); }

bool anzeigeHeizung() { return istMaster() ? (heizWunsch || frostAktiv) : (W.okCmd39 && W.c39Modus != 0); }
int  anzeigeKuehl()   { return istMaster() ? kuehlStufe : (W.okCmd01 ? W.c01Stufe : 0); }
int  anzeigeSoll()    { return istMaster() ? heizSollC : (W.okCmd39 ? W.c39Soll / 2 - 20 : heizSollC); }

// ------------------------------------------------------------------
// JSON
// ------------------------------------------------------------------
static void jNum(String& s, const char* k, float v, bool ok, uint8_t dec) {
  s += '"'; s += k; s += "\":";
  if (ok) s += String(v, (unsigned int)dec); else s += "null";
  s += ',';
}
static void jStr(String& s, const char* k, const char* v) {
  s += '"'; s += k; s += "\":\""; s += v; s += "\",";
}
static void jOpt(String& s, const char* k, bool ok, const char* v) {
  if (ok) jStr(s, k, v); else { s += '"'; s += k; s += "\":null,"; }
}

// Zustand fuer Home Assistant - Schluessel wie in v10.3
String haState() {
  String s; s.reserve(1300);
  s = "{";
  jNum(s, "t_innen", W.tInnen, W.okSens, 1);
  jNum(s, "t_aussen", W.tAussen, W.okSens, 1);
  jNum(s, "t_kuehlbox", W.tKuehl, W.okSens, 1);
  jNum(s, "t_auslass", W.tAuslass, W.okHeiz, 1);
  jNum(s, "batt_volt", W.bVolt, W.okBatt, 3);
  jNum(s, "batt_amp", W.bAmp, W.okBatt, 2);
  jNum(s, "batt_soc", W.bSoc, W.okSoc, 1);
  jNum(s, "batt_soh", W.bSoh, W.okSoc, 1);
  jNum(s, "batt_temp", W.bTemp, W.okBatt, 1);
  jNum(s, "batt_cap", W.bCap, W.okCap, 1);
  jNum(s, "batt_maxcap", W.bMax, W.okCap, 1);
  jNum(s, "batt_cfgcap", W.bCfg, W.okCap, 0);
  jOpt(s, "batt_cal", W.okCap, W.bCal ? "JA" : "NEIN");
  s += "\"solar_strom\":null,\"solar_spannung\":null,\"solar_modus\":\"--\",";
  jNum(s, "wasser_frisch", W.wFrisch, W.okSens, 0);
  jNum(s, "wasser_grau", W.wGrau, W.okSens, 0);
  jOpt(s, "wasser_hahn", W.okSens, W.hahn ? "OFFEN" : "ZU");
  jOpt(s, "zuendung", W.okStat, W.zuendung ? "AN" : "AUS");
  jOpt(s, "motor", W.okStat, W.motor ? "AN" : "AUS");
  jStr(s, "heiz_status", heizStatusText());
  jStr(s, "heiz_fehler", heizFehlerText());
  jOpt(s, "kuehl_komp", W.okStat, W.kompressor ? "LÄUFT" : "AUS");
  jNum(s, "kuehl_stufe", anzeigeKuehl(), true, 0);
  jStr(s, "charger_status", W.okLader ? "Verbunden" : "Nicht verbunden");
  jNum(s, "charger_strom", W.lStrom, W.okLader, 1);
  jNum(s, "charger_spannung", W.bVolt, W.okLader && W.okBatt, 3);
  jStr(s, "bus_modus", istMaster() ? "Master" : (foreignEver && (uint32_t)(millis() - lastForeignMs) < 3000 ? "Mithören" : "Bus still"));
  jStr(s, "frost_status", frostText);
  jStr(s, "heiz_ueberwachung", heizUeberw);
  jStr(s, "stoerung", stoerText);
  s += "\"sys_heap\":"; s += String((unsigned)(ESP.getFreeHeap() / 1024));
  s += ",\"sys_rssi\":"; s += String((int)WiFi.RSSI());
  s += ",\"sys_uptime\":"; s += String((unsigned long)(millis() / 60000UL));
  s += "}";
  return s;
}

// ------------------------------------------------------------------
// MQTT
// ------------------------------------------------------------------
char         availFrag[200] = "";

#define DEV_JSON "\"device\":{\"identifiers\":[\"" MQTT_DEV "\"],\"name\":\"Ford Nugget LIN-Bus\",\"model\":\"ESP32 WomoLIN 2.1\",\"manufacturer\":\"DIY\"}}"
#define T_STATE  MQTT_PREFIX "/" MQTT_DEV "/state"
#define T_BASE   MQTT_PREFIX "/" MQTT_DEV "/"

static void discSensorX(const char* id, const char* name, const char* unit, const char* devClass, const char* icon, bool diag) {
  char topic[120], p[800];
  snprintf(topic, sizeof(topic), MQTT_PREFIX "/sensor/" MQTT_DEV "_%s/config", id);
  snprintf(p, sizeof(p),
    "{\"name\":\"%s\",\"unique_id\":\"" MQTT_DEV "_%s\",\"state_topic\":\"" T_STATE "\",\"value_template\":\"{{value_json.%s}}\","
    "%s%s%s%s%s%s\"icon\":\"%s\",%s%s" DEV_JSON,
    name, id, id,
    unit ? "\"unit_of_measurement\":\"" : "", unit ? unit : "", unit ? "\"," : "",
    devClass ? "\"device_class\":\"" : "", devClass ? devClass : "", devClass ? "\"," : "",
    icon, diag ? "\"entity_category\":\"diagnostic\"," : "", availFrag);
  mqtt.publish(topic, p, true);
}

static void discSensor(const char* id, const char* name, const char* unit, const char* devClass, const char* icon) {
  discSensorX(id, name, unit, devClass, icon, false);
}

static void discButton(const char* id, const char* name, const char* icon) {
  char topic[120], p[600];
  snprintf(topic, sizeof(topic), MQTT_PREFIX "/button/" MQTT_DEV "_%s/config", id);
  snprintf(p, sizeof(p),
    "{\"name\":\"%s\",\"unique_id\":\"" MQTT_DEV "_%s\",\"command_topic\":\"" T_BASE "%s/set\","
    "\"payload_press\":\"PRESS\",\"icon\":\"%s\",%s" DEV_JSON,
    name, id, id, icon, availFrag);
  mqtt.publish(topic, p, true);
}

static void discCtrl(const char* comp, const char* id, const char* name, const char* sub, const char* extra, const char* icon) {
  char topic[120], p[800];
  snprintf(topic, sizeof(topic), MQTT_PREFIX "/%s/" MQTT_DEV "_%s/config", comp, id);
  snprintf(p, sizeof(p),
    "{\"name\":\"%s\",\"unique_id\":\"" MQTT_DEV "_%s\",\"state_topic\":\"" T_BASE "%s/state\",\"command_topic\":\"" T_BASE "%s/set\","
    "%s\"icon\":\"%s\",%s" DEV_JSON,
    name, id, sub, sub, extra, icon, availFrag);
  mqtt.publish(topic, p, true);
}

void mqttDiscovery() {
  discSensor("t_innen",    "Innentemperatur",      "°C", "temperature", "mdi:home-thermometer");
  discSensor("t_aussen",   "Außentemperatur",      "°C", "temperature", "mdi:thermometer-outside");
  discSensor("t_kuehlbox", "Kühlbox Temperatur",   "°C", "temperature", "mdi:thermometer-minus");
  discSensor("t_auslass",  "Standheizung Auslass", "°C", "temperature", "mdi:thermometer-chevron-up");
  discSensor("wasser_frisch", "Frischwasser", "%", NULL, "mdi:water");
  discSensor("wasser_grau",   "Grauwasser",   "%", NULL, "mdi:water-off");
  discSensor("wasser_hahn",   "Wasserhahn",   NULL, NULL, "mdi:faucet");
  discSensor("zuendung", "Zündung", NULL, NULL, "mdi:key-variant");
  discSensor("motor",    "Motor",   NULL, NULL, "mdi:engine");
  discSensor("heiz_status", "Standheizung Status", NULL, NULL, "mdi:radiator");
  discSensor("heiz_fehler", "Standheizung Fehler", NULL, NULL, "mdi:alert-circle");
  discSensor("kuehl_komp",  "Kompressor",          NULL, NULL, "mdi:air-conditioner");
  discSensor("kuehl_stufe", "Kühlbox Stufe",       NULL, NULL, "mdi:snowflake-thermometer");
  discSensor("batt_volt",   "Batterie Spannung",          "V",  "voltage",     "mdi:lightning-bolt");
  discSensor("batt_amp",    "Batterie Strom",             "A",  "current",     "mdi:current-dc");
  discSensor("batt_soc",    "Batterie SOC",               "%",  "battery",     "mdi:battery");
  discSensor("batt_soh",    "Batterie SOH",               "%",  NULL,          "mdi:battery-heart");
  discSensor("batt_temp",   "Batterie Temperatur",        "°C", "temperature", "mdi:thermometer");
  discSensor("batt_cap",    "Batterie Verfügb. Kapazität", "Ah", NULL,         "mdi:battery-charging");
  discSensor("batt_maxcap", "Batterie Max. Kapazität",    "Ah", NULL,          "mdi:battery-plus");
  discSensor("batt_cfgcap", "Batterie Konfiguriert",      "Ah", NULL,          "mdi:battery-settings");
  discSensor("batt_cal",    "Batterie Kalibriert",        NULL, NULL,          "mdi:check-circle");
  discSensor("solar_strom",    "Solar Ladestrom",     "A", "current", "mdi:solar-power");
  discSensor("solar_spannung", "Solar Panelspannung", "V", "voltage", "mdi:solar-panel");
  discSensor("solar_modus",    "Solar Lademodus",     NULL, NULL,     "mdi:battery-charging-100");
  discSensor("charger_status",   "Ladegeraet Status",   NULL, NULL,      "mdi:ev-station");
  discSensor("charger_strom",    "Ladegeraet Strom",    "A",  "current", "mdi:current-ac");
  discSensor("charger_spannung", "Ladegeraet Spannung", "V",  "voltage", "mdi:lightning-bolt");
  // neu in v11
  discSensor("bus_modus",         "Bus Betriebsart",          NULL, NULL, "mdi:bus-multiple");
  discSensor("frost_status",      "Frostwächter",             NULL, NULL, "mdi:snowflake-alert");
  discSensor("heiz_ueberwachung", "Standheizung Überwachung", NULL, NULL, "mdi:shield-check");
  discSensor("stoerung",          "Störung",                  NULL, NULL, "mdi:alert-octagon");

  const char* onoff = "\"payload_on\":\"ON\",\"payload_off\":\"OFF\",";
  discCtrl("switch", "kuehlbox", "Kühlbox",      "kuehlbox", onoff, "mdi:fridge-outline");
  discCtrl("switch", "heizung",  "Standheizung", "heizung",  onoff, "mdi:car-seat-heater");
  discCtrl("switch", "pumpe",    "Wasserpumpe",  "pumpe",    onoff, "mdi:water-pump");
  discCtrl("switch", "summer_nacht", "Summer Nachtmodus", "summer_nacht", onoff, "mdi:sleep");
  discButton("alarm_quittieren", "Alarm quittieren", "mdi:bell-off");
  discCtrl("number", "heiz_soll", "Standheizung Solltemperatur", "heiz_soll",
           "\"min\":15.0,\"max\":28.0,\"step\":1.0,\"unit_of_measurement\":\"°C\",", "mdi:thermometer-lines");
  discCtrl("number", "kuehl_stufe_ctrl", "Kühlbox Stufe", "kuehl_stufe",
           "\"min\":1.0,\"max\":5.0,\"step\":1.0,\"unit_of_measurement\":\"\",", "mdi:snowflake-thermometer");
  discCtrl("select", "heiz_modus", "Standheizung Modus", "heiz_modus",
           "\"options\":[\"COMFORT\",\"INTENSIV\"],", "mdi:fan-speed-3");

  discSensorX("sys_heap",   "Freier Speicher", "kB",  NULL,              "mdi:memory", true);
  discSensorX("sys_rssi",   "WiFi Signal",     "dBm", "signal_strength", "mdi:wifi", true);
  discSensorX("sys_uptime", "Laufzeit",        "min", "duration",        "mdi:clock-outline", true);

  // Licht gibt es am Bus nicht: alte Entitaeten in HA entfernen
  mqtt.publish(MQTT_PREFIX "/switch/" MQTT_DEV "_licht/config", "", true);
  mqtt.publish(MQTT_PREFIX "/number/" MQTT_DEV "_licht_hell_ctrl/config", "", true);
  mqtt.publish(MQTT_PREFIX "/sensor/" MQTT_DEV "_licht_hell/config", "", true);
}

void mqttPublishCtrl() {
  char b[16];
  mqtt.publish(T_BASE "heizung/state",  anzeigeHeizung() ? "ON" : "OFF");
  mqtt.publish(T_BASE "pumpe/state",    pumpeFrei ? "ON" : "OFF");
  mqtt.publish(T_BASE "kuehlbox/state", anzeigeKuehl() > 0 ? "ON" : "OFF");
  snprintf(b, sizeof(b), "%d", anzeigeSoll());  mqtt.publish(T_BASE "heiz_soll/state", b);
  snprintf(b, sizeof(b), "%d", anzeigeKuehl() > 0 ? anzeigeKuehl() : kuehlLast); mqtt.publish(T_BASE "kuehl_stufe/state", b);
  mqtt.publish(T_BASE "heiz_modus/state", heizIntensiv ? "INTENSIV" : "COMFORT");
  mqtt.publish(T_BASE "summer_nacht/state", nachtAktiv() ? "ON" : "OFF");
}

void mqttCallback(char* topic, byte* payload, unsigned int length) {
  char msg[32]; memset(msg, 0, sizeof(msg));
  memcpy(msg, payload, length < sizeof(msg) - 1 ? length : sizeof(msg) - 1);
  const char* t = topic + strlen(T_BASE);
  if (strncmp(topic, T_BASE, strlen(T_BASE)) != 0) return;
  bool on = strcmp(msg, "ON") == 0;
  if      (!strcmp(t, "heizung/set"))     setHeizung(on);
  else if (!strcmp(t, "kuehlbox/set"))    setKuehl(on ? kuehlLast : 0);
  else if (!strcmp(t, "pumpe/set"))       setPumpe(on);
  else if (!strcmp(t, "heiz_soll/set"))   setSoll(atoi(msg));
  else if (!strcmp(t, "kuehl_stufe/set")) { int s = atoi(msg); if (s >= 1 && s <= 5) { if (kuehlStufe > 0) setKuehl(s); else { kuehlLast = (uint8_t)s; markDirty(); } } }
  else if (!strcmp(t, "heiz_modus/set"))  setIntensiv(strcmp(msg, "INTENSIV") == 0);
  else if (!strcmp(t, "summer_nacht/set")) setNacht(on);
  else if (!strcmp(t, "alarm_quittieren/set")) alarmeQuittieren();
  lastMqttPub = 0;      // Zustand sofort zurueckmelden
}

bool mqttConnect() {
  if (WiFi.status() != WL_CONNECTED || !cfg.mqttBroker[0]) return false;
  int port = atoi(cfg.mqttPort); if (port <= 0) port = 1883;
  mqtt.setServer(cfg.mqttBroker, port);
  mqtt.setBufferSize(1600);
  mqtt.setSocketTimeout(4);
  mqtt.setCallback(mqttCallback);
  const char* will = T_BASE "status";
  if (!mqtt.connect(MQTT_CLIENT, cfg.mqttUser[0] ? cfg.mqttUser : NULL, cfg.mqttPass[0] ? cfg.mqttPass : NULL, will, 1, true, "offline")) return false;
  mqtt.publish(will, "online", true);
  snprintf(availFrag, sizeof(availFrag),
    "\"availability_topic\":\"%s\",\"payload_available\":\"online\",\"payload_not_available\":\"offline\",", will);
  mqttDiscovery();
  mqtt.subscribe(T_BASE "+/set");
  return true;
}

void mqttTick() {
  unsigned long now = millis();
  if (!mqtt.connected()) {
    if (now - lastMqttTry >= 15000UL || lastMqttTry == 0) { lastMqttTry = now ? now : 1; mqttConnect(); }
    return;
  }
  mqtt.loop();
  if (lastMqttPub == 0 || now - lastMqttPub >= 5000UL) {
    lastMqttPub = now ? now : 1;
    String s = haState();
    mqtt.publish(T_STATE, s.c_str());
    mqttPublishCtrl();
  }
}

// ------------------------------------------------------------------
// Web
// ------------------------------------------------------------------
WebServer server(80);

static const char PAGE[] PROGMEM = R"HTML(<!doctype html><html lang="de"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1"><title>Nugget</title>
<style>
:root{--bg:#f3f4f1;--card:#fff;--ink:#1c2321;--mut:#6b7570;--line:#e2e5df;--acc:#1f6f5c;--warn:#b45309;--bad:#b3261e;--on:#1f6f5c}
@media(prefers-color-scheme:dark){:root{--bg:#121614;--card:#1b211e;--ink:#e8ece9;--mut:#93a09a;--line:#2a322e;--acc:#5fc9ad;--warn:#f0a34a;--bad:#ff8a80;--on:#5fc9ad}}
*{box-sizing:border-box}body{margin:0;background:var(--bg);color:var(--ink);font:16px/1.4 system-ui,-apple-system,Segoe UI,Roboto,sans-serif}
header{display:flex;align-items:center;gap:10px;padding:14px 16px;position:sticky;top:0;background:var(--bg);z-index:2}
header h1{font-size:18px;margin:0;flex:1;font-weight:650}
.pill{font-size:12px;padding:4px 10px;border-radius:99px;border:1px solid var(--line);color:var(--mut);white-space:nowrap}
.pill.ok{color:var(--on);border-color:var(--on)}.pill.warn{color:var(--warn);border-color:var(--warn)}.pill.bad{color:var(--bad);border-color:var(--bad)}
main{display:grid;grid-template-columns:repeat(auto-fill,minmax(300px,1fr));gap:12px;padding:0 12px 28px;max-width:1100px;margin:auto}
section{background:var(--card);border:1px solid var(--line);border-radius:14px;padding:14px 16px}
h2{font-size:12px;letter-spacing:.06em;text-transform:uppercase;color:var(--mut);margin:0 0 10px;font-weight:600}
.big{font-size:40px;font-weight:650;font-variant-numeric:tabular-nums;line-height:1.05}.big small{font-size:16px;color:var(--mut);font-weight:500}
.row{display:flex;justify-content:space-between;align-items:center;gap:8px;padding:7px 0;border-top:1px solid var(--line)}
.row:first-of-type{border-top:0}.row span:last-child{font-variant-numeric:tabular-nums;text-align:right}
.mut{color:var(--mut)}.grid2{display:grid;grid-template-columns:1fr 1fr;gap:10px;margin-bottom:6px}
button{font:inherit;color:var(--ink);background:transparent;border:1px solid var(--line);border-radius:10px;padding:10px 14px;min-height:44px;cursor:pointer}
button.on{background:var(--acc);border-color:var(--acc);color:var(--bg);font-weight:600}
button:disabled{opacity:.4;cursor:not-allowed}
.seg{display:flex;gap:6px;flex-wrap:wrap}.seg button{flex:1;min-width:44px;padding:10px 0}
.step{display:flex;align-items:center;gap:10px}.step b{font-size:22px;min-width:64px;text-align:center;font-variant-numeric:tabular-nums}
.bar{height:10px;border-radius:9px;background:var(--line);overflow:hidden;min-width:110px}.bar i{display:block;height:100%;background:var(--acc)}
.note{font-size:13px;color:var(--mut);margin-top:8px}.alarm{color:var(--bad);font-weight:600}
details{grid-column:1/-1}summary{cursor:pointer;color:var(--mut);padding:6px 4px}
table{width:100%;border-collapse:collapse;font:13px ui-monospace,Menlo,Consolas,monospace}td,th{padding:4px 6px;border-top:1px solid var(--line);text-align:left}
label{display:flex;justify-content:space-between;align-items:center;gap:10px;padding:7px 0;border-top:1px solid var(--line)}
input,select{font:inherit;color:var(--ink);background:var(--bg);border:1px solid var(--line);border-radius:8px;padding:8px;max-width:55%}
input[type=checkbox]{width:22px;height:22px}
a{color:var(--acc)}
</style></head><body>
<header><h1>Ford Nugget</h1><span id="pAl" class="pill" style="display:none">Störung</span><span id="pBus" class="pill">Bus</span><span id="pFrost" class="pill">Frost</span></header>
<main>
<section><h2>Meldungen</h2>
 <div id="alarme"><span class="mut">keine</span></div>
 <div class="row" style="margin-top:8px"><button id="bQuitt" onclick="set('quitt',1)">Quittieren</button><button id="bNacht" onclick="set('nacht',S.nachtSw?0:1)">–</button></div>
 <div class="note" id="nachtNote"></div>
</section>
<section><h2>Klima</h2>
 <div class="grid2"><div><div class="big" id="tIn">–</div><div class="mut">innen</div></div>
 <div><div class="big" id="tOut">–</div><div class="mut">außen</div></div></div>
 <div class="row"><span>Kühlbox</span><span id="tKb">–</span></div>
 <div class="row"><span>Zündung / Motor</span><span id="ign">–</span></div>
</section>
<section><h2>Standheizung</h2>
 <div class="row"><button id="bHeiz" onclick="set('heizung',S.heizung?0:1)">–</button>
  <div class="step"><button onclick="set('soll',S.soll-1)">−</button><b id="soll">–</b><button onclick="set('soll',S.soll+1)">+</button></div></div>
 <div class="row"><span>Modus</span><span class="seg"><button id="mC" onclick="set('modus','COMFORT')">Comfort</button><button id="mI" onclick="set('modus','INTENSIV')">Intensiv</button></span></div>
 <div class="row"><span>Rückmeldung</span><span id="hSt">–</span></div>
 <div class="row"><span>Überwachung</span><span id="hUe">–</span></div>
 <div class="row"><span>Fehler</span><span id="hErr">–</span></div>
 <div class="row"><span>Auslass</span><span id="hAus">–</span></div>
 <div class="row"><span>Frostwächter</span><span id="frost">–</span></div>
</section>
<section><h2>Kühlbox</h2>
 <div class="seg" id="kSeg"></div>
 <div class="row" style="margin-top:8px"><span>Kompressor</span><span id="komp">–</span></div>
</section>
<section><h2>Wasser</h2>
 <div class="row"><span>Frischwasser</span><span style="display:flex;gap:8px;align-items:center"><span id="wF">–</span><span class="bar"><i id="wFb"></i></span></span></div>
 <div class="row"><span>Grauwasser</span><span style="display:flex;gap:8px;align-items:center"><span id="wG">–</span><span class="bar"><i id="wGb"></i></span></span></div>
 <div class="row"><button id="bPump" onclick="set('pumpe',S.pumpe?0:1)">–</button><span id="hahn">–</span></div>
 <div class="note">Die Pumpe läuft nur, solange der Hahn offen ist.</div>
</section>
<section><h2>Batterie</h2>
 <div class="grid2"><div><div class="big" id="soc">–</div><div class="mut">Ladezustand</div></div>
 <div><div class="big" id="bV">–</div><div class="mut">Spannung</div></div></div>
 <div class="row"><span>Strom</span><span id="bA">–</span></div>
 <div class="row"><span>Verfügbar / Max</span><span id="bC">–</span></div>
 <div class="row"><span>Temperatur / SOH</span><span id="bT">–</span></div>
 <div class="row"><span>Landstrom</span><span id="lad">–</span></div>
</section>
<section><h2>Bus</h2>
 <div class="row"><span>Betriebsart</span><span id="bm">–</span></div>
 <div class="row"><span>Köpfe / Prüfsummenfehler</span><span id="bc">–</span></div>
 <div class="row"><span>Echo fehlt / Sendefehler</span><span id="be">–</span></div>
 <div class="row"><span>Master-Starts / Rückfälle</span><span id="bf">–</span></div>
 <div class="row"><span>Firmware / Laufzeit</span><span id="fw">–</span></div>
 <div class="row"><span>WLAN / MQTT</span><span id="net">–</span></div>
 <div class="note" id="busNote"></div>
</section>
<details><summary>Einstellungen</summary><section>
 <form id="cf" onsubmit="return saveCfg()">
 <label>ESP darf Master sein (wenn kein Display sendet)<input type="checkbox" name="master"></label>
 <label>Frostwächter über Innentemperatur<input type="checkbox" name="fr_sw"></label>
 <label>Einschalten bei ≤ °C<input type="number" name="fr_ein" min="0" max="10"></label>
 <label>Sollwert im Frostbetrieb °C<input type="number" name="fr_soll" min="8" max="20"></label>
 <label>Mindestlaufzeit min<input type="number" name="fr_min" min="5" max="240"></label>
 <label>Frostkontakt (Öffner gegen GND)<input type="checkbox" name="fr_kon"></label>
 <label>GPIO des Kontakts<select name="fr_pin"><option>25</option><option>26</option><option>27</option><option>32</option><option>33</option></select></label>
 <label>Summer<select name="bz_typ"><option value="0">aus</option><option value="1">aktiv (ein Ton)</option><option value="2">passiv (Tonhöhen)</option></select></label>
 <label>GPIO des Summers<select name="bz_pin"><option>25</option><option>26</option><option>32</option><option>33</option></select></label>
 <label>Nachtschalter (schließt gegen GND)<select name="nt_pin"><option value="0">keiner</option><option>25</option><option>26</option><option>32</option><option>33</option></select></label>
 <label>MQTT Broker<input name="mqtt_broker"></label>
 <label>MQTT Port<input name="mqtt_port"></label>
 <label>MQTT Benutzer<input name="mqtt_user"></label>
 <label>MQTT Passwort<input name="mqtt_pass" type="password" placeholder="unverändert"></label>
 <div class="row"><button class="on">Speichern</button><span id="cfMsg" class="mut"></span></div>
 </form>
 <div class="note">Änderungen an GPIOs und Summer gelten nach einem Neustart.</div>
 <h2 style="margin-top:14px">Töne vorspielen</h2><div id="toene"></div>
 <div class="note"><a href="/update">Firmware-Update</a> · <a href="/wifi">WLAN ändern</a> · <a href="/restart" onclick="return confirm('Neu starten?')">Neustart</a></div>
</section></details>
<details><summary>Frames (Diagnose)</summary><section><table id="ft"></table></section></details>
</main>
<script>
var S={},cfgLoaded=false;
var TONE=['Düdit: Start, alles verbunden / WLAN wieder da','Düdot: Start ohne WLAN oder MQTT / WLAN weg','Dit: Bus gestört, Werte fehlen oder unplausibel',
 'Dit-dit: Heizung hat den Start bestätigt','Dot: Grauwasser voll','Dot-dot: Batterie niedrig','Dütot: Heizung antwortet nicht',
 '2× Dütot: Frost, Heizung nicht steuerbar','3× Dütot: Heizung startet nicht','3× langer Dot: Batterie kritisch','Sirene: Landstrom bei Zündung'];
function $(i){return document.getElementById(i)}
function n(v,d,u){return v==null?'–':Number(v).toFixed(d)+(u||'')}
function set(k,v){fetch('/api/set?'+k+'='+encodeURIComponent(v)).then(load)}
function saveCfg(){var f=$('cf'),q=[];for(var e of f.elements){if(!e.name)continue;if(e.type=='checkbox')q.push(e.name+'='+(e.checked?1:0));else if(e.name!='mqtt_pass'||e.value)q.push(e.name+'='+encodeURIComponent(e.value))}
 fetch('/api/cfg?'+q.join('&')).then(r=>r.text()).then(t=>{$('cfMsg').textContent=t;cfgLoaded=false;load()});return false}
function pill(e,t,c){e.textContent=t;e.className='pill '+c}
function load(){fetch('/api/state').then(r=>r.json()).then(s=>{S=s;var h=s.ha,m=s.master;
 $('tIn').innerHTML=n(h.t_innen,1)+'<small> °C</small>';$('tOut').innerHTML=n(h.t_aussen,1)+'<small> °C</small>';
 $('tKb').textContent=n(h.t_kuehlbox,0,' °C');$('ign').textContent=(h.zuendung||'–')+' / '+(h.motor||'–');
 $('bHeiz').textContent=s.heizung?'Heizung an':'Heizung aus';$('bHeiz').className=s.heizung?'on':'';$('bHeiz').disabled=!m;
 $('soll').textContent=s.soll+' °C';$('mC').className=s.intensiv?'':'on';$('mI').className=s.intensiv?'on':'';
 $('hSt').textContent=h.heiz_status;$('hUe').textContent=h.heiz_ueberwachung;$('hUe').className=/ALARM/.test(h.heiz_ueberwachung)?'alarm':'';
 $('hErr').textContent=h.heiz_fehler;$('hAus').textContent=n(h.t_auslass,0,' °C');
 $('frost').textContent=h.frost_status;$('frost').className=/ALARM|FROST/.test(h.frost_status)?'alarm':'';
 var k='';for(var i=0;i<=5;i++)k+='<button '+(m?'':'disabled ')+'class="'+(s.kuehl==i?'on':'')+'" onclick="set(\'kuehl\','+i+')">'+(i?i:'Aus')+'</button>';$('kSeg').innerHTML=k;
 $('komp').textContent=h.kuehl_komp||'–';
 $('wF').textContent=n(h.wasser_frisch,0,' %');$('wFb').style.width=(h.wasser_frisch||0)+'%';
 $('wG').textContent=n(h.wasser_grau,0,' %');$('wGb').style.width=(h.wasser_grau||0)+'%';
 $('bPump').textContent=s.pumpe?'Pumpe freigegeben':'Pumpe gesperrt';$('bPump').className=s.pumpe?'on':'';$('bPump').disabled=!m;
 $('hahn').textContent='Hahn '+(h.wasser_hahn||'–');
 $('soc').innerHTML=n(h.batt_soc,0)+'<small> %</small>';$('bV').innerHTML=n(h.batt_volt,2)+'<small> V</small>';
 $('bA').textContent=n(h.batt_amp,2,' A');$('bC').textContent=n(h.batt_cap,0)+' / '+n(h.batt_maxcap,0,' Ah');
 $('bT').textContent=n(h.batt_temp,1,' °C')+' / '+n(h.batt_soh,0,' %');
 $('lad').textContent=h.charger_status=='Verbunden'?('ja, '+n(h.charger_strom,1,' A')):'nein';
 $('bm').textContent=h.bus_modus;$('bc').textContent=s.bus.headers+' / '+s.bus.csErr;$('be').textContent=s.bus.echoErr+' / '+s.bus.txErr;
 $('bf').textContent=s.bus.masterStarts+' / '+s.bus.fallbacks;$('fw').textContent=s.fw+' / '+h.sys_uptime+' min';
 $('net').textContent=h.sys_rssi+' dBm / '+(s.mqtt?'verbunden':'getrennt');
 $('busNote').textContent=m?'':'Der ESP hört nur mit. Bedienung über das Display. Schalter hier sind gesperrt.';
 var al=s.alarme;$('alarme').innerHTML=al.length?al.map(function(a){return '<div class="row"><span class="'+(a.q?'mut':'alarm')+'">'+a.t+'</span><span class="mut">'+(a.q?'quittiert':'')+'</span></div>'}).join(''):'<span class="mut">keine</span>';
 $('bQuitt').disabled=!al.some(function(a){return !a.q});
 $('bNacht').textContent=s.nacht?'Nachtmodus an':'Nachtmodus aus';$('bNacht').className=s.nacht?'on':'';
 $('nachtNote').textContent=(s.nacht?'Nachts nur wichtige Alarme (Landstrom, Heizung, Frost, Batterie kritisch).':'')+(s.nachtHw?' Eingeschaltet über den Schalter.':'')+(s.bz?'':' Kein Summer eingestellt.');
 var pa=$('pAl');pa.style.display=al.length?'':'none';pill(pa,'Störung',al.some(function(a){return !a.q})?'bad':'warn');
 pill($('pBus'),h.bus_modus,m?'ok':(h.bus_modus=='Mithören'?'warn':'bad'));
 pill($('pFrost'),'Frost: '+h.frost_status.split(':')[0],/ALARM|FROST/.test(h.frost_status)?'bad':(h.frost_status=='BEREIT'?'ok':''));
 var t='<tr><th>ID</th><th>Daten</th><th>Alter ms</th><th>ok</th><th>Fehler</th></tr>';
 for(var f of s.frames)t+='<tr><td>'+f.id+'</td><td>'+f.d+'</td><td>'+f.age+'</td><td>'+f.cnt+'</td><td>'+f.err+'</td></tr>';$('ft').innerHTML=t;
 if(!cfgLoaded){cfgLoaded=true;var f=$('cf');for(var e of f.elements){if(!e.name||!(e.name in s.cfg))continue;if(e.type=='checkbox')e.checked=!!s.cfg[e.name];else e.value=s.cfg[e.name]}}
 }).catch(()=>{pill($('pBus'),'keine Verbindung','bad')})}
(function(){var h='';TONE.forEach(function(t,i){h+='<div class="row"><span>'+t+'</span><button onclick="set(\'ton\','+i+')">▶</button></div>'});$('toene').innerHTML=h})();
load();setInterval(load,1500);
</script></body></html>)HTML";

void handleRoot() { server.send_P(200, "text/html; charset=utf-8", PAGE); }

void handleState() {
  String s; s.reserve(3600);
  s = "{\"fw\":\"" FW_VERSION "\",";
  s += "\"master\":"; s += istMaster() ? "true" : "false";
  s += ",\"mqtt\":"; s += mqtt.connected() ? "true" : "false";
  s += ",\"heizung\":"; s += anzeigeHeizung() ? "true" : "false";
  s += ",\"soll\":"; s += String(anzeigeSoll());
  s += ",\"intensiv\":"; s += heizIntensiv ? "true" : "false";
  s += ",\"kuehl\":"; s += String(anzeigeKuehl());
  s += ",\"pumpe\":"; s += pumpeFrei ? "true" : "false";
  s += ",\"nacht\":"; s += nachtAktiv() ? "true" : "false";
  s += ",\"nachtSw\":"; s += nachtSw ? "true" : "false";
  s += ",\"nachtHw\":"; s += nachtHw ? "true" : "false";
  s += ",\"bz\":"; s += rtBzTyp ? "true" : "false";
  s += ",\"alarme\":[";
  { bool f1 = true;
    for (uint8_t i = 0; i < A_ANZAHL; i++) if (AST[i].aktiv) {
      if (!f1) s += ',';
      f1 = false;
      s += "{\"t\":\""; s += ADEF[i].text; s += "\",\"q\":"; s += AST[i].quitt ? "true" : "false"; s += '}';
    } }
  s += ']';
  BusStat b; memcpy(&b, (const void*)&bst, sizeof(b));
  s += ",\"bus\":{\"headers\":"; s += String((unsigned long)b.headers);
  s += ",\"csErr\":"; s += String((unsigned long)b.csErr);
  s += ",\"garbage\":"; s += String((unsigned long)b.garbage);
  s += ",\"echoErr\":"; s += String((unsigned long)b.echoErr);
  s += ",\"txErr\":"; s += String((unsigned long)b.txErr);
  s += ",\"fallbacks\":"; s += String((unsigned long)b.fallbacks);
  s += ",\"masterStarts\":"; s += String((unsigned long)b.masterStarts);
  s += ",\"cycles\":"; s += String((unsigned long)b.cycles);
  s += "},\"cfg\":{\"master\":"; s += cfg.masterAuto ? "1" : "0";
  s += ",\"fr_sw\":"; s += cfg.frostSw ? "1" : "0";
  s += ",\"fr_kon\":"; s += cfg.frostKontakt ? "1" : "0";
  s += ",\"fr_pin\":"; s += String((int)cfg.frostPin);
  s += ",\"fr_ein\":"; s += String((int)cfg.frostEin);
  s += ",\"fr_soll\":"; s += String((int)cfg.frostSoll);
  s += ",\"fr_min\":"; s += String((int)cfg.frostMinMin);
  s += ",\"bz_typ\":"; s += String((int)cfg.bzTyp);
  s += ",\"bz_pin\":"; s += String((int)cfg.bzPin);
  s += ",\"nt_pin\":"; s += String((int)cfg.ntPin);
  s += ",\"mqtt_broker\":\""; s += cfg.mqttBroker;
  s += "\",\"mqtt_port\":\""; s += cfg.mqttPort;
  s += "\",\"mqtt_user\":\""; s += cfg.mqttUser;
  s += "\"},\"frames\":[";
  bool first = true; uint32_t now = millis();
  for (uint8_t id = 0; id < 64; id++) {
    if (!fr[id].ok && !fr[id].err) continue;
    char line[120]; char hex[30] = ""; uint8_t d[8], nn; uint32_t t, c, e;
    portENTER_CRITICAL(&frMux);
    memcpy(d, fr[id].d, 8); nn = fr[id].n; t = fr[id].tOk; c = fr[id].cnt; e = fr[id].err;
    portEXIT_CRITICAL(&frMux);
    for (uint8_t i = 0; i < nn && i < 8; i++) snprintf(hex + i * 3, 4, "%02X ", d[i]);
    snprintf(line, sizeof(line), "%s{\"id\":\"%02X\",\"d\":\"%s\",\"age\":%lu,\"cnt\":%lu,\"err\":%lu}",
             first ? "" : ",", id, hex, (unsigned long)(fr[id].ok ? now - t : 0), (unsigned long)c, (unsigned long)e);
    s += line; first = false;
  }
  s += "],\"ha\":"; s += haState(); s += "}";
  server.send(200, "application/json", s);
}

void handleSet() {
  if (server.hasArg("heizung")) setHeizung(server.arg("heizung").toInt() != 0);
  if (server.hasArg("soll"))    setSoll(server.arg("soll").toInt());
  if (server.hasArg("modus"))   setIntensiv(server.arg("modus") == "INTENSIV");
  if (server.hasArg("kuehl"))   setKuehl(server.arg("kuehl").toInt());
  if (server.hasArg("pumpe"))   setPumpe(server.arg("pumpe").toInt() != 0);
  if (server.hasArg("nacht"))   setNacht(server.arg("nacht").toInt() != 0);
  if (server.hasArg("quitt"))   alarmeQuittieren();
  if (server.hasArg("ton"))     { bzSpiel((int8_t)server.arg("ton").toInt()); server.send(200, "text/plain", rtBzTyp ? "OK" : "Summer ist aus"); return; }
  lastMqttPub = 0;
  server.send(200, "text/plain", istMaster() ? "OK" : "ESP ist nicht Master");
}

void handleCfg() {
  bool mqttChanged = false;
  NuggetCfg alt = cfg;
  if (server.hasArg("master"))  cfg.masterAuto   = server.arg("master").toInt() != 0;
  if (server.hasArg("fr_sw"))   cfg.frostSw      = server.arg("fr_sw").toInt() != 0;
  if (server.hasArg("fr_kon"))  cfg.frostKontakt = server.arg("fr_kon").toInt() != 0;
  if (server.hasArg("fr_pin"))  cfg.frostPin     = (uint8_t)server.arg("fr_pin").toInt();
  if (server.hasArg("fr_ein"))  cfg.frostEin     = (int8_t)server.arg("fr_ein").toInt();
  if (server.hasArg("fr_soll")) cfg.frostSoll    = (uint8_t)server.arg("fr_soll").toInt();
  if (server.hasArg("fr_min"))  cfg.frostMinMin  = (uint8_t)server.arg("fr_min").toInt();
  if (server.hasArg("bz_typ"))  cfg.bzTyp        = (uint8_t)server.arg("bz_typ").toInt();
  if (server.hasArg("bz_pin"))  cfg.bzPin        = (uint8_t)server.arg("bz_pin").toInt();
  if (server.hasArg("nt_pin"))  cfg.ntPin        = (uint8_t)server.arg("nt_pin").toInt();
  if ((cfg.bzTyp && cfg.bzPin == cfg.frostPin) || (cfg.ntPin && (cfg.ntPin == cfg.frostPin || (cfg.bzTyp && cfg.ntPin == cfg.bzPin)))) {
    cfg = alt;
    server.send(200, "text/plain", "nicht gespeichert: GPIO doppelt belegt");
    return;
  }
  if (server.hasArg("mqtt_broker")) { strlcpy(cfg.mqttBroker, server.arg("mqtt_broker").c_str(), sizeof(cfg.mqttBroker)); mqttChanged = true; }
  if (server.hasArg("mqtt_port"))   strlcpy(cfg.mqttPort, server.arg("mqtt_port").c_str(), sizeof(cfg.mqttPort));
  if (server.hasArg("mqtt_user"))   strlcpy(cfg.mqttUser, server.arg("mqtt_user").c_str(), sizeof(cfg.mqttUser));
  if (server.hasArg("mqtt_pass"))   strlcpy(cfg.mqttPass, server.arg("mqtt_pass").c_str(), sizeof(cfg.mqttPass));
  clampCfg();
  saveCfg();
  if (mqttChanged) { mqtt.disconnect(); lastMqttTry = 0; }
  bool neustart = cfg.frostPin != rtFrPin || cfg.bzTyp != rtBzTyp || (cfg.bzTyp && cfg.bzPin != rtBzPin) || cfg.ntPin != rtNtPin;
  server.send(200, "text/plain", neustart ? "gespeichert, GPIO-Änderung gilt nach Neustart" : "gespeichert");
}

void handleWifiGet() {
  server.send(200, "text/html; charset=utf-8",
    "<!doctype html><meta charset=utf-8><meta name=viewport content='width=device-width,initial-scale=1'>"
    "<body style='font:16px system-ui;max-width:420px;margin:30px auto;padding:0 16px'><h2>WLAN</h2>"
    "<form method=post>Name<br><input name=ssid style='width:100%;padding:8px'><br><br>Passwort<br>"
    "<input name=pass type=password style='width:100%;padding:8px'><br><br><button style='padding:10px 16px'>Speichern und neu starten</button></form>"
    "<p><a href='/'>zurück</a></p>");
}

void handleWifiPost() {
  String ssid = server.arg("ssid"), pass = server.arg("pass");
  if (ssid.length() == 0) { server.send(400, "text/plain", "Name fehlt"); return; }
  server.send(200, "text/plain", "Gespeichert. Neustart ...");
  delay(300);
  WiFi.persistent(true);
  WiFi.begin(ssid.c_str(), pass.c_str());
  delay(1500);
  ESP.restart();
}

void handleUpdateGet() {
  server.send(200, "text/html; charset=utf-8",
    "<!doctype html><meta charset=utf-8><meta name=viewport content='width=device-width,initial-scale=1'>"
    "<body style='font:16px system-ui;max-width:420px;margin:30px auto;padding:0 16px'><h2>Firmware-Update</h2>"
    "<p>Aktuell: " FW_VERSION "</p><form method=post enctype=multipart/form-data>"
    "<input type=file name=update accept='.bin'><br><br><button style='padding:10px 16px'>Hochladen</button></form>"
    "<p><a href='/'>zurück</a></p>");
}

void handleUpdatePost() {
  bool ok = !Update.hasError();
  server.send(200, "text/plain", ok ? "Update OK. Neustart ..." : "Update FEHLGESCHLAGEN");
  delay(500);
  if (ok) ESP.restart();
}

void handleUpdateUpload() {
  HTTPUpload& up = server.upload();
  if (up.status == UPLOAD_FILE_START)      { Update.begin(UPDATE_SIZE_UNKNOWN); }
  else if (up.status == UPLOAD_FILE_WRITE) { Update.write(up.buf, up.currentSize); esp_task_wdt_reset(); }
  else if (up.status == UPLOAD_FILE_END)   { Update.end(true); }
}

// ------------------------------------------------------------------
// WLAN (blockiert nie den Bus)
// ------------------------------------------------------------------
bool          apAktiv = false;
unsigned long wifiWegSeit = 0, lastWifiKick = 0;
bool          mdnsGestartet = false;
bool          otaGeprueft = false;
bool          wlanWegGemeldet = false;

void wifiTick() {
  unsigned long now = millis();
  if (WiFi.status() == WL_CONNECTED) {
    wifiWegSeit = 0;
    if (wlanWegGemeldet) { wlanWegGemeldet = false; if (!nachtAktiv()) bzSpiel(M_DUEDIT); }
    if (apAktiv) { WiFi.softAPdisconnect(true); WiFi.mode(WIFI_STA); apAktiv = false; }
    if (!mdnsGestartet) { mdnsGestartet = MDNS.begin("nugget"); }
    if (!otaGeprueft) {                          // neue Firmware als gut markieren
      otaGeprueft = true;
      esp_ota_mark_app_valid_cancel_rollback();
    }
    return;
  }
  if (!wifiWegSeit) wifiWegSeit = now ? now : 1;
  if (startTonFertig && !wlanWegGemeldet && now - wifiWegSeit > 120000UL) { wlanWegGemeldet = true; if (!nachtAktiv()) bzSpiel(M_DUEDOT); }
  if (now - wifiWegSeit > 60000UL && !apAktiv) {  // Hotspot zum Einrichten, WLAN-Suche laeuft weiter
    WiFi.mode(WIFI_AP_STA);
    WiFi.softAP(AP_SSID, AP_PASS);
    apAktiv = true;
  }
  if (now - wifiWegSeit > 30000UL && now - lastWifiKick > 30000UL) { lastWifiKick = now; WiFi.reconnect(); }
}

// ------------------------------------------------------------------
// Setup / Loop
// ------------------------------------------------------------------
void setup() {
  Serial.begin(115200);
  Serial.println("\n=== Nugget LIN " FW_VERSION " ===");

  memset(fr, 0, sizeof(fr));
  loadAll();
  rtFrPin = cfg.frostPin;
  rtBzTyp = cfg.bzTyp; rtBzPin = cfg.bzPin;
  rtNtPin = cfg.ntPin;
  pinMode(rtFrPin, INPUT_PULLUP);
  if (rtNtPin) { pinMode(rtNtPin, INPUT_PULLUP); delay(2); nachtHw = ntRohAlt = (digitalRead(rtNtPin) == LOW); }
  bzInit();

  // Transceiver: TXD zuerst HIGH, dann wecken -> normaler Flankenmodus des TJA1020
  pinMode(LIN_TX_PIN, OUTPUT);
  digitalWrite(LIN_TX_PIN, HIGH);
  pinMode(LIN_SLP_PIN, OUTPUT);
  digitalWrite(LIN_SLP_PIN, LOW);
  delay(5);
  digitalWrite(LIN_SLP_PIN, HIGH);
  delay(5);
  Serial2.setRxBufferSize(512);
  Serial2.begin(LIN_BAUD, SERIAL_8N1, LIN_RX_PIN, LIN_TX_PIN);
  Serial2.setRxFIFOFull(1);

#if ESP_ARDUINO_VERSION_MAJOR >= 3
  esp_task_wdt_config_t wdtCfg = { .timeout_ms = WDT_TIMEOUT_S * 1000, .idle_core_mask = 0, .trigger_panic = true };
  esp_task_wdt_reconfigure(&wdtCfg);
#else
  esp_task_wdt_init(WDT_TIMEOUT_S, true);
#endif
  esp_task_wdt_add(NULL);

  xTaskCreatePinnedToCore(linTask, "lin", 4096, NULL, 5, NULL, 1);
  if (rtBzTyp) xTaskCreatePinnedToCore(bzTask, "bz", 2048, NULL, 2, NULL, 0);

  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.setHostname("nugget");
  WiFi.begin();                                   // gespeicherte Zugangsdaten der v10.3

  server.on("/", handleRoot);
  server.on("/api/state", handleState);
  server.on("/api/set", handleSet);
  server.on("/api/cfg", handleCfg);
  server.on("/wifi", HTTP_GET, handleWifiGet);
  server.on("/wifi", HTTP_POST, handleWifiPost);
  server.on("/restart", []() { server.send(200, "text/plain", "Neustart ..."); delay(300); ESP.restart(); });
  server.on("/update", HTTP_GET, handleUpdateGet);
  server.on("/update", HTTP_POST, handleUpdatePost, handleUpdateUpload);
  server.begin();
}

unsigned long lastSek = 0, lastPulse = 0, lastBeatCheck = 0;
uint32_t      lastBeatVal = 0;

void loop() {
  esp_task_wdt_reset();
  server.handleClient();
  wifiTick();
  mqttTick();
  saveCtrlTick();

  unsigned long now = millis();
  if (now - lastSek >= 500) {
    lastSek = now;
    berechne();
    nachtTick();
    frostTick();
    heizTick();
    alarmTick();
    startTonTick();
  }
  if (now - lastPulse >= PULSE_EVERY_MS) { lastPulse = now; pulseFrames = 3; }

  // LIN-Task haengt? Dann Neustart.
  if (now - lastBeatCheck >= 10000UL) {
    lastBeatCheck = now;
    if (linBeat == lastBeatVal) ESP.restart();
    lastBeatVal = linBeat;
  }
  delay(2);
}
