# Mitschnitt-Firmware

Reine Mithör-Firmware für dieselbe Hardware. Der UART wird ohne Sendepin gestartet, es gibt keinen Sendecode. Sie zeichnet jedes Byte auf dem Bus mit Zeitstempel auf.

- Flashen wie die Hauptfirmware, auch per `http://nugget.local/update`
- `http://nugget.local`: Live-Tabelle je Frame, Marker-Tasten, Download als CSV (Frames und Rohbytes)
- kein MQTT; die Entitäten in Home Assistant sind währenddessen nicht verfügbar

Vorgehen: Originaldisplay angeschlossen lassen, eine Funktion nach der anderen bedienen und jeweils vorher einen Marker setzen. Danach beide CSV-Dateien herunterladen und die Hauptfirmware wieder einspielen.
