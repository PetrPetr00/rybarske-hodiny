# Rybářské hodiny

Hodiny na baterku s e-paper displejem a čidlem teploty vody.

- Deska LaskaKit ESPink v3.6 (ESP32-S3), displej GDEY029T71H 2,9"
- Hodiny DS3231, čidlo vody DS18B20, tlačítko na GPIO 4

## Ovládání
- Krátký stisk: další obrazovka (čas, voda, stav)
- Podržet 5 s a pustit: nastavení Wi-Fi
- V noci (23–5 h, na displeji měsíček) se čas překresluje po 5 minutách; stisk ukáže přesný čas a na 10 minut přepne na překreslování každou minutu

## Zapojení
| Díl | Piny |
|---|---|
| Tlačítko | GPIO 4 a GND |
| DS18B20 | data GPIO 5, napájení GPIO 6, GND |
| DS3231 | μŠup: SDA 42, SCL 2 |
| Displej | CLK 12, MOSI 11, CS 10, DC 48, RST 45, BUSY 38 |

## Aktualizace
Hodiny se jednou denně doma na Wi-Fi podívají do `firmware.json` a novější `firmware.bin` si samy stáhnou (baterie aspoň 30 %).
První nahrání kabelem: `hodiny_0x0.bin` na adresu 0x0.

## Přesnost
Při seřízení přes Wi-Fi hodiny změří odchylku DS3231 a zhruba jednou za 3 dny podle ní doladí jeho krystal, aby šly přesně i bez Wi-Fi.
