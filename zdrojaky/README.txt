Rybarske hodiny v1.7
Core esp32 3.3.10, FQBN esp32:esp32:esp32s3:PSRAM=opi,FlashSize=16M,PartitionScheme=app3M_fat9M_16MB,CDCOnBoot=default
Knihovny: GxEPD2 1.6.9, Adafruit GFX, Adafruit BusIO.
POZOR: v GxEPD2 je upraveny ovladac displeje (nastroje/GxEPD2_290_GDEY029T71H.*, patri do src/gdey):
  useFastFullUpdate=false (mraz) a castecne prekresleni 0xfc (nacte teplotu, displej se mezi minutami vypina).
Fonty: python3 nastroje/make_fonts.py DejaVuSans-Bold.ttf > hodiny/fonts.h

v1.1: zive mereni na obrazovce Voda (60-180 s po stisku), kazdou minutu rychla kontrola zmeny (9 bitu).
nastroje/sestaveni_cloud.py = sestaveni bez arduino-cli (cesty upravit).
Nahrani: app na 0x10000 (Wi-Fi zustane), cely obraz na 0x0 (Wi-Fi smaze).
v1.2: oprava cidla vody +3,3 stupne (WATER_CAL v main.cpp), plati jen pro tenhle kus cidla.
v1.3: aktualizace z GitHubu (ota.h). Nova verze: zvysit FW_BUILD a FW_VER ve version.h, prelozit, nahrat firmware.bin + firmware.json do korene repozitare.
v1.4: pripojeni na nejsilnejsi AP, na obrazovce Stav posledni IP a signal.
v1.5: na obrazovce Stav baterie na desetiny procenta a tisiciny voltu.
v1.6: doladeni krystalu DS3231 podle odchylky od presneho casu, nocni uspora 23-5 h (kresleni po 5 minutach, stisk = 10 minut normalne), na Stavu odchylka v setinach sekundy.
v1.7: nocni uspora vypnuta, cas se kresli kazdou minutu i v noci.
