# Ford Nugget (V362) – LIN-Protokoll der Westfalia-Zentralelektronik

Stand: 06.12.2026 (ergänzt um den Mitschnitt am Fahrzeug, Abschnitt 7). Quelle: statische Analyse von `Westfalia_V020300.img`
(dataschalt engineering, Plattform „Hobby Displaypanel", Kennung `DOM1V020300`,
Renesas V850E2, unverschlüsselt). Gelesen wurden nur die LIN-Teile.
Adressen in Klammern sind Codeadressen im Image (Dateioffset − 0x200).

Sicherheit der Angaben:
- **A** = direkt aus dem Code gelesen
- **B** = aus dem Code abgeleitet, plausibel, nicht am Fahrzeug bestätigt
- **C** = Vermutung, muss per Mitschnitt geprüft werden

## 1. Grundlagen

- 19200 Baud, das Display ist LIN-Master. Der Master stellt den Pull-up (1 kΩ + Diode gegen 12 V).
- PID-Tabelle liegt vollständig im Image (0x13AAC), Standard-LIN-Parität. **A**
- Jeder Frame wird beim Start registriert mit ID, Richtung, Länge und Kennung (0x29D7C ff.). **A**
- IDs über 0x3F (0x62, 0x65, 0x66, 0x7C, 0x7D, 0xA2 …) sind dieselben Frames auf weiteren LIN-Kanälen des Displays (zweiter/dritter Batteriesensor). Im Nugget unbenutzt. **B**

## 2. Frame-Tabelle (Kanal 1)

| ID | Richtung | Länge | Kennung | Inhalt | Sich. |
|---|---|---|---|---|---|
| 0x01 | Master sendet | 8 | 2 | Befehle an IO-Box (Pumpe, Kühlbox, weitere Bits) | A |
| 0x02 | IO-Box antwortet | 8 | 2 | Temperaturen, Wasserstände, Statusbits | A |
| 0x03 | Master sendet | 8 | 2 | unbekannt (im Heizungs-/Diagnoseablauf benutzt) | A |
| 0x04 | IO-Box antwortet | 3 | 2 | Fahrzeug-/Kühlbox-Status | A |
| 0x05 | Master sendet | 8 | 2 | Licht (Zustand, Helligkeit, Farbe) | A |
| 0x3B | Dimmer antwortet | 8 | 2 | Licht-Rückmeldung | A |
| 0x07 | Master sendet | 1 | 2 | unbekannt | A |
| 0x06 | antwortet | 1 | 2 | unbekannt | A |
| 0x08 | Master sendet | 8 | 2 | unbekannt (6 Bytes werden gesetzt, 0x40596 ff.) | A |
| 0x17 | antwortet | 8 | 2 | Klimaanlage (Truma/Dometic) | A |
| 0x1A | Master sendet | 7 | 10 | Befehl Klimaanlage | A |
| 0x1B | antwortet | 7 | 10 | Status Klimaanlage | A |
| 0x20 | antwortet | 5 | 2 | Solarregler („PV") | A |
| 0x18 | Master sendet | 4 | 2 | Vorgabe an Ladegerät | A |
| 0x19 | Ladegerät antwortet | 2 | 10 | Ladestrom, Status | A |
| 0x22 | Batteriesensor | 7 | 2 | Strom, Spannung, Temperatur, Flags | A |
| 0x25 | Batteriesensor | 6 | 2 | SOC, SOH, Spannungsfall, Ladespannung, Ri | A |
| 0x26 | Batteriesensor | 6 | 2 | Kapazitäten, Rekalibriert | A |
| 0x37 | Master sendet | 8 | 2 | Befehl Wasserheizung (Hydronic) | A |
| 0x38 | antwortet | 8 | 2 | Status Wasserheizung | A |
| 0x39 | Master sendet | 8 | 2 | Befehl Luftheizung (Airtronic) | A |
| 0x3A | Airtronic antwortet | 8 | 2 | Status Luftheizung | A |
| 0x0B | Master sendet | 8 | 6 | unbekannt | A |
| 0x0C | antwortet | 8 | 6 | unbekannt | A |
| 0x3C | Master sendet | 8 | 2 | LIN-Diagnose Anfrage | A |
| 0x3D | antwortet | 8 | 2 | LIN-Diagnose Antwort | A |

0x21 kommt im Display nicht vor. 0x38 ist ein echter Frame, kein Artefakt.

**Kennung** (Wert 2, 6 oder 10): Bedeutung nicht aufgelöst. Die frühere Vermutung
„Bit 3 = klassische Prüfsumme" ist durch den Mitschnitt widerlegt: Alle am Fahrzeug
gesehenen Frames nutzen die erweiterte Prüfsumme, auch 0x19 (Abschnitt 7).

## 3. Signale

### 0x02 – IO-Box (0x40A68 ff., 0x40BD0 ff.) **A**
- B0…B3: vier Temperaturen, jeweils **T = 60 − Byte/2 °C**. Byte = 0 bedeutet „Fühler ungültig" (das Display meldet dann „Sensor defekt").
  - B0 = Kabine (innen), B1 = außen (so in v10.3 belegt, **B**)
  - B2, B3 = weitere Kanäle (Boden/Bad/extern bei anderen Fahrzeugen). Im Nugget am 05.12. beide 0x86.
