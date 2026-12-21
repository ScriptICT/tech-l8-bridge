# TECH L-8 Bridge

Lokale koppeling tussen de **TECH L-8** vloerverwarmingsregelaar en **Home Assistant**, via de RS-poort (RJ12).
Geen cloud, geen eModul, geen dure TECH WiFi-module.

> Hobbyproject. Niet gelieerd aan of goedgekeurd door TECH Sterowniki. Gebruik op eigen risico.

## Wat het doet
- Per zone (tot 8): temperatuur, ingestelde temperatuur, verwarmingsstatus, luchtvochtigheid, batterij en bereik van de draadloze thermostaat.
- **Setpoint aanpassen** vanuit Home Assistant of de ingebouwde webpagina.
- Installateursinstellingen aanpassen.
- Gevoed door de L-8 zelf (geen adapter nodig).
- Automatische firmware-updates via Home Assistant.

## ⚠️ Eerst lezen: de kabel
Gebruik **alleen de meegeleverde kabel** (1:1, pin 1 ↔ pin 1) en steek hem in de **RS-poort** van de L-8.
Een gewone telefoonkabel is gekruist: die kan de uitgang van je L-8 beschadigen. Elke meegeleverde kabel is getest en gelabeld.

## Installatie
1. Steek de kabel in de bridge en in de RS-poort van de L-8. De LED gaat branden.
2. Pak je telefoon of laptop en verbind met wifi-netwerk **"TECH L-8 Bridge xxxxxx"**. De instelpagina opent vanzelf (anders: `192.168.4.1`).
3. Kies je wifi-netwerk, vul het wachtwoord in en bevestig.
4. In Home Assistant verschijnt **TECH L-8 Bridge** onder *Instellingen → Apparaten en diensten* (ESPHome). Klik op *Toevoegen*.
5. Controleer dat **"Verbonden met L-8"** aan staat. Binnen ± 2 minuten verschijnen de zones.

Alternatieven voor stap 2–3: USB-C aan een computer en https://web.esphome.io (Connect → wifi instellen), of Bluetooth (BOOT even indrukken om toe te staan).

Zonenamen heten standaard "Zone 1" … "Zone 8". Hernoem ze in Home Assistant.

## Zonder Home Assistant
De bridge heeft een eigen webpagina: `http://<ip-adres>/` (IP-adres zie je in je router). Er zit **geen wachtwoord** op, gebruik hem dus alleen in een vertrouwd thuisnetwerk.

## Firmware-updates
Home Assistant toont een update-entiteit **"Firmware"** zodra er een nieuwe versie is. Klik op *Installeren*. Wifi-instellingen blijven behouden.
Opnieuw flashen via USB-C met `tech-l8-bridge.factory.bin` wist de wifi-instellingen juist.

## Problemen oplossen
| Probleem | Oplossing |
|---|---|
| Hotspot verschijnt niet | Even de kabel eruit en erin. Nog steeds niets: BOOT 10 s ingedrukt houden (fabrieksinstellingen). |
| "Verbonden met L-8" blijft uit | Zit de kabel in de **RS-poort** (niet een andere RJ12)? Wacht 2 minuten. Test de kabel met een kabeltester. |
| Zones blijven leeg | Knop **"Zones opnieuw ophalen"** in Home Assistant. |
| Wifi wijzigen | BOOT 10 s ingedrukt houden en de installatie opnieuw doen. |
| Ander netwerk of router | Zelfde procedure als hierboven. |

BOOT zit achter het gaatje in het deksel (gebruik een paperclip).

## Technische gegevens
- ESP32-C3 (ESP32-C3-WROOM-02), ESPHome, eigen 12 V → 3,3 V-voeding uit de RJ12 (pin 5/6)
- Verbruik ± 30 mA gemiddeld, ± 110 mA piek aan de 12 V-kant
- USB-C: alleen voor flashen en logs, niet nodig voor normaal gebruik
- Zendt en ontvangt op 9600 baud over de RS-poort van de L-8
- API zonder versleuteling: gebruik in een eigen thuisnetwerk

## Ondersteuning
Vragen of problemen? Open een *Issue* in deze repository of neem contact op met de verkoper.

## Licentie en broncode
**Firmware** (ESPHome-configuratie en de `.h`-bestanden in deze repository): GNU General Public License v3.0, zie `LICENSE`.
ESPHome is zelf deels GPL-3.0 (C++) en deels MIT (Python). Bouwen: `esphome compile tech-l8-bridge.yaml`.

**Hardware** (printplaat, schema, behuizing) en documentatie: alle rechten voorbehouden. De hardware-ontwerpen zijn niet gepubliceerd.

Onafhankelijk hobbyproject, niet gelieerd aan TECH Sterowniki. TECH en L-8 zijn handelsmerken van de rechthebbende.
