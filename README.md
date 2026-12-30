# 🏎️ Restomod Digital Dashboard - Austin Mini (ESP32)

Tableau de bord numérique moderne de type "Fast Road / GT" développé pour une Austin Mini Cosmopolitan de 1993. Le système repose sur un microcontrôleur **ESP32 (30 broches)** et combine un affichage graphique SPI, un bandeau de LEDs adressables WS2812B pour le shift-light et les voyants, une centrale inertielle MPU-6050, un module GPS, ainsi qu'un serveur Web embarqué via Wi-Fi pour la configuration dynamique et la consultation du journal de trajets.

---

## 📸 Aperçu du Projet

### 🎬 Les écrans en mouvement

| Démarrage | Page 1 : classique |
| :---: | :---: |
| ![Animation de démarrage](image/apercu/demarrage.gif) | ![Page 1, cadrans classiques](image/apercu/page1_classique.gif) |
| **Page 2 : course** | **Page 3 : performance** |
| ![Page 2, course](image/apercu/page2_course.gif) | ![Page 3, performance](image/apercu/page3_performance.gif) |

**Alertes :** défaut de charge, puis pression d'huile.

![Alertes de charge et de pression d'huile](image/apercu/alertes.gif)

### 📱 L'interface web en mouvement

| En direct (`/live`) | Couleurs (`/couleurs`) | Réglages |
| :---: | :---: | :---: |
| ![Compteur en direct sur le téléphone](image/apercu/web_direct.gif) | ![Choix des couleurs du cadran](image/apercu/web_couleurs.gif) | ![Page de réglages](image/apercu/web_reglages.gif) |

*Aperçus générés en exécutant le programme dans un simulateur : la police et le rendu réel de l'écran peuvent légèrement différer.*

---

## ✨ Fonctionnalités Principales

### Affichage TFT (4 pages, bouton Page)
1. **Page 1 – Cadrans Smiths vintage (fond crème) :** grand compte-tours central (0–8000 tr/min, zone rouge dès 7000) intégrant la **vitesse GPS numérique**, le **kilométrage total**, le **trip partiel**, la **tension de batterie** et les voyants (clignotants, feux de croisement, pleins phares). Quatre cadrans auxiliaires : jauge d'essence, rapport engagé, température d'eau et **horloge numérique** (heure GPS, passage automatique heure d'été / hiver).
2. **Page 2 – Tableau de bord course :** barre de régime symétrique en dégradé avec valeur centrale, **rapport engagé géant** qui clignote en rouge quand il faut changer de vitesse, vitesse GPS, radar **G-Force** (latéral / accélération), distance (trip et total) et panneau moteur (eau, huile, essence, tension de batterie).
3. **Page 3 – Performance :** chrono **0-100 km/h** (prêt / en cours / terminé, départ et arrivée interpolés entre deux mesures GPS), meilleur temps, records de vitesse max et de G (latéral, accélération, freinage) et état de l'entretien. Les records sont enregistrés en flash à l'arrêt.

4. **Page 4 – Réglages & système :** statut du point d'accès Wi-Fi (et adresse IP), kilométrage total, trip partiel, état du **MPU6050**, du **GPS** et du **mode démo**.

**Voyant « moteur arrêté » :** un voyant rouge `MOTEUR OFF` s'affiche sur les pages 1 et 2 quand aucune impulsion RPM n'est reçue depuis 2 secondes.

### Animation de démarrage
Silhouette de la Mini en blanc sur fond noir qui arrive à l'écran, route qui défile, phare qui s'allume, titre « AUSTIN MINI » lettre par lettre, accompagnée d'une comète puis d'un remplissage sur le bandeau de LEDs. Un appui sur le bouton Page la passe.

### Rapport engagé calculé
Le rapport est déduit du régime et de la vitesse GPS à partir des rapports de boîte (1ère à 4ème), du rapport de pont et de la circonférence de roue, tous réglables sur l'interface Web. Un ratio mesuré en direct aide au réglage. Sous 3 km/h, le point mort (N) est affiché.

### Rappel d'entretien (vidange)
Intervalle réglable (10000 km par défaut). À 300 km de l'échéance ou au-delà, un voyant `SERVICE` (orange, puis rouge une fois l'échéance dépassée) s'affiche en permanence sur les pages 1 et 2, et un écran d'alerte apparaît au démarrage (le bouton le ferme). Le bouton « Entretien effectué » de l'interface Web remet le compteur à zéro. Le premier démarrage compte à partir du kilométrage de ce moment.

### Mise à jour sans fil
Depuis l'interface Web, envoi du fichier `firmware.bin` (PlatformIO : `.pio/build/.../firmware.bin`). Refusé si la voiture roule. Ne pas couper le contact pendant l'envoi.

> La table de partitions `min_spiffs.csv` (dans `platformio.ini`) est nécessaire : elle réserve la place de deux programmes. Si la carte était en `huge_app.csv`, il faut envoyer cette version **une fois par câble USB** ; le journal de trajets est alors effacé, les réglages et le kilométrage sont conservés.

### Alerte surchauffe moteur
Au-dessus du seuil réglable (100 °C par défaut), le message rouge `SURCHAUFFE MOTEUR` s'affiche au centre de l'écran, par-dessus la page en cours qui reste visible. Un appui sur le bouton Page le masque ; il se réarme 3 °C plus bas.

### Alerte pression d'huile
Si la pression chute moteur tournant, le message `PRESSION D'HUILE` s'affiche et les LEDs voyants clignotent en rouge. Un appui sur le bouton Page l'acquitte.

### Protection moteur froid
Tant que l'eau est sous 60 °C (réglable), un badge `FROID` s'affiche et le shift-light est avancé : tout clignote à 3500 tr/min (réglable).

### Alerte de charge
Batterie sous 13 V pendant 15 s au-dessus de 1200 tr/min : message `DEFAUT DE CHARGE`, puis badge `CHARGE` tant que le défaut dure.

### Autonomie estimée
Calculée avec la jauge, la contenance du réservoir et la consommation (affinée automatiquement en roulant). 3 L sont gardés en réserve.

### Luminosité automatique
Quand les feux (croisement ou route) sont allumés, ou après le coucher du soleil (calculé avec la position GPS), le rétroéclairage et les LEDs baissent progressivement. Valeurs jour / nuit réglables, fonction désactivable.

### Journal de trajets (mémoire interne)
Un trajet démarre au-dessus de 5 km/h et se termine après 5 minutes d'arrêt. Chaque trajet enregistre date, heure, durée, distance, vitesse max et moyenne, température d'eau max, essence au début et à la fin. Le trajet en cours est sauvegardé toutes les 30 secondes (la coupure du contact éteint l'ESP32) et ajouté au journal au démarrage suivant. Les 60 derniers trajets sont conservés dans la mémoire interne (LittleFS) ; consultation, téléchargement CSV et effacement depuis l'interface Web.

### Mode démonstration
Simulation autonome d'un cycle de conduite de 36 secondes en boucle (accélération 0–120 km/h, rapports, régime, température d'eau avec alerte, tension de batterie, clignotants, feux, forces G, horloge) sans aucun capteur branché. L'odomètre enregistré n'est pas modifié. Activable / désactivable depuis l'interface Web (choix mémorisé).

### Bandeau LED WS2812B (24 LEDs configurables)
Disposition par défaut : **4 LEDs de voyants à gauche (LED 0-3), 16 LEDs de shift-light au centre (LED 4-19), 4 LEDs de voyants à droite (LED 20-23)**.
- **Shift-light :** seuils personnalisables Vert / Rouge / Bleu ; au RPM max, toutes les LEDs du shift-light clignotent.
- **Rôles affectables LED par LED :** Shift Vert / Rouge / Bleu, clignotant gauche, clignotant droit, voyant température d'eau, voyant huile, voyant Wi-Fi, feux de croisement, feux de route, voyant essence (< 15 %).
- **Couleur RGB** et option **« Clignote »** pour chaque LED, avec **repérage** : la LED choisie clignote seule pendant 6 secondes quand on la sélectionne.

### Serveur Web embarqué (mode AP)
Réglage du kilométrage, de l'intervalle d'entretien, des records (remise à zéro), de la mise à jour du programme, de l'intensité des LEDs, du mode démo, des seuils RPM, de la boîte de vitesses, de la luminosité auto, de l'alerte surchauffe et du facteur de la tension de batterie ; configuration des 24 LEDs ; **calibration du gyroscope** (bouton) ; **page de calibration des capteurs** ; journal de trajets (tableau des 8 derniers, téléchargement CSV, effacement).

### Calibration des capteurs (page `/calib`)
Page dédiée, accessible depuis le tableau de bord web (bouton « Ouvrir la calibration »), avec les tensions lues en direct (rafraîchies chaque seconde) :
- **Jauge d'essence** et **sonde de température d'eau** : 3 points chacun (tension ADC en mV → % ou °C). Un bouton **Capturer** relève la tension actuelle ; on saisit ensuite la valeur réelle (réservoir vide / demi / plein, moteur froid / chaud / très chaud). L'interpolation est linéaire entre les points, les points sont triés automatiquement et les valeurs sont bornées aux extrémités.
- **Tension batterie** : on saisit la tension mesurée au multimètre, le facteur du pont diviseur est recalculé automatiquement.
- Bouton **Valeurs par défaut** pour tout remettre à zéro.
- Les réglages sont stockés en mémoire Flash (espace de noms `calib`).

### Autres pages web
- **`/live`** : compteur en direct sur le téléphone.
- **`/couleurs`** : 5 thèmes ou couleurs personnalisées pour le cadran de la page 1.
- **`/diag`** : état des entrées, régime, GPS et accéléromètre en direct, avec inversion possible de chaque entrée.
- **Gyroscope** : échange et inversion des axes selon le sens de pose du boîtier.

### Persistance en mémoire Flash
Kilométrage total, trip partiel (remise à zéro par appui long de 2 secondes sur le bouton Page, qui remet aussi à zéro les records de performance), offsets du gyroscope et configuration complète via la bibliothèque `Preferences`.

---

## 📌 Schéma de Câblage Global

![Schéma de câblage final](image/schema_cablage.png)

### 🔧 Schéma des résistances et circuits d'entrée
![Schéma des résistances](image/schema_resistances.png)

> ⚠️ **Pression d'huile :** montage inverse des autres entrées, IN+ au +12 V après contact et IN- au manocontact.
> ⚠️ **Sondes d'essence et d'eau :** débrancher le fil du compteur d'origine avant de relier l'ESP32.

### 🧩 Plaque à pastilles
![Plaque des résistances](image/plaque_pastilles_valeurs.png)

### 📦 Intérieur du boîtier ESP32
![Boîtier ESP32 câblé](image/boitier_esp32_3d.png)

### 🔗 Câble GX16 et boîtier écran
![Les deux boîtiers reliés](image/cablage_complet_3d.png)
![Boîtier écran vu de dos](image/cablage_ecran_3d.png)

Vue 3D interactive, fil par fil : `docs/cablage_boitier_esp32.html` (à télécharger et ouvrir dans un navigateur).

---

## 🖨️ Fichiers à imprimer en 3D

Tous les fichiers sont dans le dossier [`3d file`](3d%20file).

| Fichier | Rôle |
| :--- | :--- |
| `Front_Case_LAFVIN_4in.stl` | Face avant du boîtier écran (24 LEDs) |
| `Back_Case_LAFVIN_4in.stl` | Face arrière du boîtier écran, encoche du câble en bas |
| `Boitier_ESP32_Corps.stl` | Corps du boîtier ESP32 (170,8 x 116,8 x 28,4 mm) |
| `Boitier_ESP32_Couvercle.stl` | Couvercle du boîtier ESP32, 4 vis |
| `Support_colonne_ecran_Mini.stl` | Support de l'écran sur la colonne de direction |
| `Support_colonne_ecran_Mini.step` | Même support, modifiable dans un logiciel de CAO |

### 📦 Boîtier ESP32
![Boîtier ESP32 : corps, vue de dessus, couvercle et boîtier fermé](image/boitier_esp32_pieces_3d.png)

À faire tourner en 3D dans GitHub : [corps](3d%20file/apercu/Boitier_ESP32_Corps_apercu.stl) et [couvercle](3d%20file/apercu/Boitier_ESP32_Couvercle_apercu.stl). Ces versions allégées servent à l'aperçu ; pour imprimer, prendre les fichiers du dossier `3d file`.

### 🔩 Support de colonne
![Support de l'écran sur la colonne](image/support_colonne_3d.png)

Il réutilise l'embase d'un ancien compte-tours : plaque 60 x 60 mm, 20 mm entre les pattes, axe à 4 mm au-dessus de la plaque.

- **Impression :** PETG, 6 parois, 100 % de remplissage, à plat, sans support (environ 78 g).
- **Visserie :** 4 vis M3x25 et 4 écrous M3 à travers tout le boîtier, 1 vis M4 avec écrou-frein et rondelles pour l'inclinaison. Un des trous du haut du boîtier est à repasser à 3,3 mm.
- **Fixation :** double-face VHB et 2 colliers Rilsan autour de la partie fixe de la colonne, plus un collier de retenue pour l'écran.

> ⚠️ Solidité seulement calculée, pas testée : ne pas s'appuyer sur l'écran, le protéger du plein soleil, et faire contrôler le montage par une personne qualifiée avant de rouler.

---

## 🔌 Tableaux des Assignations de Broches (Pinout)

> ⚠️ **Notes importantes sur le câblage :**
> - Le GPIO 19 (ancien MISO partagé) n'est plus utilisé par le code : aucun conflit avec `TFT_MISO 19`. Le GPIO 2 est libre.
> - La **carte SD a été retirée**.
> - La **tension de batterie** utilise le GPIO 39 (entrée analogique seule) avec un pont diviseur.

### 🔌 Connecteur GX16 (10 broches - Écran & LEDs)
Un seul câble 10 fils relie le boîtier ESP32 (embase GX16 femelle) au boîtier écran (câble sortant par l'encoche du bas, fiche GX16 mâle côté ESP32).

![Connecteur GX16](image/schema_gx16_connecteur.png)

| Broche GX16 (10 pins) | Destination / Rôle | Broche ESP32 / Bus | Couleur du câble |
| :---: | :--- | :--- | :--- |
| **Pin 1** | **+5 V** : VCC de l'écran | **5 V du convertisseur** | **Gros** rouge |
| **Pin 2** | GND de l'écran et des LEDs | **GND** | **Gros** noir + tresse de blindage |
| **Pin 3** | SPI MOSI (`TFT_MOSI`) | **GPIO 23** | Jaune |
| **Pin 4** | SPI SCK (`TFT_SCLK`) | **GPIO 18** | Vert |
| **Pin 5** | TFT Chip Select (`TFT_CS`) | **GPIO 15** | Bleu |
| **Pin 6** | TFT Data/Command (`TFT_DC`) | **GPIO 4** | Rouge **fin** |
| **Pin 7** | TFT Reset (`TFT_RST`) | **GPIO 5** | Gris |
| **Pin 8** | Rétroéclairage (`TFT_BL` / `PIN_BACKLIGHT`) | **GPIO 27** | Blanc |
| **Pin 9** | Données Bandeau LEDs (`PIN_LED_DATA`) | **GPIO 13** (via 330 Ω en série côté ESP32) | Orange |
| **Pin 10** | **+5 V** du bandeau LED | **5 V du convertisseur** | Marron |

> ⚠️ **Notes sur ce câble :**
> - L'écran est alimenté en **5 V** (régulateur embarqué du module) : vérifier que le module LAFVIN accepte bien le 5 V sur sa broche VCC avant le premier branchement. Les signaux restent en 3,3 V.
> - Le 5 V vient **directement du convertisseur**, jamais du VIN de l'ESP32. Condensateur de 470 à 1000 µF entre 5 V et GND côté bandeau LED, au plus près de son entrée.
> - Câble utilisé : 2 gros fils (rouge, noir), 8 fils fins et une tresse de blindage. Ne pas confondre le **gros rouge (5 V)** et le **rouge fin (DC/RS)**.
> - La **broche 10 est un +5 V**, pas une masse. La tresse est la masse des LEDs : la gainer sur toute sa longueur et la relier au gros noir.
> - Côté écran, relier si possible le marron au gros rouge et la tresse au gros noir : les gros fils portent alors l'essentiel du courant.
> - Tester la continuité de chaque broche entre les deux fiches avant de brancher l'écran.

### 💡 Sens du bandeau LED
Les données entrent par la colonne droite (vue du conducteur), puis rangée du haut, puis colonne gauche. Réglable dans l'interface Web (« Arrivée du fil de données »).

### 🖥️ Affichage TFT (Bus SPI matériel)
| Broche Périphérique | Rôle / Description | Broche ESP32 |
| :--- | :--- | :--- |
| **MOSI (SDA)** | Données SPI | **GPIO 23** |
| **SCK (SCL)** | Horloge SPI | **GPIO 18** |
| **CS** | Chip Select de l'écran | **GPIO 15** |
| **DC** | Data / Command | **GPIO 4** |
| **RST** | Reset | **GPIO 5** |
| **BL (Backlight)** | Rétroéclairage, PWM pour la luminosité auto (`PIN_BACKLIGHT`) | **GPIO 27** |

### ⚙️ Entrées Numériques, Commandes & Voyants (TOR)
| Composant / Signal | Rôle / Description | Broche ESP32 |
| :--- | :--- | :--- |
| **Bouton Page** | Changement de page (appui court) / acquittement de l'alerte surchauffe / Reset Trip (appui long ≥ 2 s) (`PIN_PAGE_BTN`) | **GPIO 12** |
| **Bouton Wi-Fi** | Bascule du point d'accès AP (`PIN_WIFI_BTN`) | **GPIO 25** |
| **Signal RPM** | Compte-tours moteur (`PIN_RPM`, interruption) | **GPIO 14** |
| **Pression d'huile** | Alerte défaut pression d'huile (`PIN_OIL`) | **GPIO 26** |
| **Clignotant gauche** | Entrée clignotant gauche (`PIN_IND_L`) | **GPIO 17** |
| **Clignotant droit** | Entrée clignotant droit (`PIN_IND_R`) | **GPIO 33** |
| **Feux de croisement** | Entrée phares (`PIN_LIGHTS`) – résistance 10 kΩ vers 3,3 V (entrée seule) | **GPIO 35** |
| **Pleins phares** | Feux de route (`PIN_HIGH_BEAM`) | **GPIO 32** |

### 📊 Entrées Analogiques (ADC)
| Capteur | Rôle / Description | Broche ESP32 |
| :--- | :--- | :--- |
| **Sonde Température** | Température d'eau moteur (`PIN_TEMP`) | **GPIO 34** |
| **Jauge Essence** | Niveau de carburant (`PIN_FUEL`) | **GPIO 36** (VP) |
| **Tension batterie** | Pont diviseur 100 kΩ (vers +12 V) / 22 kΩ (vers GND) + 100 nF vers GND (`PIN_VBAT`) | **GPIO 39** (VN) |

### 🛠️ Périphériques & Bus de Communication
| Périphérique | Rôle / Description | Broches ESP32 |
| :--- | :--- | :--- |
| **Bus I2C** | Centrale inertielle MPU-6050 (`PIN_SDA` / `PIN_SCL`) | **GPIO 21** (SDA) / **GPIO 22** (SCL) |
| **Bus UART2** | Module GPS (`PIN_GPS_RX` / `PIN_GPS_TX`) | **GPIO 16** (RX) / TX non connecté (`-1`) |
| **Bandeau LED** | Données du bandeau WS2812B (`PIN_LED_DATA`) | **GPIO 13** |

---

## ⚙️ Configuration de TFT_eSPI (`User_Setup.h`)

```cpp
#define ST7796_DRIVER
#define TFT_MOSI 23
#define TFT_MISO 19      // non câblé, l'écran est utilisé en écriture seule
#define TFT_SCLK 18
#define TFT_CS   15
#define TFT_DC   4
#define TFT_RST  5
#define TFT_BL   27
#define SPI_FREQUENCY 27000000
#define TFT_RGB_ORDER TFT_BGR
#define LOAD_GLCD
```

Le code utilise la bibliothèque `LittleFS` pour le journal de trajets.

---

## 🌐 Connexion Wi-Fi & Configuration

1. Appuyer sur le bouton Wi-Fi (`GPIO 25`) pour démarrer le point d'accès.
2. Se connecter au réseau Wi-Fi : `Mini-Dashboard-AP` (mot de passe : `minicooper`).
3. Ouvrir un navigateur web à l'adresse : `http://192.168.4.1`.
4. Depuis la page web : calibrer le gyroscope, consulter ou télécharger le journal de trajets (`.csv`), régler les paramètres généraux, la boîte de vitesses, la luminosité, les alertes, et configurer les 24 LEDs (rôle, couleur, clignotement). Penser à cliquer sur **Enregistrer tout**.

---

## 🛠️ Matériel Utilisé
- Microcontrôleur ESP32 (30 broches)
- Écran TFT SPI 480x320 (contrôleur ST7796S)
- Centrale inertielle MPU-6050
- Module GPS UART
- Bandeau LED WS2812B (24 LEDs)
- Optocoupleurs pour les signaux de la voiture (RPM, feux, clignotants, huile)
- Ponts diviseurs pour la jauge d'essence, la sonde de température d'eau et la tension de batterie