- B4: Kühlbox, **T = 25 − Byte °C**
- B5: Low-Nibble und High-Nibble = zwei Füllstände (v10.3: Low = Frisch, High = Grau, je 0…4)
- B6: Bits 1, 3, 5, 6 werden ausgewertet (Bedeutung offen)
- B7: Bit 0 wird ausgewertet (v10.3: Wasserhahn)

### 0x04 – Status (0x40B5E ff., 0x40C58 ff.) **A**
- B0: Bits 0, 4, 5 werden ausgewertet. v10.3 nutzt Bit 0 = Zündung und Bit 2 = Motor (**B**, aus Mitschnitten)
- B1: Bits 3, 4, 5, 6 werden ausgewertet. v10.3: Wert 0x02 = Kompressor läuft (**B**)
- B2: Bits 0, 1 werden ausgewertet
- Das frühere „B3: 0x3B Normal / 0x36 MotorL" ist kein Datenbyte, sondern die Prüfsumme
  (0x3B bei Daten 00 00 00, 0x36 bei B0 = 0x05). **A** (nachgerechnet)

### 0x01 – Befehle an IO-Box (0x40ADE ff., 0x40CD4 ff.) **A**
- B0: Bits 0, 1, 3, 4, 5, 6, 7 haben eigene Setzfunktionen. v10.3: Bit 1 = Pumpe, Bit 0 = „Touch" (**B**)
- B1: v10.3: High-Nibble = Kühlbox-Stufe (**B**)
- B2: Bit 3 hat eine Setzfunktion
- Unbekannte Bits nie setzen.
- Das Display sendet 0x01 nur, solange die IO-Box auf 0x02 antwortet (0x1C7FE ff.). **A**

### 0x05 / 0x3B – Licht (0x415B4 ff.) **A**
- B0 Bit 0 = an, Bit 7 = „gerade bedient" (wird nach 1000 ms wieder gelöscht)
- B1 Low-Nibble = Helligkeit (0…10), High-Nibble = Farbe
- Das Display übernimmt den Zustand aus 0x3B, wenn dort Bit 7 gesetzt ist (Dimmer bedient).

### 0x39 – Befehl Airtronic (0x41300 ff.) **A**
| Byte | Inhalt |
|---|---|
| B0 | 0xFF fest |
| B1 | Low-Nibble = Modus: 0 aus, **1 heizen ohne Raumtemperatur**, **2 heizen mit Raumtemperatur**, 8 lüften |
| B2 | Sollwert: **Roh = (T + 20) × 2**, T in ganzen °C. Startwert 0x50 = 20 °C. Bedienbereich 8…38 °C |
| B3, B4 | Raumtemperatur, 16 Bit: **Roh = T × 10 + 500**, begrenzt auf −50…150 °C. **0xFFFE = ungültig** |
| B5, B6 | 0 |
| B7 | Bit 7 = Intensiv |

- Ist die Raumtemperatur ungültig, sendet das Display 0xFFFE und Modus 1 (0x41310). **A**
- Die Heizung regelt also auf die vom Master gemeldete Raumtemperatur. **B**
- **Abweichung v10.3:** Sollwert wird mit (T + 16) × 2 kodiert, also 4 K zu niedrig. Der „Heiz-Offset" (2 K) kompensiert das nur teilweise. Vor Übernahme per Mitschnitt prüfen: Display auf 20 °C → B2 muss 0x50 sein. **B**

