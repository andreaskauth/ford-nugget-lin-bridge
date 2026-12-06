# Firmware

`nugget_lin_v11/nugget_lin_v11.ino` ist ein einzelner Arduino-Sketch.

## Kompilieren

| Einstellung | Wert |
|---|---|
| Arduino IDE | 2.x |
| Board-Paket | esp32 von Espressif, getestet mit 3.3.8 |
| Board | ESP32 Dev Module |
| Partition Scheme | Minimal SPIFFS (1.9MB APP with OTA) |
| Bibliothek | PubSubClient (Nick O'Leary) |

WiFiManager wird ab v11 nicht mehr gebraucht.

## Erstes Flashen

Per USB aus der Arduino IDE. Danach verbindet sich der ESP mit dem gespeicherten WLAN. Ohne Verbindung öffnet er nach 60 Sekunden den Hotspot `NuggetLIN` (Passwort `nugget12`); die WLAN-Daten trägt man unter `http://192.168.4.1/wifi` ein. Das Passwort des Hotspots steht oben im Sketch und sollte geändert werden.

## Update über WLAN

1. In der IDE „Sketch → Kompilierte Binärdatei exportieren".
2. `http://nugget.local/update` öffnen.
3. Die Datei `nugget_lin_v11.ino.bin` hochladen (nicht `bootloader` oder `merged`).

Einstellungen und WLAN-Daten bleiben erhalten. Ein Umstieg von v10.3 funktioniert auf demselben Weg, die MQTT-Zugangsdaten werden übernommen.

## Einstellungen

Auf der Weboberfläche unter „Einstellungen":

| Einstellung | Vorgabe |
|---|---|
| ESP darf Master sein | ein |
| Frostwächter über Innentemperatur | aus |
| Einschalten bei | 4 °C |
| Sollwert im Frostbetrieb | 15 °C |
| Mindestlaufzeit | 30 min |
| Frostkontakt | aus, GPIO27 |
| Summer | aus, GPIO26 |
| Nachtschalter | keiner |
| MQTT | Broker, Port, Benutzer, Passwort |

## Weboberfläche und Sicherheit

Die Oberfläche hat keine Anmeldung. Wer im selben Netz ist, kann die Heizung schalten und eine Firmware einspielen. Der ESP gehört in ein eigenes, nicht öffentliches WLAN.

## Reihenfolge für die Inbetriebnahme

1. Mit angeschlossenem Originaldisplay flashen. Erwartet: „Mithören", plausible Werte, Prüfsummenfehler 0.
2. Master-Pull-up vorbereiten ([docs/hardware.md](../docs/hardware.md)).
3. Display abstecken, Pull-up einstecken. Nach 8 Sekunden: „Master". „Echo fehlt" und „Sendefehler" müssen bei 0 bleiben.
4. Kühlbox, Pumpe und Heizung einzeln prüfen.
5. Erst danach den Frostwächter einschalten.
