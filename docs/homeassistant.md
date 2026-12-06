# Home Assistant

Die Firmware meldet sich per MQTT-Discovery als Gerät „Ford Nugget LIN-Bus". Discovery-Präfix ist `homeassistant`, die Geräte-ID `nugget`.

## Themen

| Thema | Inhalt |
|---|---|
| `homeassistant/nugget/state` | alle Messwerte als JSON, alle 5 s |
| `homeassistant/nugget/status` | `online` / `offline` (Last Will) |
| `homeassistant/nugget/<name>/state` | Zustand der Schalter und Stellwerte |
| `homeassistant/nugget/<name>/set` | Befehle |

`<name>`: `heizung`, `kuehlbox`, `pumpe`, `summer_nacht` (jeweils `ON`/`OFF`), `heiz_soll` (15 bis 28), `kuehl_stufe` (1 bis 5), `heiz_modus` (`COMFORT`/`INTENSIV`), `alarm_quittieren` (`PRESS`).

Befehle wirken nur, wenn der ESP Master ist. Im Mithör-Betrieb zeigen die Schalter, was das Display gerade sendet.

## Entitäten

| Schlüssel | Name | Einheit |
|---|---|---|
| `t_innen`, `t_aussen`, `t_kuehlbox` | Innen-, Außen-, Kühlboxtemperatur | °C |
| `t_auslass` | Standheizung Auslass | °C |
| `wasser_frisch`, `wasser_grau` | Füllstände in Schritten von 25 | % |
| `wasser_hahn` | `OFFEN` / `ZU` | |
| `zuendung`, `motor` | `AN` / `AUS` | |
| `heiz_status` | `AUS`, `AN`, `NACHLAUF`, `UMLUFT`, `unbekannt` | |
| `heiz_fehler` | `--`, Fehlerklasse oder `Keine Antwort` | |
| `heiz_ueberwachung` | `--`, `wartet auf Rückmeldung`, `bestätigt`, `ALARM: …` | |
| `frost_status` | `AUS`, `BEREIT`, `FROST: …`, `ALARM: …` | |
| `bus_modus` | `Master`, `Mithören`, `Bus still` | |
| `stoerung` | `--` oder die laufenden Störungen, durch `; ` getrennt, siehe [meldungen.md](meldungen.md) | |
| `kuehl_komp`, `kuehl_stufe` | Kompressor, Stufe | |
| `batt_volt`, `batt_amp`, `batt_soc`, `batt_soh`, `batt_temp` | Batteriesensor | V, A, %, %, °C |
| `batt_cap`, `batt_maxcap`, `batt_cfgcap`, `batt_cal` | Kapazitäten, Kalibrierung | Ah |
| `charger_status`, `charger_strom`, `charger_spannung` | Ladegerät, nur mit Landstrom | A, V |
| `solar_*` | vorhanden, aber ohne Werte | |
| `sys_heap`, `sys_rssi`, `sys_uptime` | Diagnose | |

## Unbekannte Werte

Kommt ein Wert länger als 3 Sekunden nicht gültig vom Bus, steht er im JSON als `null` und in Home Assistant als `unknown`. Bis v10.3 blieb der letzte Wert stehen oder es kam −99.

Automationen müssen damit umgehen. Dieses Muster ist gefährlich:

```yaml
# FALSCH: ein ausgefallener Fühler zählt als 100 °C, die Heizung bleibt aus
{{ states('sensor.ford_nugget_lin_bus_innentemperatur') | float(default=100) < 4 }}
```

Besser den Ausfall ausdrücklich behandeln:

```yaml
{% set t = states('sensor.ford_nugget_lin_bus_innentemperatur') %}
{{ t in ['unknown', 'unavailable'] or t | float(100) < 4 }}
```

Dazu kommen der Schalter „Summer Nachtmodus" und der Knopf „Alarm quittieren".

## Empfohlene Alarme

- „Störung" ist nicht `--` (fasst die Störungen des ESP zusammen)
- `frost_status` beginnt mit `FROST` (Frostwächter heizt)
- das Gerät ist `unavailable`

```yaml
trigger:
  - platform: state
    entity_id: sensor.ford_nugget_lin_bus_storung
condition:
  - condition: template
    value_template: "{{ trigger.to_state.state not in ['--', 'unknown', 'unavailable'] }}"
action:
  - service: notify.mobile_app_handy
    data:
      title: "Nugget: Störung"
      message: "{{ trigger.to_state.state }}"
```

Die Entitäts-ID kann abweichen (aus ö wird o). Unter Einstellungen → Geräte → Ford Nugget LIN-Bus nachsehen.

Benachrichtigungen über mehr als einen Weg schicken. Ein Alarm, der nur per E-Mail kommt, wird nachts nicht gelesen.

## Überwachung von außen

Der ESP kann nicht melden, dass er selbst oder das WLAN im Fahrzeug ausgefallen ist. Dafür braucht es eine zweite Instanz, die das Ausbleiben eines regelmäßigen Lebenszeichens bemerkt, zum Beispiel ein Webhook an Home Assistant zu Hause mit einer Automation, die nach 15 Minuten Stille alarmiert.