### 0x3A – Status Airtronic (0x411EE ff.) **A**
- Das Display wertet nur **B1** aus: Wert > 1 = Fehler, B1 = Fehlerklasse (Texte: Spannung, Kraftstoff, Wärmekreislauf, Defekt, Temperatur).
- Übrige Bytes werden gespeichert, aber nicht benutzt. Bedeutung laut v10.3 (**B**):
  B2 − 40 = Auslass °C, B3 − 40 = zweite Temperatur, B4 = Sollwert-Echo, B6 = Zustand (0x00 aus, 0x20 lüften, 0x40 Nachlauf, 0x50 heizt).

### Heizungs-Erkennung über 0x3C/0x3D (0x1D72C ff.) **A**
Das Display fragt beim Start per „Read by Identifier" (SID 0xB2, NAD 0x7F) nacheinander vier Varianten ab:
1. `7F 06 B2 00 17 46 01 13`
2. `7F 06 B2 00 17 46 10 13`
3. `7F 06 B2 00 17 46 20 16`
4. `7F 06 B2 00 65 18 01 00`

Aus Variante und Byte 7 der Antwort entsteht ein Heizungstyp 1…17. **0x39 wird nur für Typ 16 gesendet** (Variante 4, Antwortbyte 0). Antwortet 0x3A länger nicht, gilt die Heizung als „nicht erreichbar" und 0x39 wird abgeschaltet.
v10.3 lässt diese Erkennung weg und sendet 0x39 direkt. Das hat am Fahrzeug funktioniert. **B**

### 0x18 – Vorgabe an Ladegerät (0x45514 ff., 0x46B20 ff.) **A** (Code + Mitschnitt)
- B0: „Opt. Charge Voltage" des Batteriesensors, unverändert aus 0x25 B3 übernommen.
  Kodierung laut Code: Roh = U × 20 − 100 (U in V, begrenzt 9,0…14,4 V). Im Mitschnitt 0xB8 = 14,2 V.
- B1, B2: gemessene Batteriespannung in mV, unverändert aus 0x22 B3/B4 (im Mitschnitt 13310).
- B3: 0
- Das Display sendet 0x18 nur, solange das Ladegerät auf 0x19 antwortet.
- v10.3 fragt den Frame nur ab, das Ladegerät bekommt dann keine Vorgabe.

### 0x19 – Ladegerät (0x45442 ff.) **A**
- B0: Ladestrom (v10.3: Wert / 2 = A, **B**)
- B1 **Bit 3**: Ladegerät aktiv / Landstrom. Das Display entprellt 3 s.

### 0x22 / 0x25 / 0x26 – Batteriesensor (0x29728 ff.) **A** (Position), Skalierung laut v10.3 **B**
| Frame | Byte | Signal |
|---|---|---|
| 0x22 | 0–2 | Strom (mA, v10.3: Roh − 2 000 000) |
| 0x22 | 3–4 | Spannung (mV) |
| 0x22 | 5 | Temperatur (v10.3: Roh/2 − 40) |
| 0x22 | 6 Bit 1 | Messbereich automatisch |
| 0x22 | 6 Bit 7 | Sensorfehler |
| 0x25 | 0 | SOC |
| 0x25 | 1 | SOH |
| 0x25 | 2 | geschätzter Spannungsfall (mV) |
| 0x25 | 3 | optimale Ladespannung (mV, skaliert) |
| 0x25 | 4 | mittlerer Innenwiderstand (mΩ) |
| 0x26 | 0–1 | verfügbare Kapazität (Ah) |
| 0x26 | 2–3 | entnehmbare Ah |
| 0x26 | 4 | Nennkapazität (Ah) |
| 0x26 | 5 Bit 0 | rekalibriert |

Das Display konfiguriert den Sensor zusätzlich über 0x3C/0x3D (NAD 1, Dienste 0xB2 und 0xB5, 0x39B9A ff.), z. B. die Nennkapazität. **B**

### 0x20 – Solarregler
Länge 5. Dekodierung im Image nicht gefunden. Die Annahme aus v10.3 ist falsch (165 A bei 0 V). **offen**

## 4. Überwachung im Display **A**

