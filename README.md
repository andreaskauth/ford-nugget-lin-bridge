# Nugget LIN Bridge

[![License: MIT](https://img.shields.io/badge/License-MIT-yellow.svg)](LICENSE)
[![Platform: ESP32](https://img.shields.io/badge/Platform-ESP32-blue.svg)](https://www.espressif.com/)
[![Home Assistant](https://img.shields.io/badge/Home%20Assistant-Compatible-41BDF5.svg)](https://www.home-assistant.io/)

ESP32-Firmware für den Wohnraum-LIN-Bus im Ford Nugget (Westfalia, V362). Sie liest Temperaturen, Füllstände, Batterie und Heizungsstatus aus, stellt sie per MQTT in Home Assistant bereit und kann das Originaldisplay als Bus-Master ersetzen.

## Vorwort

Diese Doku ist mit Claude.AI - Verschiedene Modelle entstanden und noch nicht ausgereift, jedoch vollständig funktionsfähig. Mit Version 9.0 habe ich die Firmware-Datei des LIN-Bus-ESP von AndiM (herzlichen Dank dafür) überlassen bekommen und selbst weiterentwickelt - in der Firmware findet ihr die Historie meiner Zufügungen.
Das ganze funktioniert auch ohne Homeassistant - der ESP gibt die MQTTs raus und ihr könnt damit machen was ihr wollt - mir war es aber wichtig, das alte Display vollständig zu ersetzen. Unter Issues ein paar mir bekannte Bugs, die aktuell meinen Campingalltag jedoch nicht einschränken.

Ab Version 11 ist der Buskern neu geschrieben, auf Grundlage der ausgelesenen Displayfirmware und eigener Mitschnitte am Fahrzeug.

> **Stand v11.1.1 (Dezember 2026):** Der Buskern wurde komplett neu gebaut. Das Mithören neben dem Originaldisplay ist gegen echte Mitschnitte geprüft. Der Master-Betrieb ist bisher nur simuliert und am Fahrzeug **noch nicht erprobt**. Wer ihn nutzt, testet mit.

## Was die Firmware kann

| Bereich | Funktion |
|---|---|
| Sensoren | Innen-, Außen- und Kühlboxtemperatur, Frisch- und Grauwasser, Wasserhahn, Zündung, Motor |
| Batterie | Spannung, Strom, Ladezustand, Alterung, Kapazität, Temperatur (Batteriesensor am Bus) |
| Standheizung | Ein/Aus, Solltemperatur, Comfort/Intensiv, Rückmeldung, Fehlerklasse, Auslasstemperatur |
| Kühlbox | Stufe 0 bis 5, Kompressorstatus |
| Wasserpumpe | Freigabe; die Pumpe läuft nur bei offenem Hahn (wie beim Originaldisplay) |
| Ladegerät | Landstrom-Erkennung, Ladestrom, Weitergabe der Ladespannungsvorgabe des Batteriesensors |
| Frostwächter | löst die Heizung aus über Innentemperatur und/oder einen Kontakt (Öffner, drahtbruchsicher) |
| Meldungen | Störungsmeldung an Home Assistant, Summer mit unterscheidbaren Tönen, Nachtmodus |
| Bedienung | Weboberfläche, MQTT mit Home-Assistant-Discovery, Firmware-Update über WLAN |

Nicht enthalten: Licht (hängt im Nugget V362 nicht am Bus) und Solarregler (antwortet am getesteten Fahrzeug nicht auf dem Bus).

## Zwei Betriebsarten

**Mithören.** Solange ein anderer Master sendet (das Originaldisplay), hört der ESP nur zu und sendet kein Byte. Alle Werte stehen in Home Assistant, die Schalter sind gesperrt.

**Master.** Ist der Bus 8 Sekunden lang frei von fremden Frames, übernimmt der ESP die Rolle des Displays. Taucht später ein zweiter Master auf, zieht er sich innerhalb von etwa 2 Sekunden zurück. Zwei Master gleichzeitig gibt es damit nicht dauerhaft.

Der Master-Betrieb lässt sich in den Einstellungen ganz abschalten.

## Sicherheitskonzept

- Der Bus läuft in einer eigenen Task und hängt nicht an WLAN, MQTT oder der Weboberfläche.
- Jeder Frame wird auf Parität, Länge und Prüfsumme geprüft. Ungültiges wird verworfen.
- Jeder Wert hat ein Alter. Nach 3 Sekunden ohne gültigen Frame gilt er als unbekannt und erscheint in Home Assistant als `unknown`.
- Die Heizung bekommt nie eine veraltete Raumtemperatur. Fehlt der Fühler, wird „ungültig" gesendet.
- Der Start der Heizung wird über ihre Rückmeldung geprüft. Bleibt sie aus, gibt es einen Alarm und bis zu drei neue Startversuche.
- Der Frostwächter hat Vorrang vor der Handbedienung und eine Mindestlaufzeit. Ein offener Kontakt gilt als Frost, ein Drahtbruch also auch.

**Ein Frostschutz, der nur am ESP hängt, ist kein Frostschutz.** Empfohlen ist eine zweite, unabhängige Ebene (zum Beispiel ein 230-V-Frostwächter bei Landstrom) und eine Überwachung von außen, die Alarm gibt, wenn sich das Fahrzeug nicht mehr meldet.

## Hardware

- ESP32-DevKitC
- LIN-Transceiver mit TJA1020, zum Beispiel FST T151
- als Master zusätzlich: Pull-up 1 kΩ mit Diode (1N4148) von 12 V nach LIN
- optional: Frostthermostat (Öffner), Summer mit Transistor, Nachtschalter

Verdrahtung und Hinweise stehen in [docs/hardware.md](docs/hardware.md).

## Schnellstart

1. Arduino IDE, Board „ESP32 Dev Module", Partition „Minimal SPIFFS (1.9MB APP with OTA)", Bibliothek „PubSubClient".
2. `firmware/nugget_lin_v11/nugget_lin_v11.ino` kompilieren und flashen. Details in [firmware/README.md](firmware/README.md).
3. Ohne gespeichertes WLAN öffnet der ESP nach 60 Sekunden den Hotspot `NuggetLIN` (Passwort `nugget12`), WLAN-Daten unter `http://192.168.4.1/wifi` eintragen.
4. `http://nugget.local` öffnen, unter „Einstellungen" den MQTT-Broker eintragen.
5. Mit angeschlossenem Originaldisplay prüfen: Betriebsart „Mithören", Werte plausibel, Prüfsummenfehler bleibt bei 0.

## Dokumentation

- [docs/hardware.md](docs/hardware.md): Bauteile, Verdrahtung, Pull-up, Frostkontakt, Summer, Nachtschalter
- [docs/meldungen.md](docs/meldungen.md): alle Störungen und Töne, Nachtmodus
- [docs/protocol/README.md](docs/protocol/README.md): LIN-Protokoll mit Zeitplan, Frames und Signalen
- [docs/homeassistant.md](docs/homeassistant.md): Entitäten, MQTT-Themen, Hinweise für Automationen
- [docs/troubleshooting.md](docs/troubleshooting.md): Diagnose über die Bus-Zähler
- [firmware/README.md](firmware/README.md): Kompilieren, Flashen, Update
- [tools/nugget_lin_mitschnitt](tools/nugget_lin_mitschnitt): reine Mithör-Firmware zum Aufzeichnen des Busses
- [CHANGELOG.md](CHANGELOG.md)

## Getestet an

Ford Nugget V362, Baujahr 2023, Originaldisplay mit Firmware V020300, Eberspächer Airtronic. Andere Baujahre und Ausstattungen können abweichen. Ein Mitschnitt mit dem Werkzeug aus `tools/` zeigt in wenigen Minuten, ob der Bus zum beschriebenen Protokoll passt.

## Haftung

Privates Projekt ohne Bezug zu Ford, Westfalia, Eberspächer oder anderen Herstellern. Eingriffe in die Bordelektrik und in die Steuerung einer Kraftstoffheizung geschehen auf eigenes Risiko.