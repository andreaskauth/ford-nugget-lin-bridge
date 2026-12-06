# Meldungen und Töne

Ab v11.1. Störungen erscheinen in Home Assistant im Sensor „Störung" (`stoerung`) und auf der Weboberfläche unter „Meldungen". Mit Summer gibt es zusätzlich Töne.

## Störungen

| Störung | Bedingung | Ton | Nachts | Wiederholung |
|---|---|---|---|---|
| Landstrom bei Zündung | Ladegerät antwortet (nur mit Landstrom) und Zündung an | Sirene | ja | sofort und durchgehend, bis Zündung aus oder Kabel ab |
| Heizung startet nicht | Heizung soll laufen, meldet aber 4 min lang nicht „an" | 3× Dütot | ja | alle 5 min |
| Frost, Heizung nicht steuerbar | Frostwächter ausgelöst, ESP ist nicht Master und das Display heizt nicht, 1 min | 2× Dütot | ja | alle 15 min |
| Batterie kritisch | unter 11,3 V für 1 min, ohne Landstrom | 3× langer Dot | ja | alle 30 min |
| Heizung antwortet nicht | keine Antwort der Heizung für 30 s, obwohl andere Teilnehmer antworten | Dütot | ja | alle 30 min |
| Batterie niedrig | unter 11,8 V für 2 min oder Ladezustand unter 30 %, ohne Landstrom | Dot-dot | nein | alle 60 min |
| Sensorwerte fehlen | Innenraum- oder Batteriewerte fehlen 10 s lang | Dit | nein | alle 15 min |
| Bus gestört | mindestens 3 Busfehler in 10 s oder ein Rückfall aus dem Master-Betrieb | Dit | nein | alle 15 min |
| Werte unplausibel | Wert außerhalb des Messbereichs oder Temperatursprung über 3 K in 0,5 s | Dit | nein | alle 15 min |

Eine Störung erlischt, wenn die Bedingung eine Weile nicht mehr zutrifft (5 s bis 60 s, je nach Art).

„Heizung startet nicht" wird auch erkannt, wenn das Originaldisplay Master ist. Neustartversuche macht der ESP nur als Master. Liegt die Innentemperatur schon über dem Sollwert, gilt ein Stillstand als Regelpause und nicht als Störung.

## Hinweise ohne Störung

| Anlass | Ton | Nachts |
|---|---|---|
| Start, WLAN und MQTT verbunden | Düdit | nein |
| Start, nach 30 s noch ohne WLAN oder MQTT | Düdot | nein |
| WLAN länger als 2 min weg | Düdot | nein |
| WLAN wieder da (nach dieser Meldung) | Düdit | nein |
| Heizung hat den Start bestätigt (nur als Master) | Dit-dit | nein |
| Grauwasser voll | Dot | nein |

## Quittieren

„Quittieren" auf der Weboberfläche oder der Knopf „Alarm quittieren" in Home Assistant beendet die Wiederholungen aller laufenden Störungen. Die Störung bleibt angezeigt, bis sie erlischt. Tritt sie danach erneut auf, meldet sie sich wieder.

Ausnahme Landstrom bei Zündung: Die Sirene verstummt sofort, und die Quittung gilt, bis die Zündung einmal aus war. Kabel ab und wieder an bei laufender Zündung löst sie nicht erneut aus.

Das Einschalten des Nachtmodus quittiert ebenfalls alle laufenden Störungen.

## Nachtmodus

Im Nachtmodus sind nur Störungen mit „Nachts: ja" hörbar. Hinweise und der Starton entfallen. Die Anzeige in Home Assistant läuft unverändert weiter.

Quellen: Schalter am GPIO, Weboberfläche, Home Assistant (Schalter „Summer Nachtmodus"). Die Einstellung über Web und HA bleibt über einen Neustart erhalten.

## Grenzen

- **Landstrom bei Zündung:** Der Landstrom wird daran erkannt, dass das Ladegerät antwortet. Ob es das bei eingeschalteter Zündung weiter tut, ist nicht geprüft. Vor dem ersten Einsatz testen: Landstrom stecken, Zündung an, die Sirene muss nach etwa 3 s kommen. Wer bei Landstrom mit Zündung Radio hört, quittiert einmal; Ruhe ist dann bis zum nächsten Zündungswechsel.
- **Heizung startet nicht:** „an" heißt, die Heizung meldet einen Zustand ungleich „aus". Ob sie wirklich brennt, zeigt das nicht.
- **Batterieschwellen** sind auf eine Blei-/AGM-Batterie ausgelegt.
