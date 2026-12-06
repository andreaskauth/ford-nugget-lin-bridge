# Changelog

Alle wichtigen Änderungen werden in dieser Datei dokumentiert.

Format basierend auf [Keep a Changelog](https://keepachangelog.com/de/1.0.0/),
Versionierung nach [Semantic Versioning](https://semver.org/lang/de/).

## v11.1.1 (06.12.2026)

- Landstrom bei Zündung: Sirene sofort und durchgehend, bis Zündung aus oder Kabel ab. Quittieren macht Ruhe, bis die Zündung einmal aus war.

## v11.1 (06.12.2026)

### Neu
- Störungsmeldung an Home Assistant (Sensor „Störung"), Knopf „Alarm quittieren", Schalter „Summer Nachtmodus"
- Summer an einem GPIO (aktiv oder passiv) mit eigenem Ton je Meldung, eigene Task für saubere Tonlängen
- Störungen: Landstrom bei Zündung, Heizung startet nicht, Heizung antwortet nicht, Frost ohne Steuerung, Batterie kritisch und niedrig, Sensorwerte fehlen, Bus gestört, Werte unplausibel
- Hinweistöne: Start (Düdit/Düdot), WLAN weg und wieder da, Heizung bestätigt, Grauwasser voll
- Nachtmodus über Schalter, Web oder HA: nachts nur die wichtigen Alarme
- Plausibilitätsprüfung (Messbereiche, Temperatursprünge)
- Weboberfläche: Karte „Meldungen", Töne vorspielen

### Geändert
- Die Heizungsüberwachung beobachtet auch, wenn das Display Master ist
- Die Heizung gilt als „folgt", sobald sie einen Zustand ungleich „aus" meldet (vorher nur 0x50). Liegt der Raum über dem Sollwert, gilt Stillstand als Regelpause.
- GPIO-Änderungen gelten erst nach einem Neustart

## v11.0.1 (06.12.2026)

Neubau des Buskerns auf Grundlage der Displayfirmware V020300 und zweier Mitschnitte am Fahrzeug.

### Neu
- Bus in eigener Task, unabhängig von WLAN, MQTT und Web
- Zeitplan wie das Originaldisplay (10-ms-Raster, Zyklus 344 ms)
- Prüfung jedes Frames (Parität, Länge, erweiterte Prüfsumme), Alter je Wert
- Mithör-Betrieb neben dem Originaldisplay, automatische Übernahme als Master und Rückzug bei fremdem Master
- Überwachung des eigenen Sendens (Echo-Vergleich)
- Frostwächter über Innentemperatur und/oder Kontakt-Eingang
- Start-Überwachung der Heizung mit Neustartversuchen
- Ladespannungsvorgabe an das Ladegerät (Frame 0x18)
- Neue Weboberfläche mit Busdiagnose, WLAN-Einrichtung ohne WiFiManager
- Neue Entitäten: Bus Betriebsart, Frostwächter, Standheizung Überwachung

### Geändert
- Sollwert der Heizung: `(T + 20) × 2` statt `(T + 16) × 2`. Bis v10.3 lag der gesendete Sollwert 4 K zu niedrig.
- Raumtemperatur geht ohne Offset an die Heizung. Die Einstellung „Heiz-Offset" entfällt.
- Pumpe: Der Schalter ist nur noch die Freigabe, gesendet wird das Pumpenbit nur bei offenem Hahn.
- Kühlbox-Stufe und Pumpenfreigabe überstehen einen Neustart.
- Unbekannte Werte werden als `null` gemeldet (Home Assistant: `unknown`) statt als −99 oder −1.
- Kein Neustart mehr bei WLAN-Ausfall.

### Entfernt
- Licht (Schalter, Helligkeit): im Nugget V362 nicht am Bus. Die Entitäten werden in Home Assistant gelöscht.
- Bus-Scanner, Frame-Log und NVS-Fehlerspeicher der alten Oberfläche
- Abhängigkeit von WiFiManager

### Bekannte Lücken
- Master-Betrieb am Fahrzeug noch nicht erprobt
- „Modus 1" (Heizen ohne Raumfühler) stammt aus dem Displaycode und wurde am Bus nie beobachtet
- Erkennung des Heizungstyps beim Einschalten (Diagnoseframes 0x3C/0x3D) ist nicht umgesetzt
- Bedeutung des kurzen Pulses auf 0x01 Byte 0 Bit 0 ist nur vermutet

## v10.x

Nicht veröffentlicht.

## [9.9] - 2026-06-15

### Hinzugefügt
- Dometic PerfectCharge SMP439A Ladegerät vollständig integriert
  - Frame 0x18: Ladespannung
  - Frame 0x19: Ladestrom + Status
  - 230V-Status: Verbunden/Nicht verbunden mit 30s Timeout
- MQTT Sensoren: `charger_status`, `charger_strom`, `charger_spannung`
- Ladegerät-Card in Web-UI
- Raumtemperatur-Offset für Heizung (-2°C) — Heizung springt früher an
- Solar 0x20: B5-B7 Rohdaten im Log für Protokoll-Analyse

### Geändert
- MAX_LOG_ENTRIES: 500 → 200 (RAM-Einsparung)
- SERIAL_LOG_LINES: 80 → 50 (RAM-Einsparung)
- heizSoll Startwert: 0 → 22°C (verhindert -16°C beim ersten Start)
- payload Buffer: 1000 → 1100 Bytes (für neue MQTT-Felder)

### Behoben
- `charger_status` fehlte im MQTT JSON Format-String
- Ladegerät 0x18 Spannung jetzt mit Plausibilitäts-Check (9-20V)
- Scheduler-Zyklen korrigiert (5/10 Zyklen Rhythmus)

## [9.7] - 2026-05

### Hinzugefügt
- Frame 0x21 (Wasserstand alternativ) im Scheduler

### Geändert
- Pumpen Auto-AUS entfernt — Pumpe bleibt an bis manuell AUS

## [9.6] - 2026-05

### Hinzugefügt
- Touch-Bit Logik für Westfalia Wasserstand-Sensor
  - B0=0x01 dauerhaft, alle 15s kurz AUS für 350ms

## [9.2] - 2026-04

### Hinzugefügt
- WiFiManager Integration
- Captive Portal für WLAN + MQTT Konfiguration
- Reset-Button in Web-UI

## [9.1] - 2026-03

### Hinzugefügt
- Hella IBS Batteriesensor vollständig dekodiert (0x22, 0x25, 0x26)
- Votronic Solar Frame 0x20 (teilweise)
- NVS Persistenz für Fehler/Unbekannte Frames
- Statistik-Tracking (Kompressor-Starts, Heizungs-Laufzeit)

## [9.0] - 2026-03

### Hinzugefügt
- Erste stabile Version
- Eberspächer Airtronic M3 D4R Steuerung
- Dometic Kühlbox Steuerung
- Wasserpumpe und Licht steuerbar
- Web-UI mit Live-Status
- OTA Updates
- MQTT Auto-Discovery
- LIN-Bus Scanner
