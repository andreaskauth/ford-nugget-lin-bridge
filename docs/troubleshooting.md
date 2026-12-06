# Fehlersuche

Die Karte „Bus" auf der Weboberfläche und die Tabelle „Frames (Diagnose)" reichen für fast alle Fälle.

## Die Zähler

| Zähler | Bedeutung | Ursache, wenn er steigt |
|---|---|---|
| Köpfe | erkannte Frame-Köpfe | steigt immer; steht er, ist der Bus still |
| Prüfsummenfehler | Antwort beschädigt oder zu kurz | schlechte Flanken, Masseproblem, zwei Master |
| Echo fehlt | der ESP hört sein eigenes Senden nicht | Transceiver schläft, TX-Leitung, 12 V am Modul fehlen |
| Sendefehler | gesendete und zurückgelesene Daten unterscheiden sich | fehlender Pull-up, Kollision mit zweitem Master |
| Rückfälle | Wechsel von Master zurück ins Mithören | vier Störungen in zwei Sekunden |
| Master-Starts | Übernahmen der Master-Rolle | |

Einzelne Prüfsummenfehler beim Ein- und Ausstecken des Landstroms sind normal.

## Störungen und Töne

Was welcher Ton bedeutet und wann er kommt, steht in [meldungen.md](meldungen.md). Unter Einstellungen → „Töne vorspielen" lässt sich jeder Ton anhören.

## Betriebsart

| Anzeige | Bedeutung |
|---|---|
| Mithören | ein anderer Master sendet, der ESP ist passiv |
| Master | der ESP steuert den Bus |
| Bus still | kein fremder Master zu sehen und der ESP sendet (noch) nicht |

„Bus still" in den ersten 8 Sekunden nach dem Start ist normal. Bleibt es dabei, ist der Master-Betrieb in den Einstellungen abgeschaltet.

## Typische Bilder

**Display dran, Werte fehlen, Köpfe steigen nicht.** RX-Leitung (GPIO16), Masse oder 12 V am Transceiver prüfen. Am abgesteckten LIN-Kabel müssen knapp 12 V gegen Masse liegen.

**Master, „Echo fehlt" steigt, Betriebsart pendelt.** Der ESP sendet, hört sich aber nicht. GPIO17, GPIO4 (SLP) und die 12 V am Modul prüfen.

**Master, „Sendefehler" oder „Prüfsummenfehler" steigen, vor allem bei Kälte.** Master-Pull-up fehlt oder ist zu hochohmig, siehe [hardware.md](hardware.md).

**Master, ständige Rückfälle.** Ein zweiter Master ist am Bus, zum Beispiel ein nachgerüstetes Steuermodul. Entfernen oder den ESP auf „nur mithören" stellen.

**Heizung: „ALARM: Heizung antwortet nicht".** Frame 3A fehlt in der Diagnosetabelle. Verkabelung und Sicherung der Heizung prüfen.

**Heizung: „ALARM: kein Start".** Die Heizung antwortet, meldet aber nach 60 s kein „heizt". Fehlerklasse unter „Fehler" ablesen. Blauweißer Rauch über längere Zeit spricht für eine verkokte Brennkammer und gehört in den Service.

**Füllstände ändern sich nicht.** Das Display stößt die Messung vermutlich mit einem kurzen Puls an (0x01 Byte 0 Bit 0). Die Firmware bildet ihn alle 30 s nach; ob das genügt, ist am Fahrzeug noch nicht bestätigt.

## Den Bus aufzeichnen

Passt etwas nicht zur Dokumentation, hilft ein Mitschnitt mit der Firmware aus `tools/nugget_lin_mitschnitt`. Sie sendet nie, zeichnet jedes Byte mit Zeitstempel auf und liefert zwei CSV-Dateien zum Herunterladen. Diese Dateien bitte an ein Issue anhängen.