- Jeder Teilnehmer hat eine eigene Zustandsmaschine mit Altersüberwachung seines Antwort-Frames (gemeinsame Zeitgrenze, eine Konfigurationsvariable).
- Bei Überschreitung: Meldung „… NICHT ERREICHBAR" und Abschalten des zugehörigen Sende-Frames.
- Meldetexte im Image: IO-Box, Kühlschrank, PV, Hydronic, Airtronic, Batteriesensor, Klimagerät; dazu Sensor-Defekte, „Außentemperatur unter 3 °C", „Batteriespannung niedrig".
- Eine Frostschutz-Automatik wurde nicht gefunden (nicht vollständig durchsucht).

## 5. Abweichungen von v10.3

| Punkt | Display | v10.3 |
|---|---|---|
| Länge 0x22 | 7 | 8 |
| Länge 0x25, 0x26 | 6 | 7 |
| Länge 0x20 | 5 | 8 |
| Länge 0x1B | 7 | 8 |
| 0x18 | Master sendet | nur Abfrage |
| Sollwert 0x39 | (T + 20) × 2 | (T + 16) × 2 |
| Raumtemperatur ungültig | 0xFFFE + Modus 1 | letzter Wert, ohne Altersgrenze |
| Prüfsummenfehler | vermutlich verworfen (Meldung `!err:chksum` im Image, Treiber nicht gelesen) | Frame wird trotzdem übernommen |
| Landstrom | 0x19 B1 Bit 3 | „0x19 antwortet" |
| 0x38 | Status Hydronic | „Artefakt" |
| 0x3C/0x3D | LIN-Diagnose des Masters | „Danhag intern" |
| 0x21 | nicht vorhanden | wird abgefragt |

## 6. Noch offen

1. Pumpe: geklärt, siehe Abschnitt 8.
2. 0x01 B0 Bit 0: kurzer Puls, den die IO-Box mit 0x02 B6 Bit 6 quittiert. Bedeutung nur vermutet (Füllstandsmessung).
3. Einschaltvorgang des Displays (Heizungs-Erkennung über 0x3C/0x3D) wurde nicht mitgeschnitten.
4. 0x20 Solar: Das Display fragt ab, niemand antwortet. Der Solarregler hängt offenbar nicht an diesem Bus.
5. 0x04 B0 Bit 2 (Motor) und die Füllstände in 0x02 B5 waren im Mitschnitt nicht aktiv.
6. 0x3A B2/B3/B7: Bedeutung unbestätigt.

## 7. Mitschnitt am Fahrzeug, 06.12.2026

Originaldisplay als Master, ESP32 nur als Mithörer. 258 s, 13 530 Frames, 100 819 Bytes,
0 UART-Fehler, 0 Paritätsfehler, 0 Prüfsummenfehler (außer 2 Frames beim Abziehen des Landstroms).

### Zeitplan **A**
Raster 10 ms, Zyklus 344 ms. Zeitfenster ohne aktiven Sende-Frame bleiben still.

| Zeit ms | Frame | | Zeit ms | Frame |
|---|---|---|---|---|
| 0 | 0x01 senden | | 160 | 0x01 senden |
| 10 | 0x02 | | 170 | 0x02 |
| 20 | 0x04 | | 180 | 0x20 |
| 30 | 0x3B | | 190 | 0x22 |
| 40 | 0x06 | | 200 | 0x25 |
| 50 | 0x17 | | 210 | 0x26 |
| (60) | 0x18 senden, nur mit Landstrom, Zyklus dann 354 ms | | 220 | 0x38 |
| 60 | 0x19 | | 230 | 0x39 senden |
| 110 | 0x1B | | 240 | 0x3A |
| | | | 250 | 0x0C |

- 0x01 und 0x02 laufen zweimal je Zyklus (alle 172 ms), alles andere einmal.
- 0x39 wird immer gesendet, auch bei ausgeschalteter Heizung (dann Modus 0).
- Nicht gesendet wurden: 0x03, 0x05, 0x07, 0x08, 0x0B, 0x1A, 0x37, 0x3C, 0x3D.
- Abgefragt, aber ohne Antwort: 0x3B, 0x06, 0x17, 0x1B, 0x20, 0x38, 0x0C (im Nugget nicht vorhanden).
- Antwort der Teilnehmer beginnt etwa 0,1 ms nach dem Kopf (0x19: etwa 0,4 ms).

