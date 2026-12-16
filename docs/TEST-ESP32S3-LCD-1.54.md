# Flash & test sur Waveshare ESP32-S3-LCD-1.54 (sku 33869)

## 1. Prérequis
- ESP-IDF v5.3.x installé (`. ~/esp-idf-v5.3.2/export.sh`)
- Clés PGP renseignées dans `main/secrets.c` (extraction Suota-Go-Plus d'un vrai GO Plus)

## 2. Build + flash
```bash
cd Sulpog
git checkout port/esp32s3-waveshare-1p54
idf.py set-target esp32s3      # sdkconfig.defaults.esp32s3 -> display type 4, flash 16MB
idf.py build
# mettre la carte en mode bootloader : maintenir BOOT (GPIO0), appuyer sur RESET, relâcher BOOT
idf.py -p /dev/ttyACM0 flash monitor
```

## 3. Logs attendus au boot (moniteur série)
```
SPI: display device added to spi bus (2)
SPI: display init...
SPI: Done
GPIO: Initialising button..
GATTS_TABLE_TAG: ... advertising start ...
```
Puis l'écran 240x240 s'allume (rétro GPIO46) avec la GUI (pokeball / stats / timer / batterie).

## 4. Checklist de test
- [ ] Écran blanc puis GUI affichée, pas d'écran noir/garbouillé
      - si noir : vérifier rétroéclairage GPIO46, sinon baisser DEFAULT_SPI_CLOCK (40MHz -> 26MHz dans tftspi.h)
      - si couleurs bizarres : essayer TFT_RGB_BGR 0x08
- [ ] Bouton PLUS (GPIO4) : change la couleur de la GUI
- [ ] Bouton PWR (GPIO5) : éteint/rallume l'écran ; maintenu au boot = switch de profil PGP
- [ ] Batterie MX1.25 : icône batterie en haut à droite = pourcentage cohérent (~3.7V = ~50-60%)
      - USB branché : lecture > BATTERY_MAX+BATTERY_OFFSET => "charging", pas de deep sleep
- [ ] Appairage BLE avec Pokémon GO : le téléphone voit "Pokemon GO Plus"
- [ ] Bouton central virtuel : émulé automatiquement (auto_button_task) ou via l'app

## 5. Dépannage
- `assert failed` au boot sur SPI => mauvais port ou brochage, vérifier CS=21/DC=45/RST=40
- deep sleep immédiat => batterie < seuil ou `charging` mal détecté (ajuster BATTERY_MIN/MAX)
- BLE n'advertise pas => vérifier CONFIG_BT_BLUEDROID_ENABLED=y et BLE_42_FEATURES_SUPPORTED=y dans sdkconfig
