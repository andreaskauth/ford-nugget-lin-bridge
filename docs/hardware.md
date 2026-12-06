# Hardware

## Bauteile

| Teil | Hinweis |
|---|---|
| ESP32-DevKitC | 5-V-Versorgung über einen eigenen Wandler aus dem Bordnetz |
| LIN-Transceiver mit TJA1020 | getestet: FST T151 |
| Widerstand 1 kΩ, ¼ W | nur für den Master-Betrieb |
| Diode 1N4148 oder 1N4007 | nur für den Master-Betrieb |
| optional: Thermostat mit Öffnerkontakt | Frostwächter |
| optional: passiver Summer 5 V, NPN-Transistor (BC337, BC547 oder 2N2222), 1 kΩ, 10 kΩ, 1N4148 | Tonmeldungen |
| optional: Kippschalter | Nachtmodus |

## Verdrahtung

| Transceiver | ESP32 | Bemerkung |
|---|---|---|
| TX (Daten vom Bus) | GPIO16 | Empfang |
| RX (Daten zum Bus) | GPIO17 | Senden |
| SLP | GPIO4 | HIGH = Transceiver wach |
| GND | GND | gemeinsame Masse mit dem Bordnetz |
| 12 V | – | Bordnetz, dieselbe Versorgung wie die übrigen Busteilnehmer |
| LIN | – | LIN-Leitung des Wohnraumbusses |

SLP gehört an GPIO4, nicht fest an 3,3 V (so stand es in älteren Anleitungen). Die Firmware legt GPIO17 zuerst auf HIGH und weckt den Transceiver erst danach. Der TJA1020 wählt seinen Flankenmodus nach dem Pegel an TXD im Moment des Aufweckens; liegt TXD dabei auf LOW, arbeitet er mit langsamen Flanken, die für 19 200 Baud grenzwertig sind.

## Master-Pull-up

Ein LIN-Bus braucht am Master einen Pull-up von 1 kΩ gegen die Versorgung, in Reihe mit einer Diode. Im Originalzustand sitzt er im Display. Viele Transceiver-Module haben ihn nicht bestückt.

```
12 V ──►|── 1 kΩ ── LIN
      Diode
(Ring der Diode zeigt zum Widerstand)
```

- **Display angeschlossen:** kein eigener Pull-up, sonst hat der Bus zwei.
- **Display abgesteckt, ESP ist Master:** Pull-up einbauen, am besten steckbar.

Ohne Pull-up hängt der Bus nur an den schwachen Pull-ups der Teilnehmer (je etwa 30 kΩ). Das funktioniert oft, aber mit langsamen Flanken und wenig Reserve, besonders bei Kälte. Auf der Weboberfläche zeigt sich das an steigenden Zählern „Echo fehlt", „Sendefehler" oder „Prüfsummenfehler".

Die Diode verhindert, dass der Bus eine abgeschaltete 12-V-Versorgung des Moduls rückwärts speist. Für einen kurzen Test am laufenden Bordnetz genügt der Widerstand allein.

## Frostkontakt (optional)

Ein einfacher Thermostat mit Öffnerkontakt zwischen einem GPIO und GND. Der ESP schaltet den internen Pull-up ein.

| Kontakt | Bedeutung |
|---|---|
| geschlossen | kein Frost |
| offen (länger als 5 s) | Frost **oder** Drahtbruch: Heizung an |

Zulässige Pins: 25, 26, 27, 32, 33 (Vorgabe 27). Der Eingang ist ab Werk ausgeschaltet und wird in den Einstellungen aktiviert. Der Thermostat muss also bei Frost **öffnen**.

Lange Leitungen im Fahrzeug fangen Störungen ein. Verdrillte Leitung verwenden und bei Bedarf 100 nF zwischen Pin und GND setzen.

## Originaldisplay und ESP gleichzeitig

Der Transceiver darf parallel zum Display am Bus hängen. Die Firmware erkennt den fremden Master und sendet dann nicht.

## Summer (optional)

Empfohlen ist ein **passiver** Summer: Die Firmware erzeugt dann verschiedene Tonhöhen, und „Düdit" klingt anders als „Düdot". Ein aktiver Summer geht auch, dann unterscheiden sich die Meldungen nur im Rhythmus.

Unterscheiden: An 5 V Gleichspannung piept ein aktiver Summer, ein passiver knackt nur.

Anschluss über einen Transistor, weil ein magnetischer Summer mehr Strom braucht, als ein GPIO liefern darf:

| Verbindung | |
|---|---|
| Summer | zwischen 5 V und Kollektor |
| Emitter | GND |
| Basis | über 1 kΩ an GPIO26 |
| Basis | über 10 kΩ an GND, hält den Summer beim Start und während eines Updates stumm |
| 1N4148 | parallel zum Summer, Ring an 5 V (nur bei magnetischem Summer) |

5 V kommen vom 5-V-Pin des DevKits. Ein reines Piezoplättchen (ohne Spule) kann auch direkt mit 100 Ω in Reihe am GPIO hängen, ist dann aber leise.

In den Einstellungen Summertyp und GPIO wählen (zulässig: 25, 26, 32, 33), danach neu starten. Unter „Töne vorspielen" lässt sich jeder Ton einzeln anhören.

## Nachtschalter (optional)

Ein Kippschalter zwischen einem GPIO und GND. Der ESP schaltet den internen Pull-up ein.

| Schalter | Bedeutung |
|---|---|
| geschlossen | Nachtmodus: nur noch die wichtigen Alarme sind hörbar |
| offen oder Drahtbruch | Normalbetrieb |

Den Schalter nicht in die Leitung zum Summer legen. Er würde dann auch die Alarme stumm schalten, die nachts wichtig sind (Heizung, Frost, Batterie kritisch). Welche Meldungen im Nachtmodus durchkommen, steht in [meldungen.md](meldungen.md).

Der Nachtmodus lässt sich zusätzlich über die Weboberfläche und Home Assistant schalten. Er ist aktiv, sobald eine der beiden Quellen ihn einschaltet.