### Prüfsumme **A**
Alle Frames mit Daten nutzen die **erweiterte** Prüfsumme (über PID und Daten):
0x01, 0x02, 0x04, 0x18, 0x19, 0x22, 0x25, 0x26, 0x39, 0x3A.

### Bestätigte Signale **A**
- **0x39 Sollwert:** 20 °C → B2 = 0x50, 22 °C → 0x54. Also Roh = (T + 20) × 2. Die v10.3 liegt 4 K zu niedrig.
- **0x39 Raumtemperatur:** exakt der Wert aus 0x02 B0, ohne Offset (0x02 B0 = 0x5F → 12,5 °C → B3/B4 = 0x0271).
- **0x39 B1:** 0x00 aus, 0x02 heizen. **B7:** dauerhaft 0x80 (Intensiv war am Display eingestellt).
- **0x3A B4:** Echo des Sollwerts. **B6:** 0x00 aus, 0x50 etwa 0,4 s nach dem Einschaltbefehl. **B0:** 0x9A, **B1:** 0x00 (kein Fehler).
- **0x01 B1 High-Nibble:** Kühlbox-Stufe 0…5. **0x04 B1 = 0x02:** Kompressor läuft, etwa 0,4 s später.
- **0x04 B0 Bit 0:** Zündung.
- **0x19:** antwortet nur mit Landstrom. B1 = 0x09 mit Landstrom, 0x01 kurz nach dem Abziehen (Bit 3 = Landstrom), danach keine Antwort mehr. B0 = Ladestrom.
- **0x01 B2 Bit 2:** wird vom Display gesetzt, etwa 3 s nachdem das Ladegerät antwortet, und etwa 2 s nach dessen Wegfall gelöscht.
- **0x01 B0 Bit 0:** Puls über 2 bis 3 Frames; die IO-Box setzt darauf für einen Zyklus 0x02 B6 Bit 6.
- **0x02:** B0 = innen (12,5 → 11,5 °C), B1 = außen (0 °C), B2 = B3 = 0xD7 (nicht belegt), B4 = 0x0A/0x0B, B5 = 0x00 (Tanks leer).
- **Batteriesensor:** 0x22 Strom −1,0 A, 13,31 V, 13,5 °C, B6 = 0x7C. 0x25 = C3 C4 FF B8 3A 01 (SOC 97,5 %, SOH 98 %). 0x26 = 5B 0A 19 0A 87 FF.

### Folgerung für den ESP32
Der Empfang über das FST-Modul ist einwandfrei. Die beschädigten Frames vom 05.12. entstanden
also, während der ESP32 selbst Master war: auf der Sendeseite (Flankenmodus des Transceivers,
fehlender Master-Pull-up) oder durch den eigenen Zeitplan (Empfangspuffer wird vor jedem Senden geleert).

## 8. Zweiter Mitschnitt, 06.12.2026 18:06 (Pumpe)

41 s, 2 146 Frames, keine Fehler.

- Der Pumpenschalter am Display ist nur eine interne Freigabe und erscheint nicht auf dem Bus.
- **0x02 B7 Bit 0 = Wasserhahn offen** (Kontakt an der IO-Box). **A**
- Das Display setzt etwa 150 ms danach **0x01 B0 Bit 1 = Pumpe ein** und nimmt es etwa 170 ms nach „Hahn zu" zurück. **A**
- Der Puls auf 0x01 B0 Bit 0 (2 bis 3 Frames, Quittung 0x02 B6 Bit 6) trat unabhängig davon bei 9,1 s, 20,6 s und 35,9 s auf. Bedeutung weiter nur vermutet.
- Temperaturformel bestätigt: T = (120 − Roh) / 2. 0x02 B0 = 0x67/0x68 entspricht 8,5/8,0 °C, das Display sendet dazu 0x39 B3/B4 = 0x0249/0x0244.

## 9. Firmware v11.0

Setzt die Abschnitte 7 und 8 um. Geprüft in einer Simulation (Teilnehmer, Display als zweiter Master, Ausfälle)
und mit beiden Mitschnitten als Eingang: 13 531 bzw. 2 146 Köpfe erkannt, dieselben zwei Prüfsummenfehler
bei 0x19 wie in der ursprünglichen Auswertung, sonst keine. Auf dem ESP32 noch nicht gelaufen.
