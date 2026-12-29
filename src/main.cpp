#include <Arduino.h>
#include <SPI.h>
#include <TFT_eSPI.h>
#include <FastLED.h>
#include <Wire.h>
#include <Adafruit_MPU6050.h>
#include <Adafruit_Sensor.h>
#include <TinyGPS++.h>
#include <Preferences.h>
#include <WiFi.h>
#include <WebServer.h>
#include <FS.h>
#include <LittleFS.h>
#include <Update.h>



// ==========================================
// BROCHES CAPTEURS & PÉRIPHÉRIQUES
// ==========================================
#define PIN_RPM       14  
#define PIN_OIL       26  // Contact pression d'huile
#define PIN_TEMP      34  
#define PIN_FUEL      36  
#define PIN_PAGE_BTN  12  
#define PIN_WIFI_BTN  25  
#define PIN_BACKLIGHT 27  
#define PIN_LED_DATA  13  

// Entrées physiques feux & clignotants
#define PIN_IND_L     17  // Clignotant Gauche
#define PIN_IND_R     33  // Clignotant Droit
#define PIN_LIGHTS    35  // Phares (Feux de croisement)
#define PIN_HIGH_BEAM 32  // Pleins phares (Feux de route)
#define PIN_VBAT      39  // Tension batterie : pont diviseur 100k / 22k (+ 100 nF vers GND). GPIO 39 = entrée analogique seule


#define PIN_SDA       21  
#define PIN_SCL       22  

#define PIN_GPS_RX    16  
#define PIN_GPS_TX    -1  

TFT_eSPI tft = TFT_eSPI();
Adafruit_MPU6050 mpu;
TinyGPSPlus gps;
HardwareSerial gpsSerial(2);
Preferences preferences;
WebServer server(80);

#define NUM_LEDS 24
CRGB leds[NUM_LEDS];              // ordre logique : 0 = bas de la colonne gauche vue du conducteur, 23 = bas de la colonne droite
CRGB ledsSortie[NUM_LEDS];        // ordre réel du câblage
bool ledsInversees = true;        // vrai = le fil de données arrive par la colonne DROITE vue du conducteur

void effacerLeds() {
  for (int i = 0; i < NUM_LEDS; i++) leds[i] = CRGB(0, 0, 0);
}

void envoyerLeds() {
  for (int i = 0; i < NUM_LEDS; i++) ledsSortie[ledsInversees ? NUM_LEDS - 1 - i : i] = leds[i];
  FastLED.show();
}
uint8_t luminositeLeds = 128;

int pageActuelle = 1;
int dernierePageAffichee = -1;
int seuilRpmMax = 7000;
int rpmMinShift = 2000;

// Seuils RPM pour les zones Vert, Rouge et Bleu
int rpmSeuilVert = 2500;
int rpmSeuilRouge = 4500;
int rpmSeuilBleu = 6000;

// Boîte de vitesses (Austin Mini 4 rapports) - réglable depuis l'interface Web
// Valeurs par défaut à VÉRIFIER sur ta voiture (voir ratioMesure sur la page Web)
float ratioBoite[4] = {3.525f, 2.218f, 1.433f, 1.000f};  // 1ère, 2ème, 3ème, 4ème
float ratioPont = 3.105f;        // rapport de pont (couple final)
int circRoueMm = 1595;           // circonférence de roulement (145/70 R12 ~ 1595 mm)
int rpmChangement = 6000;        // le rapport clignote au-dessus de ce régime
float ratioMesure = 0.0f;        // rapport total mesuré (régime x circonférence / vitesse)

// Horloge numérique : heure GPS (UTC) convertie en heure de France, puis comptée avec millis()
bool horlogeSynchro = false;
long horlogeBaseSec = 0;             // secondes depuis minuit (heure locale) au moment de la synchro
unsigned long horlogeBaseMs = 0;

// Luminosité automatique (écran + LEDs) : on baisse quand les feux sont allumés
bool lumAuto = true;
int lumJour = 255;               // rétroéclairage de jour (0-255)
int lumNuit = 70;                // rétroéclairage quand les feux sont allumés
int lumCourante = 255;
bool modeNuit = false;

// Alerte surchauffe moteur
int seuilSurchauffe = 100;       // °C
bool alerteTempActive = false;
bool alerteTempAcquittee = false;
bool alerteRedessiner = true;

// Protection moteur froid : shift light avancé tant que l'eau n'est pas à température
int seuilFroid = 60;             // °C (0 = fonction désactivée)
int rpmFroid = 3500;             // régime à ne pas dépasser moteur froid
bool moteurFroid = false;

// Alerte de charge (alternateur / courroie)
float seuilCharge = 13.0f;       // V (0 = fonction désactivée)
bool defautCharge = false;       // la batterie n'est pas rechargée
bool alerteChargeActive = false; // message plein écran (un appui l'acquitte, le badge CHARGE reste)

// Autonomie estimée
float reservoirL = 34.0f;        // contenance du réservoir
float consoMoy = 7.5f;           // L/100 km, affinée automatiquement en roulant
float consoRefPct = -1.0f;       // niveau et kilométrage au début de la mesure de consommation
double consoRefKm = 0.0;
int autonomieKm = -1;            // -1 = inconnue

// Mode nuit au coucher du soleil (heure et position GPS)
bool lumSoleil = true;
bool soleilCouche = false;

// Couleurs du cadran (page 1), réglables sur la page Couleurs
const uint32_t COULEURS_DEFAUT[4] = {0xF1E0BC, 0x101010, 0xFF0000, 0xC6C3C6};
uint32_t couleursCadran[4] = {0xF1E0BC, 0x101010, 0xFF0000, 0xC6C3C6};   // fond, chiffres, aiguille, anneau
void appliquerCouleurs();

// Tension de batterie
float vBatterie = 12.6f;
float vbatFacteur = 5.545f;      // (100k + 22k) / 22k : à ajuster avec un multimètre

// Calibration des capteurs résistifs : 3 points (tension ADC en mV -> valeur)
float fuelMv[3]  = {0.0f, 1650.0f, 3300.0f};
float fuelPct[3] = {0.0f, 50.0f, 100.0f};
float tempMv[3]  = {0.0f, 1650.0f, 3300.0f};
float tempDeg[3] = {0.0f, 60.0f, 120.0f};

// Interpolation linéaire par morceaux (points triés par tension croissante, valeurs bornées aux extrémités)
float interpoler3(float mv, const float* xs, const float* ys) {
  if (mv <= xs[0]) return ys[0];
  if (mv >= xs[2]) return ys[2];
  int i = (mv < xs[1]) ? 0 : 1;
  float dx = xs[i + 1] - xs[i];
  if (dx < 1.0f) return ys[i];
  return ys[i] + (ys[i + 1] - ys[i]) * (mv - xs[i]) / dx;
}

// Trie les 3 points par tension croissante
void trier3(float* xs, float* ys) {
  for (int a = 0; a < 2; a++)
    for (int b = 0; b < 2 - a; b++)
      if (xs[b] > xs[b + 1]) {
        float t = xs[b]; xs[b] = xs[b + 1]; xs[b + 1] = t;
        t = ys[b]; ys[b] = ys[b + 1]; ys[b + 1] = t;
      }
}

void chargerCalibration() {
  preferences.begin("calib", true);
  for (int i = 0; i < 3; i++) {
    char k[8];
    sprintf(k, "fm%d", i); fuelMv[i]  = preferences.getFloat(k, fuelMv[i]);
    sprintf(k, "fp%d", i); fuelPct[i] = preferences.getFloat(k, fuelPct[i]);
    sprintf(k, "tm%d", i); tempMv[i]  = preferences.getFloat(k, tempMv[i]);
    sprintf(k, "td%d", i); tempDeg[i] = preferences.getFloat(k, tempDeg[i]);
  }
  preferences.end();
  trier3(fuelMv, fuelPct);
  trier3(tempMv, tempDeg);
}

void sauvegarderCalibration() {
  trier3(fuelMv, fuelPct);
  trier3(tempMv, tempDeg);
  preferences.begin("calib", false);
  for (int i = 0; i < 3; i++) {
    char k[8];
    sprintf(k, "fm%d", i); preferences.putFloat(k, fuelMv[i]);
    sprintf(k, "fp%d", i); preferences.putFloat(k, fuelPct[i]);
    sprintf(k, "tm%d", i); preferences.putFloat(k, tempMv[i]);
    sprintf(k, "td%d", i); preferences.putFloat(k, tempDeg[i]);
  }
  preferences.end();
}

// Rôles des LEDs
uint8_t roleLeds[NUM_LEDS]; 
uint32_t couleurLeds[NUM_LEDS];
bool clignoteLeds[NUM_LEDS];   // true = la LED clignote quand son voyant est actif

// États physiques feux / clignotants / huile
bool clignotantGauche = false;
bool clignotantDroit = false;
bool feuxActifs = false;
bool pleinsPharesActifs = false;
bool etatAlerteHuile = false;

// Paramètres Wi-Fi AP
bool wifiApActif = false;

// Repérage d'une LED depuis l'interface Web (la LED clignote seule pendant quelques secondes)
int ledRepere = -1;
unsigned long ledRepereFin = 0;
uint32_t ledRepereCouleur = 0xFFFFFF;
const char* ssidAP = "Mini-Dashboard-AP";
const char* passwordAP = "minicooper";

// États des périphériques pour la page de réglages
bool modeDemo = true;   // mode démo (valeurs simulées), réglable depuis l'interface Web
bool mpuOk = false;
bool gpsOk = false;
unsigned long dernierOctetGpsRecu = 0;

// Variables capteurs dynamiques
const uint8_t RPM_N = 5;                       // périodes mémorisées (médiane = parasites d'allumage ignorés)
volatile uint32_t rpmDernierUs = 0;
volatile uint32_t rpmPeriodes[RPM_N];
volatile uint8_t rpmIdx = 0, rpmNb = 0;
volatile uint32_t rpmImpulsions = 0;           // compteur total, pour la page Diagnostic
unsigned int rpmBrut = 0;
int impulsionsParTour = 2;                     // 4 cylindres 4 temps = 2 étincelles par tour
// Entrées à inverser (bit 0 huile, 1 cligno G, 2 cligno D, 3 feux, 4 route), réglable sur la page Diagnostic
uint8_t entreesInversees = 0;
bool tempValide = false;                       // sonde calibrée et branchée
bool essenceValide = false;
unsigned long derniereVitesseMs = 0;           // dernière vitesse GPS valide
bool nouvelleVitesse = false;                  // vrai pendant la boucle où une vitesse GPS vient d'arriver
bool alerteHuileActive = false;                // pression d'huile basse moteur tournant
bool alerteHuileAcquittee = false;
float tempEau = 85.0f;
float niveauEssence = 75.0f;

// Odométrie Flash
double kilometrageTotal = 124850.0;
double tripPartiel = 0.0;
unsigned long dernierTempsOdo = 0;

int rapportEngage = 0; 
int dernierRapportAffiche = -99; 
float gLat = 0.0f;
float gLong = 0.0f;
float offsetX = 0.0f;
float offsetY = 0.0f;
bool gyroEchange = false;   // échange les axes X et Y du capteur
bool gyroInvLat = false;    // inverse le sens du G latéral
bool gyroInvLong = false;   // inverse le sens du G longitudinal
float vitesseGpsKmph = 0.0f;

// Moteur arrêté : aucune impulsion RPM depuis 2 s
bool moteurCoupe = true;
unsigned long dernierRpmVuMs = 0;

// Performance : chrono 0-100 km/h et records
const int CH_ATTENTE = 0, CH_PRET = 1, CH_COURS = 2, CH_FINI = 3;
int chronoEtat = CH_ATTENTE;
unsigned long chronoDebutMs = 0;
float chronoDuree = 0.0f;          // s : dernier 0-100 (en cours ou terminé)
bool chronoRecord = false;         // le dernier 0-100 est un nouveau record
float meilleur0100 = 0.0f;         // s (0 = aucun)
float vitesseMaxRecord = 0.0f, gLatMax = 0.0f, gAccMax = 0.0f, gFreinMax = 0.0f;
bool recordsModifies = false;
unsigned long derniereSauvRecordsMs = 0;

// Entretien (vidange)
int entretienIntervalle = 10000;   // km entre deux entretiens
double entretienKmDernier = -1.0;  // kilométrage du dernier entretien (-1 = pas encore initialisé)
long entretienKmRestants() { return (long)(entretienKmDernier + entretienIntervalle - kilometrageTotal); }
// État du voyant SERVICE : 0 = éteint, 1 = orange (à moins de 300 km), 2 = rouge (échéance dépassée)
// En démo, le voyant est affiché (orange) pour pouvoir le voir sur le banc d'essai.
int entretienEtat() {
  if (modeDemo) return 1;
  long r = entretienKmRestants();
  return (r <= 0) ? 2 : ((r <= 300) ? 1 : 0);
}

// Mise à jour sans fil
bool otaAutorise = false;

int ancienCursorGx = 380;
int ancienCursorGy = 220;

// ==========================================
// INTERRUPTIONS COMPTE-TOURS
// ==========================================
void IRAM_ATTR ISR_CompteTours() {
  uint32_t maintenant = micros();
  uint32_t periode = maintenant - rpmDernierUs;
  if (periode < 2500) return;                  // rebond de bobine (2,5 ms = 12000 tr/min à 2 impulsions)
  rpmDernierUs = maintenant;
  rpmImpulsions = rpmImpulsions + 1;
  if (periode > 500000) { rpmNb = 0; return; } // redémarrage après un arrêt
  rpmPeriodes[rpmIdx] = periode;
  rpmIdx = (rpmIdx + 1) % RPM_N;
  if (rpmNb < RPM_N) rpmNb = rpmNb + 1;
}

// Régime = 60 000 000 / (période en µs x impulsions par tour), sur la médiane des dernières périodes
void calculerRpm() {
  uint32_t t[RPM_N], dernier, maintenant;
  uint8_t n;
  noInterrupts();
  maintenant = micros();
  dernier = rpmDernierUs;
  n = rpmNb;
  for (uint8_t i = 0; i < RPM_N; i++) t[i] = rpmPeriodes[i];
  interrupts();

  uint32_t ecoule = maintenant - dernier;
  if (n < RPM_N || ecoule > 500000) { rpmBrut = 0; return; }
  for (uint8_t i = 1; i < RPM_N; i++) {
    uint32_t v = t[i];
    int j = i - 1;
    while (j >= 0 && t[j] > v) { t[j + 1] = t[j]; j--; }
    t[j + 1] = v;
  }
  uint32_t periode = t[RPM_N / 2];
  if (ecoule > periode * 2) periode = ecoule;  // plus d'impulsions : le régime redescend tout de suite
  rpmBrut = 60000000UL / (periode * (uint32_t)impulsionsParTour);
}

// ==========================================
// GESTION MÉMOIRE FLASH (Préférences)
// ==========================================
// Disposition par défaut du bandeau de 24 LEDs :
//   LED 0-3   : 4 voyants à gauche
//   LED 4-19  : 16 LEDs de shift light au centre (vert aux extrémités, rouge, bleu au milieu)
//   LED 20-23 : 4 voyants à droite
// Rôles : 0 shift vert, 1 shift rouge, 2 shift bleu, 3 cligno gauche, 4 cligno droit, 5 temp. eau,
//         6 huile, 7 WiFi, 8 feux de croisement, 9 essence, 11 feux de route
void ledParDefaut(int i, uint8_t &role, uint32_t &couleur) {
  static const uint8_t ROLES[NUM_LEDS] = {
    3, 6, 10, 5,
    0, 0, 0, 0, 1, 1, 1, 2, 2, 1, 1, 1, 0, 0, 0, 0,
    9, 8, 11, 4
  };
  role = ROLES[i];
  switch (role) {
    case 0:  couleur = 0x00FF00; break;
    case 1:  couleur = 0xFF0000; break;
    case 2:  couleur = 0x0000FF; break;
    case 3:
    case 4:  couleur = 0xFFA500; break;
    case 5:
    case 6:
    case 7:  couleur = 0x00FFFF; break;
    case 8:  couleur = 0x00FF00; break;     // feux de croisement
    case 11: couleur = 0x0000FF; break;     // feux de route
    case 9:  couleur = 0xFFA500; break;
    default: couleur = 0x00FF00; break;
  }
}

// Par défaut : clignotants, alerte eau et huile clignotent ; les autres voyants sont fixes
bool blinkParDefaut(uint8_t role) {
  return (role == 3 || role == 4 || role == 5 || role == 6);
}

void chargerRecords() {
  preferences.begin("records", true);
  meilleur0100 = preferences.getFloat("b0100", 0.0f);
  vitesseMaxRecord = preferences.getFloat("vmax", 0.0f);
  gLatMax = preferences.getFloat("glat", 0.0f);
  gAccMax = preferences.getFloat("gacc", 0.0f);
  gFreinMax = preferences.getFloat("gfrein", 0.0f);
  preferences.end();
}

void chargerConso() {
  preferences.begin("conso", true);
  consoMoy = constrain(preferences.getFloat("moy", 7.5f), 3.0f, 20.0f);
  consoRefPct = preferences.getFloat("pct", -1.0f);
  consoRefKm = preferences.getDouble("km", 0.0);
  preferences.end();
}

void sauvegarderConso() {
  if (modeDemo) return;
  preferences.begin("conso", false);
  preferences.putFloat("moy", consoMoy);
  preferences.putFloat("pct", consoRefPct);
  preferences.putDouble("km", consoRefKm);
  preferences.end();
}

void chargerDonneesFlash() {
  preferences.begin("odometre", true);
  kilometrageTotal = preferences.getDouble("total", 124850.0);
  tripPartiel = preferences.getDouble("trip", 0.0);
  preferences.end();

  preferences.begin("dashconf", true);
  luminositeLeds = preferences.getUChar("ledBright", 128);
  seuilRpmMax = preferences.getInt("rpmMax", 7000);
  rpmMinShift = preferences.getInt("rpmMin", 2000);
  rpmSeuilVert = preferences.getInt("rpmVert", 2500);
  rpmSeuilRouge = preferences.getInt("rpmRouge", 4500);
  rpmSeuilBleu = preferences.getInt("rpmBleu", 6000);
  ratioBoite[0] = preferences.getFloat("g1", 3.525f);
  ratioBoite[1] = preferences.getFloat("g2", 2.218f);
  ratioBoite[2] = preferences.getFloat("g3", 1.433f);
  ratioBoite[3] = preferences.getFloat("g4", 1.000f);
  ratioPont = preferences.getFloat("pont", 3.105f);
  circRoueMm = preferences.getInt("circ", 1595);
  rpmChangement = preferences.getInt("rpmShift", 6000);
  offsetX = preferences.getFloat("offX", 0.0f);
  offsetY = preferences.getFloat("offY", 0.0f);
  gyroEchange = preferences.getBool("gySwap", false);
  gyroInvLat = preferences.getBool("gyInvLat", false);
  gyroInvLong = preferences.getBool("gyInvLon", false);
  impulsionsParTour = constrain(preferences.getInt("impTour", 2), 1, 8);
  entreesInversees = preferences.getUChar("invIn", 0);
  seuilFroid = preferences.getInt("tFroid", 60);
  rpmFroid = preferences.getInt("rpmFroid", 3500);
  seuilCharge = preferences.getFloat("vCharge", 13.0f);
  reservoirL = preferences.getFloat("resL", 34.0f);
  lumSoleil = preferences.getBool("lumSol", true);
  couleursCadran[0] = preferences.getUInt("cFond", COULEURS_DEFAUT[0]);
  couleursCadran[1] = preferences.getUInt("cEncre", COULEURS_DEFAUT[1]);
  couleursCadran[2] = preferences.getUInt("cAig", COULEURS_DEFAUT[2]);
  couleursCadran[3] = preferences.getUInt("cAnneau", COULEURS_DEFAUT[3]);
  ledsInversees = preferences.getBool("ledInv", true);
  modeDemo = preferences.getBool("demo", true);
  lumAuto = preferences.getBool("lumAuto", true);
  lumJour = preferences.getInt("lumJ", 255);
  lumNuit = preferences.getInt("lumN", 70);
  seuilSurchauffe = preferences.getInt("surch", 100);
  vbatFacteur = preferences.getFloat("vbatF", 5.545f);
  entretienIntervalle = preferences.getInt("entInt", 10000);
  entretienKmDernier = preferences.getDouble("entKm", -1.0);
  preferences.end();
  chargerRecords();
  chargerCalibration();
  chargerConso();
  appliquerCouleurs();

  preferences.begin("ledsconf", true);
  bool versionOk = (preferences.getUInt("ver", 0) == 3);   // ancienne disposition => valeurs par défaut
  for (int i = 0; i < NUM_LEDS; i++) {
    char keyRole[10], keyColor[10];
    sprintf(keyRole, "r%d", i);
    sprintf(keyColor, "c%d", i);

    uint8_t defRole;
    uint32_t defColor;
    ledParDefaut(i, defRole, defColor);

    roleLeds[i] = versionOk ? preferences.getUChar(keyRole, defRole) : defRole;
    if (roleLeds[i] == 10) roleLeds[i] = defRole;      // l'ancien rôle « alternateur » n'existe plus
    couleurLeds[i] = versionOk ? preferences.getUInt(keyColor, defColor) : defColor;
    char keyBlink[10];
    sprintf(keyBlink, "b%d", i);
    clignoteLeds[i] = versionOk ? preferences.getBool(keyBlink, blinkParDefaut(roleLeds[i])) : blinkParDefaut(roleLeds[i]);
  }
  preferences.end();
}

double kmEnregistre = -1.0;    // kilométrage actuellement en flash

void sauvegarderOdometre() {
  if (modeDemo) return;  // en démo, on ne touche pas à l'odomètre enregistré
  preferences.begin("odometre", false);
  preferences.putDouble("total", kilometrageTotal);
  preferences.putDouble("trip", tripPartiel);
  preferences.end();
  kmEnregistre = kilometrageTotal;
}

// Quand on quitte le mode démo : retour aux vraies valeurs
void sortirModeDemo() {
  preferences.begin("odometre", true);
  kilometrageTotal = preferences.getDouble("total", 124850.0);
  tripPartiel = preferences.getDouble("trip", 0.0);
  preferences.end();
  chargerConso();
  autonomieKm = -1;
  chargerRecords();            // les records de la démo sont fictifs : on recharge les vrais
  chronoEtat = CH_ATTENTE;
  horlogeSynchro = false;      // l'horloge se resynchronise sur le GPS
  rapportEngage = 0;
  vitesseGpsKmph = 0.0f;
  gpsOk = false;
  tempValide = false;          // les filtres repartent des vraies sondes
  essenceValide = false;
}

void sauvegarderConfigGenerale() {
  preferences.begin("dashconf", false);
  preferences.putUChar("ledBright", luminositeLeds);
  preferences.putInt("rpmMax", seuilRpmMax);
  preferences.putInt("rpmMin", rpmMinShift);
  preferences.putInt("rpmVert", rpmSeuilVert);
  preferences.putInt("rpmRouge", rpmSeuilRouge);
  preferences.putInt("rpmBleu", rpmSeuilBleu);
  preferences.putFloat("g1", ratioBoite[0]);
  preferences.putFloat("g2", ratioBoite[1]);
  preferences.putFloat("g3", ratioBoite[2]);
  preferences.putFloat("g4", ratioBoite[3]);
  preferences.putFloat("pont", ratioPont);
  preferences.putInt("circ", circRoueMm);
  preferences.putInt("rpmShift", rpmChangement);
  preferences.putFloat("offX", offsetX);
  preferences.putFloat("offY", offsetY);
  preferences.putBool("gySwap", gyroEchange);
  preferences.putBool("gyInvLat", gyroInvLat);
  preferences.putBool("gyInvLon", gyroInvLong);
  preferences.putInt("impTour", impulsionsParTour);
  preferences.putUChar("invIn", entreesInversees);
  preferences.putInt("tFroid", seuilFroid);
  preferences.putInt("rpmFroid", rpmFroid);
  preferences.putFloat("vCharge", seuilCharge);
  preferences.putFloat("resL", reservoirL);
  preferences.putBool("lumSol", lumSoleil);
  preferences.putUInt("cFond", couleursCadran[0]);
  preferences.putUInt("cEncre", couleursCadran[1]);
  preferences.putUInt("cAig", couleursCadran[2]);
  preferences.putUInt("cAnneau", couleursCadran[3]);
  preferences.putBool("ledInv", ledsInversees);
  preferences.putBool("demo", modeDemo);
  preferences.putBool("lumAuto", lumAuto);
  preferences.putInt("lumJ", lumJour);
  preferences.putInt("lumN", lumNuit);
  preferences.putInt("surch", seuilSurchauffe);
  preferences.putFloat("vbatF", vbatFacteur);
  preferences.putInt("entInt", entretienIntervalle);
  preferences.putDouble("entKm", entretienKmDernier);
  preferences.end();
}

void sauvegarderConfigLeds() {
  preferences.begin("ledsconf", false);
  for (int i = 0; i < NUM_LEDS; i++) {
    char keyRole[10], keyColor[10];
    sprintf(keyRole, "r%d", i);
    sprintf(keyColor, "c%d", i);
    preferences.putUChar(keyRole, roleLeds[i]);
    preferences.putUInt(keyColor, couleurLeds[i]);
    char keyBlink[10];
    sprintf(keyBlink, "b%d", i);
    preferences.putBool(keyBlink, clignoteLeds[i]);
  }
  preferences.putUInt("ver", 3);
  preferences.end();
}

void sauvegarderRecords() {
  if (modeDemo) return;      // records fictifs en démo : jamais enregistrés
  preferences.begin("records", false);
  preferences.putFloat("b0100", meilleur0100);
  preferences.putFloat("vmax", vitesseMaxRecord);
  preferences.putFloat("glat", gLatMax);
  preferences.putFloat("gacc", gAccMax);
  preferences.putFloat("gfrein", gFreinMax);
  preferences.end();
  recordsModifies = false;
  derniereSauvRecordsMs = millis();
}

void effacerRecords() {          // remet à zéro le chrono 0-100 et tous les records
  meilleur0100 = 0.0f; vitesseMaxRecord = 0.0f; gLatMax = 0.0f; gAccMax = 0.0f; gFreinMax = 0.0f;
  chronoDuree = 0.0f; chronoRecord = false; chronoEtat = CH_ATTENTE;
  recordsModifies = true;
  sauvegarderRecords();
}

void mettreAJourOdometre() {
  static unsigned long arretDepuis = 0;
  unsigned long maintenant = millis();
  unsigned long dt = maintenant - dernierTempsOdo;
  if (dt < 1000) return;
  dernierTempsOdo = maintenant;
  if (dt > 5000) dt = 5000;
  if (kmEnregistre < 0.0) kmEnregistre = kilometrageTotal;

  if (vitesseGpsKmph > 2.0f) {
    double d = vitesseGpsKmph * (dt / 3600000.0);      // durée réellement écoulée
    kilometrageTotal += d;
    tripPartiel += d;
    arretDepuis = maintenant;
    if (kilometrageTotal - kmEnregistre >= 1.0) sauvegarderOdometre();
  } else if (kilometrageTotal - kmEnregistre > 0.02 && maintenant - arretDepuis > 2000) {
    sauvegarderOdometre();                             // à l'arrêt : rien n'est perdu si on coupe le contact
  }
}

// ==========================================
// JOURNAL DE TRAJETS (mémoire interne, système de fichiers LittleFS)
// ==========================================
const char* FICHIER_JOURNAL = "/trajets.csv";
const char* ENTETE_JOURNAL = "date;debut;duree_min;distance_km;vmax_kmh;vmoy_kmh;eau_max_C;essence_debut_pct;essence_fin_pct";
bool fsOk = false;

void initialiserJournal() {
  fsOk = LittleFS.begin(true);       // true = formate la mémoire au premier démarrage
}

// Garde les 60 derniers trajets quand le fichier devient trop gros
void limiterJournal() {
  fs::File f = LittleFS.open(FICHIER_JOURNAL, "r");
  if (!f) return;
  if (f.size() < 12000) { f.close(); return; }
  String lignes[60];
  int total = 0;
  while (f.available()) {
    String l = f.readStringUntil('\n');
    l.trim();
    if (l.length() < 5 || l.startsWith("date")) continue;
    lignes[total % 60] = l;
    total++;
  }
  f.close();
  fs::File g = LittleFS.open(FICHIER_JOURNAL, "w");
  if (!g) return;
  g.print(String(ENTETE_JOURNAL) + "\n");
  int nb = (total < 60) ? total : 60;
  int debut = total - nb;
  for (int k = 0; k < nb; k++) g.print(lignes[(debut + k) % 60] + "\n");
  g.close();
}

void ajouterLigneJournal(const String &ligne) {
  if (!fsOk) return;
  bool existe = LittleFS.exists(FICHIER_JOURNAL);
  fs::File f = LittleFS.open(FICHIER_JOURNAL, "a");
  if (!f) return;
  if (!existe) f.print(String(ENTETE_JOURNAL) + "\n");
  f.print(ligne + "\n");
  f.close();
  limiterJournal();
}

// Tableau HTML des 8 derniers trajets
String journalHtml() {
  if (!fsOk || !LittleFS.exists(FICHIER_JOURNAL)) return "<p>Aucun trajet enregistre.</p>";
  fs::File f = LittleFS.open(FICHIER_JOURNAL, "r");
  if (!f) return "<p>Journal illisible.</p>";
  String derniers[8];
  int total = 0;
  while (f.available()) {
    String l = f.readStringUntil('\n');
    l.trim();
    if (l.length() < 5 || l.startsWith("date")) continue;
    derniers[total % 8] = l;
    total++;
  }
  f.close();
  if (total == 0) return "<p>Aucun trajet enregistre.</p>";

  String html = "<p class='note'>" + String(total) + " trajet(s) dans le journal. Les 8 derniers :</p>";
  html += "<table style='font-size:12px;width:100%;text-align:center;'><tr style='color:#aaa;'><td>Date</td><td>Debut</td><td>Min</td><td>Km</td><td>Vmax</td><td>Vmoy</td><td>Eau</td></tr>";
  int nb = (total < 8) ? total : 8;
  for (int k = 0; k < nb; k++) {
    String l = derniers[(total - 1 - k) % 8];
    html += "<tr>";
    int pos = 0;
    for (int c = 0; c < 7; c++) {
      int idx = l.indexOf(';', pos);
      String champ = (idx < 0) ? l.substring(pos) : l.substring(pos, idx);
      html += "<td>" + champ + "</td>";
      if (idx < 0) break;
      pos = idx + 1;
    }
    html += "</tr>";
  }
  html += "</table>";
  return html;
}

void handleTrips() {
  if (fsOk && LittleFS.exists(FICHIER_JOURNAL)) {
    fs::File f = LittleFS.open(FICHIER_JOURNAL, "r");
    server.streamFile(f, "text/csv");
    f.close();
  } else {
    server.send(404, "text/plain", "Aucun trajet enregistre.");
  }
}

// ==========================================
// STYLE COMMUN DES PAGES WEB
// ==========================================
const char CSS_WEB[] PROGMEM = R"css(
:root{--bg:#14161a;--card:#1e2127;--card2:#262a32;--line:#323843;--txt:#eceef2;--mut:#98a1b0;--acc:#e0463c;--ok:#2fb36a;--blue:#3b8de0;--vio:#8a5cd6}
*{box-sizing:border-box}
body{margin:0;background:var(--bg);color:var(--txt);font-family:system-ui,-apple-system,"Segoe UI",Roboto,Arial,sans-serif;line-height:1.45;-webkit-text-size-adjust:100%}
header{background:linear-gradient(135deg,#2b0f0d,#14161a 70%);border-bottom:2px solid var(--acc);padding:22px 16px 16px;text-align:center}
header h1{margin:0;font-size:24px;letter-spacing:.5px}header p{margin:4px 0 0;color:var(--mut);font-size:13px}
nav{display:flex;gap:8px;overflow-x:auto;padding:10px 12px;background:var(--bg);position:sticky;top:0;z-index:5;border-bottom:1px solid var(--line);scrollbar-width:none}
nav a{flex:none;color:var(--txt);text-decoration:none;font-size:13px;background:var(--card2);padding:6px 12px;border-radius:99px;border:1px solid var(--line)}
main{max-width:640px;margin:0 auto;padding:12px 14px 90px}
.card{background:var(--card);border:1px solid var(--line);border-radius:14px;padding:16px;margin:14px 0;box-shadow:0 2px 10px rgba(0,0,0,.25)}
h2{margin:18px 0 6px;font-size:20px}
h3{margin:0 0 10px;font-size:16px;color:#fff;border-left:4px solid var(--acc);padding-left:10px}
p{margin:8px 0}b{color:#fff}
small,.note{color:var(--mut);font-size:12px}
a{color:#6db3ff}
.btn,button,input[type=submit]{display:inline-block;background:var(--blue);color:#fff;border:0;border-radius:10px;padding:10px 16px;font-size:14px;font-weight:600;text-decoration:none;cursor:pointer;margin:4px 6px 4px 0}
.btn.btn-red{background:#c9372d}.btn.btn-green{background:var(--ok)}.btn.btn-violet{background:var(--vio)}.btn.btn-ghost{background:var(--card2);border:1px solid var(--line)}
.btn:active,button:active{transform:scale(.97)}
label{display:block;margin:14px 0 5px;color:var(--mut);font-size:13px}
input[type=text],input[type=number],select,input[type=file]{width:100%;padding:10px 12px;background:var(--card2);color:var(--txt);border:1px solid var(--line);border-radius:10px;font-size:15px}
input[type=text]:focus,select:focus{outline:2px solid var(--acc);border-color:var(--acc)}
input[type=color]{width:44px;height:38px;padding:2px;background:var(--card2);border:1px solid var(--line);border-radius:8px}
form br{display:none}
table{width:100%;border-collapse:collapse;font-size:14px}th,td{padding:6px 4px;text-align:left;border-bottom:1px solid var(--line)}
td input[type=text]{width:86px;padding:8px}td button{margin:0;padding:7px 10px;font-size:13px}
.led-row{background:var(--card2);padding:8px 10px;margin:6px 0;border-radius:10px;display:flex;flex-wrap:wrap;align-items:center;gap:8px}
.led-row span{font-weight:600;min-width:52px}.led-row select{width:auto;flex:1;min-width:130px;padding:7px}
.led-row label{display:inline;margin:0;color:var(--txt)}.led-row button{margin:0;padding:7px 10px;font-size:13px}
.led-row input[type=checkbox]{width:18px;height:18px;vertical-align:middle}
.savebar{position:fixed;left:0;right:0;bottom:0;background:rgba(20,22,26,.92);backdrop-filter:blur(6px);padding:10px;text-align:center;border-top:1px solid var(--line);z-index:6}
.savebar .btn,.savebar input{width:92%;max-width:560px;font-size:16px;margin:0}
.msg{text-align:center;padding:40px 16px}.msg h2{margin-top:10px}
.live{display:flex;gap:10px;flex-wrap:wrap}.live div{flex:1;min-width:120px;background:var(--card2);border-radius:10px;padding:10px;text-align:center}
.live big{display:block;font-size:22px;font-weight:700;color:#fff}
)css";

String enteteWeb(const String& titre, const String& sousTitre, const String& extraHead = "", const String& nav = "") {
  String h = "<!DOCTYPE html><html lang='fr'><head><meta charset='UTF-8'><meta name='viewport' content='width=device-width,initial-scale=1'>";
  h += "<meta name='theme-color' content='#14161a'><title>" + titre + "</title><style>";
  h += FPSTR(CSS_WEB);
  h += "</style>" + extraHead + "</head><body><header><h1>" + titre + "</h1><p>" + sousTitre + "</p></header>";
  if (nav.length()) h += "<nav>" + nav + "</nav>";
  h += "<main>";
  return h;
}

String pageMessage(const String& titre, const String& texte = "", bool succes = true) {
  String h = enteteWeb("Austin Mini", "Dashboard");
  h += "<div class='card msg'><div style='font-size:42px'>" + String(succes ? "&#10003;" : "&#9888;") + "</div><h2>" + titre + "</h2>";
  if (texte.length()) h += "<p>" + texte + "</p>";
  h += "<a class='btn' href='/'>Retour au Dashboard</a></div></main></body></html>";
  return h;
}

void handleTripsClear() {
  if (fsOk) LittleFS.remove(FICHIER_JOURNAL);
  server.send(200, "text/html", pageMessage("Journal efface"));
}

// ==========================================
// SERVEUR WEB DE CONFIGURATION
// ==========================================
// Envoie la page au fur et à mesure : évite une chaîne de 40 Ko en mémoire
void envoyerMorceau(String &html, size_t mini = 0) {
  if (html.length() == 0 || html.length() < mini) return;
  server.sendContent(html);
  html = "";
}

void handleRoot() {
  String nav = "<a href='#capteurs'>Capteurs</a><a href='#entretien'>Entretien</a><a href='#records'>Records</a><a href='#journal'>Trajets</a><a href='#reglages'>Reglages</a><a href='#maj'>Mise a jour</a>";
  String html = enteteWeb("Austin Mini", "Dashboard digital &middot; configuration",
    "<script>function loc(i){var c=document.getElementsByName('c_'+i)[0].value.substring(1);fetch('/locate?led='+i+'&c='+c);}</script>", nav);

  server.setContentLength(CONTENT_LENGTH_UNKNOWN);
  server.send(200, "text/html", "");
  envoyerMorceau(html);

  // Mesures en direct
  html += "<div class='card'><h3>Mesures</h3><div class='live'>";
  html += "<div><big>" + String(vBatterie, 1) + " V</big><small>Batterie</small></div>";
  html += "<div><big>" + (tempValide ? String((int)tempEau) : String("--")) + " &deg;C</big><small>Eau</small></div>";
  html += "<div><big>" + (essenceValide ? String((int)niveauEssence) : String("--")) + " %</big><small>Essence</small></div>";
  html += "<div><big>" + String((long)kilometrageTotal) + "</big><small>km total</small></div></div></div>";

  html += "<div class='card'><h3>En roulant</h3><p>Compteur en direct sur le telephone, et couleurs du cadran.</p>";
  html += "<a href='/live' class='btn btn-green'>Compteur en direct</a> <a href='/couleurs' class='btn btn-violet'>Couleurs du cadran</a></div>";
  html += "<div class='card' id='capteurs'><h3>Calibration des capteurs</h3><p>Jauge d'essence, sonde de temperature et tension batterie.</p>";
  html += "<a href='/calib' class='btn btn-violet'>Ouvrir la calibration</a> <a href='/diag' class='btn btn-ghost'>Diagnostic des entrees</a></div>\n";
  // Gyroscope
  html += "<div class='card'><h3>Gyroscope (G-meter)</h3>";
  if (mpuOk) {
    html += "<p>Voiture a l'arret, sur sol plat, puis appuie :</p>";
    html += "<a href='/calibrate' class='btn'>Calibrer le gyroscope</a>";
    html += "<p class='note'>Decalage actuel : X = " + String(offsetX, 3) + " m/s2, Y = " + String(offsetY, 3) + " m/s2</p>";
    html += "<p>Sens des axes (boitier pose dans un autre sens) :</p>";
    html += "<form action='/gyroaxes' method='get'>";
    html += "<label><input type='checkbox' name='sw' value='1'" + String(gyroEchange ? " checked" : "") + "> Echanger lateral et longitudinal</label><br>";
    html += "<label><input type='checkbox' name='il' value='1'" + String(gyroInvLat ? " checked" : "") + "> Inverser le G lateral</label><br>";
    html += "<label><input type='checkbox' name='io' value='1'" + String(gyroInvLong ? " checked" : "") + "> Inverser le G longitudinal</label><br>";
    html += "<button class='btn' type='submit'>Enregistrer</button></form>";
  } else {
    html += "<p style='color:#ff6b61;'>MPU6050 non detecte !</p>";
  }
  html += "</div>";

  envoyerMorceau(html);
  // Journal de trajets
  html += "<div class='card' id='journal'><h3>Journal de trajets</h3>";
  html += journalHtml();
  html += "<br><a href='/trips' class='btn'>Telecharger (CSV)</a> ";
  html += "<a href='/trips_clear' onclick=\"return confirm('Effacer tout le journal ?')\" class='btn btn-red'>Effacer</a></div>";

  envoyerMorceau(html);
  // Entretien
  long kmR = entretienKmRestants();
  html += "<div class='card' id='entretien'><h3>Entretien (vidange)</h3>";
  if (kmR >= 0) html += "<p>Prochaine vidange dans <b>" + String(kmR) + " km</b> (a " + String((long)(entretienKmDernier + entretienIntervalle)) + " km).</p>";
  else html += "<p style='color:#ff6b61;'>Vidange <b>depassee de " + String(-kmR) + " km</b> !</p>";
  html += "<a href='/service' onclick=\"return confirm('Entretien effectue ? Le compteur repart de zero.')\" class='btn btn-green'>Entretien effectue</a></div>";

  envoyerMorceau(html);
  // Records
  html += "<div class='card' id='records'><h3>Records</h3>";
  html += "<p>Meilleur 0-100 km/h : <b>" + (meilleur0100 > 0.0f ? String(meilleur0100, 1) + " s" : String("--")) + "</b><br>";
  html += "Vitesse max : <b>" + String((int)vitesseMaxRecord) + " km/h</b><br>";
  html += "G lateral max : <b>" + String(gLatMax, 2) + "</b> | G accel max : <b>" + String(gAccMax, 2) + "</b> | G freinage max : <b>" + String(gFreinMax, 2) + "</b></p>";
  html += "<a href='/records_reset' onclick=\"return confirm('Remettre les records a zero ?')\" class='btn btn-red'>Remettre a zero</a></div>";

  envoyerMorceau(html);
  // Mise à jour sans fil
  html += "<div class='card' id='maj'><h3>Mise a jour du programme (Wi-Fi)</h3>";
  html += "<p class='note'>Voiture a l'arret uniquement. Choisis le fichier firmware.bin compile (PlatformIO : .pio/build/.../firmware.bin), puis envoie-le. Ne coupe pas le contact pendant l'envoi.</p>";
  html += "<form method='POST' action='/update' enctype='multipart/form-data'><input type='file' name='firmware' accept='.bin'> ";
  html += "<br><input type='submit' value='Mettre a jour'></form></div>";

  html += "<div class='card' id='reglages'><h3>Parametres Generaux, Odometre & Seuils RPM</h3>";
  html += "<form action='/save' method='POST'><input type='hidden' name='odoOrig' value='" + String(kilometrageTotal, 1) + "'>";
  html += "<label>Mode demo (valeurs simulees):</label><select name='demo'><option value='1'" + String(modeDemo ? " selected" : "") + ">Active</option><option value='0'" + String(!modeDemo ? " selected" : "") + ">Desactive</option></select><br><br>";
  html += "<label>Kilometrage Total (km):</label><input type='text' name='odoTotal' value='" + String(kilometrageTotal, 1) + "'><br><br>";
  html += "<label>Intensite LEDs:</label><input type='text' name='ledBright' value='" + String(luminositeLeds) + "'><br><br>";
  html += "<label>RPM Min (Debut):</label><input type='text' name='rpmMin' value='" + String(rpmMinShift) + "'><br><br>";
  html += "<label>Seuil RPM Vert:</label><input type='text' name='rpmVert' value='" + String(rpmSeuilVert) + "'><br><br>";
  html += "<label>Seuil RPM Rouge:</label><input type='text' name='rpmRouge' value='" + String(rpmSeuilRouge) + "'><br><br>";
  html += "<label>Seuil RPM Bleu:</label><input type='text' name='rpmBleu' value='" + String(rpmSeuilBleu) + "'><br><br>";
  html += "<label>RPM Max (Seuil/Max):</label><input type='text' name='rpmMax' value='" + String(seuilRpmMax) + "'><br><br>";

  html += "<label>Impulsions RPM par tour (4 cylindres = 2):</label><input type='text' name='impT' value='" + String(impulsionsParTour) + "'>";
  envoyerMorceau(html);
  html += "<h3>Ecran, alertes et batterie</h3>";
  html += "<label>Luminosite auto (feux):</label><select name='lumAuto'><option value='1'" + String(lumAuto ? " selected" : "") + ">Active</option><option value='0'" + String(!lumAuto ? " selected" : "") + ">Desactivee</option></select><br><br>";
  html += "<label>Mode nuit au coucher du soleil (GPS):</label><select name='lumSol'><option value='1'" + String(lumSoleil ? " selected" : "") + ">Active</option><option value='0'" + String(!lumSoleil ? " selected" : "") + ">Desactive</option></select>";
  html += "<label>Luminosite jour (20-255):</label><input type='text' name='lumJ' value='" + String(lumJour) + "'><br><br>";
  html += "<label>Luminosite nuit (5-255):</label><input type='text' name='lumN' value='" + String(lumNuit) + "'><br><br>";
  html += "<label>Alerte surchauffe (&deg;C):</label><input type='text' name='surch' value='" + String(seuilSurchauffe) + "'><br><br>";
  html += "<label>Moteur froid sous (&deg;C, 0 = desactive):</label><input type='text' name='tFroid' value='" + String(seuilFroid) + "'>";
  html += "<label>Regime max moteur froid (RPM):</label><input type='text' name='rpmFroid' value='" + String(rpmFroid) + "'>";
  html += "<label>Alerte de charge sous (V, 0 = desactivee):</label><input type='text' name='vCharge' value='" + String(seuilCharge, 1) + "'>";
  html += "<label>Contenance du reservoir (L):</label><input type='text' name='resL' value='" + String(reservoirL, 0) + "'>";
  html += "<label>Consommation (L/100 km, affinee automatiquement):</label><input type='hidden' name='consoOrig' value='" + String(consoMoy, 1) + "'><input type='text' name='conso' value='" + String(consoMoy, 1) + "'>";
  html += "<label>Intervalle entretien (km):</label><input type='text' name='entInt' value='" + String(entretienIntervalle) + "'><br><br>";
  html += "<label>Facteur tension batterie:</label><input type='text' name='vbatF' value='" + String(vbatFacteur, 3) + "'><br>";
  html += "<p class='note'>Tension lue : <b>" + String(vBatterie, 2) + " V</b>. Compare avec un multimetre : nouveau facteur = ancien facteur x tension reelle / tension lue.</p>";

  envoyerMorceau(html);
  html += "<h3>Boite de vitesses (calcul du rapport engage)</h3>";
  html += "<label>Rapport 1ere:</label><input type='text' name='g1' value='" + String(ratioBoite[0], 3) + "'><br><br>";
  html += "<label>Rapport 2eme:</label><input type='text' name='g2' value='" + String(ratioBoite[1], 3) + "'><br><br>";
  html += "<label>Rapport 3eme:</label><input type='text' name='g3' value='" + String(ratioBoite[2], 3) + "'><br><br>";
  html += "<label>Rapport 4eme:</label><input type='text' name='g4' value='" + String(ratioBoite[3], 3) + "'><br><br>";
  html += "<label>Rapport de pont:</label><input type='text' name='pont' value='" + String(ratioPont, 3) + "'><br><br>";
  html += "<label>Circonference roue (mm):</label><input type='text' name='circ' value='" + String(circRoueMm) + "'><br><br>";
  html += "<label>Changement de rapport (RPM):</label><input type='text' name='rpmShift' value='" + String(rpmChangement) + "'><br>";
  html += "<p class='note'>Ratio total mesure en ce moment (regime x circonference / vitesse) : <b>" + String(ratioMesure, 2) + "</b><br>";
  html += "Roule sur chaque rapport et compare : 1ere x pont, 2eme x pont, etc.</p>";

  html += "<h3>Configuration Bandeau LEDs (24 LEDs)</h3>";
  html += "<label>Arrivee du fil de donnees (vu du conducteur):</label><select name='ledInv'><option value='1'" + String(ledsInversees ? " selected" : "") + ">Colonne droite</option><option value='0'" + String(!ledsInversees ? " selected" : "") + ">Colonne gauche</option></select>";
  html += "<p class='note'>LED 0-3 : voyants gauche | LED 4-19 : shift light (16) | LED 20-23 : voyants droite</p>";
  for (int i = 0; i < NUM_LEDS; i++) {
    char hexColor[8];
    sprintf(hexColor, "#%06X", couleurLeds[i]);
    
    html += "<div class='led-row'><span>LED " + String(i) + "</span>";
    html += "<select name='r_" + String(i) + "' onfocus='loc(" + String(i) + ")' onchange='loc(" + String(i) + ")'>";
    html += "<option value='0'" + String(roleLeds[i] == 0 ? " selected" : "") + ">Shift Vert</option>";
    html += "<option value='1'" + String(roleLeds[i] == 1 ? " selected" : "") + ">Shift Rouge</option>";
    html += "<option value='2'" + String(roleLeds[i] == 2 ? " selected" : "") + ">Shift Bleu</option>";
    html += "<option value='3'" + String(roleLeds[i] == 3 ? " selected" : "") + ">Cligno Gauche</option>";
    html += "<option value='4'" + String(roleLeds[i] == 4 ? " selected" : "") + ">Cligno Droit</option>";
    html += "<option value='5'" + String(roleLeds[i] == 5 ? " selected" : "") + ">Voyant Temp. eau</option>";
    html += "<option value='6'" + String(roleLeds[i] == 6 ? " selected" : "") + ">Voyant Huile</option>";
    html += "<option value='7'" + String(roleLeds[i] == 7 ? " selected" : "") + ">Voyant WiFi</option>";
    html += "<option value='8'" + String(roleLeds[i] == 8 ? " selected" : "") + ">Feux de croisement</option>";
    html += "<option value='9'" + String(roleLeds[i] == 9 ? " selected" : "") + ">Voyant Essence</option>";
    html += "<option value='11'" + String(roleLeds[i] == 11 ? " selected" : "") + ">Feux de route</option>";
    html += "</select>";
    html += "<input type='color' name='c_" + String(i) + "' value='" + String(hexColor) + "' onchange='loc(" + String(i) + ")'>";
    html += "<button type='button' onclick='loc(" + String(i) + ")'>Reperer</button>";
    html += "<label style='width:auto;'><input type='checkbox' name='b_" + String(i) + "'" + String(clignoteLeds[i] ? " checked" : "") + "> Clignote</label>";
    html += "</div>";
    envoyerMorceau(html, 3000);
  }

  html += "<div class='savebar'><input type='submit' class='btn btn-red' value='Enregistrer tout'></div></form></div></main></body></html>";
  envoyerMorceau(html);
  server.sendContent("");          // fin de la page
}

void handleSave() {
  if (server.hasArg("ledBright")) {
    bool etaitDemo = modeDemo;
    if (server.hasArg("demo")) modeDemo = (server.arg("demo") == "1");
    if (etaitDemo && !modeDemo) sortirModeDemo();
    // Kilométrage : seulement s'il a été modifié à la main (sinon une page restée ouverte effacerait les km roulés).
    // En démo, le kilométrage affiché est fictif : on n'y touche pas.
    if (server.hasArg("odoTotal") && !etaitDemo && server.arg("odoTotal") != server.arg("odoOrig")) {
      double nouveau = server.arg("odoTotal").toDouble();
      if (nouveau >= 0.0 && nouveau < 1000000.0) {
        entretienKmDernier += nouveau - kilometrageTotal;   // les km restants avant vidange ne changent pas
        kilometrageTotal = nouveau;
      }
    }
    if (server.hasArg("ledInv")) ledsInversees = (server.arg("ledInv") == "1");
    luminositeLeds = constrain(server.arg("ledBright").toInt(), 10, 255);
    rpmMinShift = constrain(server.arg("rpmMin").toInt(), 0, 10000);
    rpmSeuilVert = constrain(server.arg("rpmVert").toInt(), 0, 10000);
    rpmSeuilRouge = constrain(server.arg("rpmRouge").toInt(), 0, 10000);
    rpmSeuilBleu = constrain(server.arg("rpmBleu").toInt(), 0, 10000);
    seuilRpmMax = constrain(server.arg("rpmMax").toInt(), 3000, 10000);
    if (server.hasArg("impT")) impulsionsParTour = constrain(server.arg("impT").toInt(), 1, 8);

    if (server.hasArg("surch")) {
      lumAuto = (server.arg("lumAuto") == "1");
      lumJour = constrain(server.arg("lumJ").toInt(), 20, 255);
      lumNuit = constrain(server.arg("lumN").toInt(), 5, 255);
      seuilSurchauffe = constrain(server.arg("surch").toInt(), 80, 130);
      vbatFacteur = constrain(server.arg("vbatF").toFloat(), 1.0f, 20.0f);
      if (server.hasArg("tFroid")) {
        lumSoleil = (server.arg("lumSol") == "1");
        if (!lumSoleil) soleilCouche = false;
        seuilFroid = constrain(server.arg("tFroid").toInt(), 0, 90);
        rpmFroid = constrain(server.arg("rpmFroid").toInt(), 2000, 6000);
        seuilCharge = constrain(server.arg("vCharge").toFloat(), 0.0f, 14.0f);
        reservoirL = constrain(server.arg("resL").toFloat(), 15.0f, 80.0f);
        if (server.arg("conso") != server.arg("consoOrig")) {
          consoMoy = constrain(server.arg("conso").toFloat(), 3.0f, 20.0f);
          sauvegarderConso();
        }
      }
      if (server.hasArg("entInt")) entretienIntervalle = constrain(server.arg("entInt").toInt(), 500, 30000);
    }

    if (server.hasArg("g1")) {
      const char* noms[4] = {"g1", "g2", "g3", "g4"};
      for (int k = 0; k < 4; k++) {
        ratioBoite[k] = constrain(server.arg(noms[k]).toFloat(), 0.5f, 6.0f);
      }
      ratioPont = constrain(server.arg("pont").toFloat(), 2.0f, 6.0f);
      circRoueMm = constrain(server.arg("circ").toInt(), 1200, 2200);
      rpmChangement = constrain(server.arg("rpmShift").toInt(), 2000, 9000);
    }
    
    sauvegarderOdometre();
    sauvegarderConfigGenerale();

    for (int i = 0; i < NUM_LEDS; i++) {
      String argRoleName = "r_" + String(i);
      String argColorName = "c_" + String(i);
      clignoteLeds[i] = server.hasArg("b_" + String(i));

      if (server.hasArg(argRoleName)) {
        roleLeds[i] = server.arg(argRoleName).toInt();
      }
      if (server.hasArg(argColorName)) {
        String hexStr = server.arg(argColorName);
        hexStr.replace("#", "");
        couleurLeds[i] = strtoul(hexStr.c_str(), NULL, 16);
      }
    }
    sauvegarderConfigLeds();

    server.send(200, "text/html", pageMessage("Parametres enregistres", "Parametres, odometre et LEDs sauvegardes."));
    return;
  }
  server.send(400, "text/html", pageMessage("Erreur de parametre", "", false));
}

// Calibration du gyroscope : moyenne de 100 mesures, voiture à l'arrêt sur sol plat
void calibrerGyro() {
  if (!mpuOk) return;
  float sx = 0.0f, sy = 0.0f;
  int n = 0;
  for (int k = 0; k < 100; k++) {
    sensors_event_t a, g, t;
    if (mpu.getEvent(&a, &g, &t)) {
      sx += a.acceleration.x;
      sy += a.acceleration.y;
      n++;
    }
    delay(5);
  }
  if (n > 0) {
    offsetX = sx / n;
    offsetY = sy / n;
    sauvegarderConfigGenerale();
  }
}

void handleCalibrate() {
  if (mpuOk) {
    calibrerGyro();
    server.send(200, "text/html", pageMessage("Gyroscope calibre", "Decalage X = " + String(offsetX, 3) + " m/s2, Y = " + String(offsetY, 3) + " m/s2"));
  } else {
    server.send(200, "text/html", pageMessage("MPU6050 non detecte", "", false));
  }
}

void handleGyroAxes() {
  gyroEchange = server.hasArg("sw");
  gyroInvLat = server.hasArg("il");
  gyroInvLong = server.hasArg("io");
  sauvegarderConfigGenerale();
  server.send(200, "text/html", pageMessage("Axes enregistres", String("Echange : ") + (gyroEchange ? "oui" : "non") + " | Lateral inverse : " + (gyroInvLat ? "oui" : "non") + " | Longitudinal inverse : " + (gyroInvLong ? "oui" : "non")));
}

// ---- Calibration des capteurs (page /calib) ----
void handleCalibLive() {
  String j = "{\"fuel\":" + String(analogReadMilliVolts(PIN_FUEL)) + ",\"temp\":" + String(analogReadMilliVolts(PIN_TEMP));
  j += ",\"vbat\":" + String(vBatterie, 2) + ",\"fuelPct\":" + String(niveauEssence, 0) + ",\"tempC\":" + String(tempEau, 0) + "}";
  server.send(200, "application/json", j);
}

void handleCalib() {
  // Enregistrement
  if (server.hasArg("save")) {
    for (int i = 0; i < 3; i++) {
      fuelMv[i]  = constrain(server.arg("fm" + String(i)).toFloat(), 0.0f, 3300.0f);
      fuelPct[i] = constrain(server.arg("fp" + String(i)).toFloat(), 0.0f, 100.0f);
      tempMv[i]  = constrain(server.arg("tm" + String(i)).toFloat(), 0.0f, 3300.0f);
      tempDeg[i] = constrain(server.arg("td" + String(i)).toFloat(), -20.0f, 200.0f);
    }
    if (server.hasArg("vreel") && server.arg("vreel").toFloat() > 5.0f && vBatterie > 1.0f) {
      vbatFacteur = constrain(vbatFacteur * server.arg("vreel").toFloat() / vBatterie, 1.0f, 20.0f);
      vBatterie = server.arg("vreel").toFloat();
      sauvegarderConfigGenerale();
    }
    sauvegarderCalibration();
  }
  if (server.hasArg("reset")) {
    const float d0[3] = {0.0f, 1650.0f, 3300.0f};
    const float p0[3] = {0.0f, 50.0f, 100.0f};
    const float t0[3] = {0.0f, 60.0f, 120.0f};
    for (int i = 0; i < 3; i++) { fuelMv[i] = d0[i]; fuelPct[i] = p0[i]; tempMv[i] = d0[i]; tempDeg[i] = t0[i]; }
    sauvegarderCalibration();
  }

  String h = enteteWeb("Calibration", "Jauge d'essence &middot; temperature &middot; batterie");
  h += "<p class='note'>Place le capteur dans l'etat voulu, clique sur Capturer pour relever la tension, saisis la valeur reelle correspondante, puis enregistre. Les 3 points sont tries automatiquement.</p>";
  h += "<form method='GET' action='/calib'><input type='hidden' name='save' value='1'>";

  h += "<div class='card'><h3>Jauge d'essence</h3><p>Tension lue : <b id='lf'>--</b> mV &rarr; affiche <b id='lfp'>--</b> %</p><table>";
  const char* nomF[3] = {"Reservoir vide", "Demi", "Plein"};
  for (int i = 0; i < 3; i++) {
    h += "<tr><td>" + String(nomF[i]) + "</td><td><input type='text' name='fm" + String(i) + "' id='fm" + String(i) + "' value='" + String(fuelMv[i], 0) + "'> mV</td>";
    h += "<td><button type='button' onclick=\"cap('fm" + String(i) + "','fuel')\">Capturer</button></td>";
    h += "<td><input type='text' name='fp" + String(i) + "' value='" + String(fuelPct[i], 0) + "'> %</td></tr>";
  }
  h += "</table></div>";

  h += "<div class='card'><h3>Sonde de temperature d'eau</h3><p>Tension lue : <b id='lt'>--</b> mV &rarr; affiche <b id='ltc'>--</b> &deg;C</p><table>";
  const char* nomT[3] = {"Froid", "Chaud (thermometre)", "Tres chaud"};
  for (int i = 0; i < 3; i++) {
    h += "<tr><td>" + String(nomT[i]) + "</td><td><input type='text' name='tm" + String(i) + "' id='tm" + String(i) + "' value='" + String(tempMv[i], 0) + "'> mV</td>";
    h += "<td><button type='button' onclick=\"cap('tm" + String(i) + "','temp')\">Capturer</button></td>";
    h += "<td><input type='text' name='td" + String(i) + "' value='" + String(tempDeg[i], 0) + "'> &deg;C</td></tr>";
  }
  h += "</table><p class='note'>Une temperature de reference : moteur froid = temperature ambiante, puis un thermometre infrarouge ou la jauge d'origine a chaud.</p></div>";

  h += "<div class='card'><h3>Tension batterie</h3><p>Tension lue : <b id='lv'>" + String(vBatterie, 2) + "</b> V (facteur " + String(vbatFacteur, 3) + ")</p>";
  h += "<label>Tension reelle au multimetre (V) : </label><input type='text' name='vreel' placeholder='ex. 12.6'>";
  h += "<p class='note'>Laisse vide pour ne pas changer. Le facteur est recalcule automatiquement.</p></div>";

  h += "<input type='submit' class='btn btn-green' value='Enregistrer'> ";
  h += "<a href='/calib?reset=1' onclick=\"return confirm('Revenir aux valeurs par defaut ?')\" class='btn btn-ghost'>Valeurs par defaut</a> ";
  h += "<a href='/' class='btn btn-ghost'>Retour</a></form>";
  h += "<script>var L={};function upd(){fetch('/calib_live').then(r=>r.json()).then(d=>{L=d;lf.textContent=d.fuel;lfp.textContent=d.fuelPct;lt.textContent=d.temp;ltc.textContent=d.tempC;lv.textContent=d.vbat;});}";
  h += "function cap(id,k){document.getElementById(id).value=L[k];}setInterval(upd,1000);upd();</script></main></body></html>";
  server.send(200, "text/html", h);
}

// ---- Compteur en direct sur le téléphone (page /live) ----
void handleLiveJson() {
  char b[420];
  const char* al = alerteHuileActive || (etatAlerteHuile && !moteurCoupe) ? "PRESSION D'HUILE"
                 : (tempValide && tempEau > seuilSurchauffe) ? "SURCHAUFFE MOTEUR"
                 : defautCharge ? "DEFAUT DE CHARGE" : "";
  snprintf(b, sizeof(b),
           "{\"rpm\":%d,\"max\":%d,\"red\":%d,\"v\":%d,\"g\":%d,\"t\":%d,\"f\":%d,\"a\":%d,\"vb\":%.1f,"
           "\"gl\":%.2f,\"ga\":%.2f,\"trip\":%.1f,\"odo\":%ld,\"froid\":%d,\"off\":%d,\"cg\":%d,\"cd\":%d,\"fx\":%d,\"rt\":%d,\"al\":\"%s\"}",
           (int)rpmBrut, seuilRpmMax, moteurFroid ? rpmFroid : rpmChangement, (int)(vitesseGpsKmph + 0.5f), rapportEngage,
           tempValide ? (int)tempEau : -99, essenceValide ? constrain((int)niveauEssence, 0, 100) : -1, autonomieKm, vBatterie,
           gLat, gLong, tripPartiel, (long)kilometrageTotal, moteurFroid ? 1 : 0, moteurCoupe ? 1 : 0,
           clignotantGauche ? 1 : 0, clignotantDroit ? 1 : 0, feuxActifs ? 1 : 0, pleinsPharesActifs ? 1 : 0, al);
  server.sendHeader("Cache-Control", "no-store");
  server.send(200, "application/json", b);
}

const char PAGE_LIVE[] PROGMEM = R"html(<!DOCTYPE html><html lang="fr"><head><meta charset="UTF-8">
<meta name="viewport" content="width=device-width,initial-scale=1"><meta name="theme-color" content="#0b0c0e"><title>Mini en direct</title><style>
*{box-sizing:border-box}body{margin:0;background:#0b0c0e;color:#f3efe4;font-family:system-ui,Roboto,Arial,sans-serif;font-variant-numeric:tabular-nums}
main{max-width:560px;margin:0 auto;padding:12px 14px}
#al{display:none;background:#d3271c;color:#fff;font-weight:700;text-align:center;padding:12px;border-radius:8px;margin-bottom:10px}
#bar{height:34px;background:#1d2025;border-radius:6px;position:relative;overflow:hidden}#fill{height:100%;width:0;background:#3fb56d;transition:width .2s linear}
#lim{position:absolute;top:0;bottom:0;width:3px;background:#ff4a3d}
.rp{display:flex;justify-content:space-between;color:#a9a89f;font-size:15px;margin:6px 2px}
.big{display:flex;align-items:center;justify-content:space-between;margin:8px 0}
#v{font-size:112px;font-weight:700;line-height:1}#g{font-size:84px;font-weight:700;line-height:1;color:#e9c987}
.u{color:#a9a89f;font-size:15px}.ind{display:flex;gap:8px;margin:8px 0 14px}.ind span{flex:1;text-align:center;padding:8px 2px;border-radius:6px;background:#1d2025;color:#777;font-size:14px}
.gr{display:grid;grid-template-columns:1fr 1fr;gap:1px;background:#2a2e35}.gr div{background:#0b0c0e;padding:12px 6px}.gr b{display:block;font-size:30px}
a{color:#a9a89f;display:inline-block;padding:14px 0}</style></head><body><main>
<div id="al"></div><div id="bar"><div id="fill"></div><div id="lim"></div></div>
<div class="rp"><span><b id="rpm">0</b> tr/min</span><span id="et"></span></div>
<div class="big"><div><span id="v">0</span> <span class="u">km/h</span></div><div style="text-align:center"><div id="g">N</div><span class="u">rapport</span></div></div>
<div class="ind"><span id="cg">Gauche</span><span id="fx">Feux</span><span id="rt">Route</span><span id="cd">Droite</span></div>
<div class="gr"><div><span class="u">Eau</span><b id="t">--</b></div><div><span class="u">Batterie</span><b id="vb">--</b></div>
<div><span class="u">Essence</span><b id="f">--</b></div><div><span class="u">Autonomie</span><b id="a">--</b></div>
<div><span class="u">G lateral / accel</span><b id="gg">--</b></div><div><span class="u">Trajet</span><b id="tr">--</b></div></div>
<a href="/">Reglages</a></main><script>
var $=function(i){return document.getElementById(i)},ko=0;
function on(i,v,c){var e=$(i);e.style.background=v?c:'';e.style.color=v?'#000':''}
function u(){var c=new AbortController(),k=setTimeout(function(){c.abort()},2500);
fetch('/live.json',{signal:c.signal}).then(function(r){return r.json()}).then(function(d){ko=0;
var p=function(x){return Math.min(100,100*x/d.max)};$('fill').style.width=p(d.rpm)+'%';$('fill').style.background=d.rpm>=d.red?'#ff4a3d':(d.froid?'#4aa3ff':'#3fb56d');$('lim').style.left=p(d.red)+'%';
$('rpm').textContent=d.rpm;$('et').textContent=d.off?'Moteur arrete':(d.froid?'Moteur froid : max '+d.red:'');$('v').textContent=d.v;$('g').textContent=d.g||'N';
$('t').textContent=d.t>-99?d.t+' °C':'--';$('vb').textContent=d.vb.toFixed(1)+' V';$('f').textContent=d.f<0?'--':d.f+' %';$('a').textContent=d.a<0?'--':'~'+d.a+' km';
$('gg').textContent=d.gl.toFixed(1)+' / '+d.ga.toFixed(1);$('tr').textContent=d.trip.toFixed(1)+' km';
on('cg',d.cg,'#ffa733');on('cd',d.cd,'#ffa733');on('fx',d.fx,'#3fb56d');on('rt',d.rt,'#4aa3ff');$('al').textContent=d.al;$('al').style.display=d.al?'block':'none';
}).catch(function(){if(++ko>2){$('al').textContent='Connexion perdue';$('al').style.display='block'}}).finally(function(){clearTimeout(k);setTimeout(u,250)})}
u();</script></body></html>)html";

void handleLive() { server.send_P(200, "text/html", PAGE_LIVE); }

// ---- Couleurs du cadran (page /couleurs) ----
int luminance(uint32_t c) { return (int)(((c >> 16) & 255) * 30 + ((c >> 8) & 255) * 59 + (c & 255) * 11) / 100; }

void handleCouleurs() {
  if (server.hasArg("c0")) {
    uint32_t c[4];
    for (int i = 0; i < 4; i++) {
      String h = server.arg("c" + String(i));
      h.replace("#", "");
      c[i] = strtoul(h.c_str(), NULL, 16) & 0xFFFFFF;
    }
    if (abs(luminance(c[0]) - luminance(c[1])) < 70) {
      server.send(200, "text/html", pageMessage("Couleurs trop proches", "Les chiffres seraient illisibles sur ce fond. Rien n'a ete change.", false));
      return;
    }
    for (int i = 0; i < 4; i++) couleursCadran[i] = c[i];
    sauvegarderConfigGenerale();
    appliquerCouleurs();
    dernierePageAffichee = -1;                       // redessine l'écran tout de suite
  }
  const char* noms[4] = {"Fond du cadran", "Chiffres et graduations", "Aiguille du compte-tours", "Anneau"};
  String h = enteteWeb("Couleurs du cadran", "Page 1 du dashboard");
  h += "<div class='card' style='text-align:center'><svg viewBox='0 0 200 200' width='220' role='img' aria-label='Apercu'><circle id='an' cx='100' cy='100' r='97'/><circle id='fo' cx='100' cy='100' r='90'/><g id='gr' stroke-width='3'></g><g id='tx' font-family='monospace' font-weight='bold' text-anchor='middle'></g><polygon id='ai' points='96,102 104,98 158,36'/></svg></div>";
  h += "<div class='card'><h3>Themes</h3><div id='th'></div></div><form action='/couleurs' method='GET'><div class='card'><h3>Couleurs</h3>";
  for (int i = 0; i < 4; i++) {
    char v[8];
    snprintf(v, sizeof(v), "#%06lX", (unsigned long)couleursCadran[i]);
    h += "<label for='c" + String(i) + "'>" + String(noms[i]) + "</label><input type='color' id='c" + String(i) + "' name='c" + String(i) + "' value='" + String(v) + "' oninput='ap()'>";
  }
  h += "</div><input type='submit' class='btn btn-green' value='Appliquer'> <a href='/' class='btn btn-ghost'>Retour</a></form>";
  h += R"js(<script>var $=function(i){return document.getElementById(i)},T={'Smiths creme':['#F1E0BC','#101010','#FF0000','#C6C3C6'],'Noir classique':['#101010','#F5F5F5','#FF3020','#C6C3C6'],'Blanc sport':['#F5F5F5','#101010','#FF0000','#404040'],'Vert anglais':['#0B3B24','#F1E0BC','#FFB020','#C8A860'],'Bleu nuit':['#0A1C3A','#E8F0FF','#FF7A20','#8FA3C0']};
function ap(){var c=[0,1,2,3].map(function(i){return $('c'+i).value});$('fo').style.fill=c[0];$('an').style.fill=c[3];$('ai').style.fill=c[2];$('gr').style.stroke=c[1];$('tx').style.fill=c[1]}
var g='',t='';for(var k=0;k<=8;k++){var a=(135+k*33.75)*Math.PI/180,x=Math.cos(a),y=Math.sin(a);g+='<line x1="'+(100+86*x)+'" y1="'+(100+86*y)+'" x2="'+(100+76*x)+'" y2="'+(100+76*y)+'"/>';t+='<text font-size="15" x="'+(100+63*x)+'" y="'+(105+63*y)+'">'+k+'</text>'}
$('gr').innerHTML=g;$('tx').innerHTML=t+'<text x="100" y="150" font-size="24">90</text>';
Object.keys(T).forEach(function(n){var b=document.createElement('button');b.type='button';b.className='btn btn-ghost';b.textContent=n;b.onclick=function(){T[n].forEach(function(v,i){$('c'+i).value=v.toLowerCase()});ap()};$('th').appendChild(b)});ap();</script></main></body></html>)js";
  server.send(200, "text/html", h);
}

// ---- Diagnostic des entrées (page /diag) : pour vérifier le câblage sur table ----
const uint8_t DIAG_PINS[5] = {PIN_OIL, PIN_IND_L, PIN_IND_R, PIN_LIGHTS, PIN_HIGH_BEAM};
const char* DIAG_NOMS[5] = {"Pression d'huile basse", "Clignotant gauche", "Clignotant droit", "Feux de croisement", "Feux de route"};

bool entreeActive(uint8_t n) {
  bool bas = (digitalRead(DIAG_PINS[n]) == LOW);
  return bas != (((entreesInversees >> n) & 1) != 0);
}

void handleDiagLive() {
  String j = "{\"rpm\":" + String((int)rpmBrut) + ",\"imp\":" + String((unsigned long)rpmImpulsions);
  j += ",\"in\":[";
  for (int i = 0; i < 5; i++) j += String(i ? "," : "") + (entreeActive(i) ? "1" : "0");
  j += "],\"fuel\":" + String((int)analogReadMilliVolts(PIN_FUEL)) + ",\"temp\":" + String((int)analogReadMilliVolts(PIN_TEMP));
  j += ",\"vbat\":" + String(vBatterie, 2);
  j += ",\"gps\":" + String(gpsOk ? 1 : 0) + ",\"sat\":" + String((int)gps.satellites.value());
  j += ",\"fix\":" + String((gps.location.isValid() && gps.location.age() < 3000) ? 1 : 0);
  j += ",\"kmh\":" + String(vitesseGpsKmph, 1);
  j += ",\"mpu\":" + String(mpuOk ? 1 : 0) + ",\"glat\":" + String(gLat, 2) + ",\"glon\":" + String(gLong, 2) + "}";
  server.send(200, "application/json", j);
}

void handleDiag() {
  if (server.hasArg("save")) {
    uint8_t m = 0;
    for (int i = 0; i < 5; i++) if (server.hasArg("i" + String(i))) m |= (1 << i);
    entreesInversees = m;
    sauvegarderConfigGenerale();
  }
  String h = enteteWeb("Diagnostic", "Etat des entrees en direct");
  if (modeDemo) h += "<div class='card'><b>Mode demo actif</b> : regime, vitesse, batterie et G sont simules. Desactive-le pour tester. Les entrees et les mV ci-dessous sont reels.</div>";
  h += "<form action='/diag' method='GET'><input type='hidden' name='save' value='1'><div class='card'><h3>Entrees 12 V</h3><table><tr><th>Signal</th><th>Etat</th><th>Inverser</th></tr>";
  for (int i = 0; i < 5; i++) {
    h += "<tr><td>" + String(DIAG_NOMS[i]) + "<br><small>GPIO " + String((int)DIAG_PINS[i]) + "</small></td><td><b id='e" + String(i) + "'>--</b></td>";
    h += "<td><input type='checkbox' name='i" + String(i) + "'" + String(((entreesInversees >> i) & 1) ? " checked" : "") + "></td></tr>";
  }
  h += "</table><p class='note'>Actionne chaque commande : l'etat doit passer a ACTIF. Si c'est l'inverse, coche Inverser. Huile : ACTIF contact mis moteur arrete, eteint moteur tournant.</p>";
  h += "<input type='submit' value='Enregistrer'></div></form>";
  h += "<div class='card'><h3>Mesures</h3><table>";
  h += "<tr><td>Regime</td><td><b id='rpm'></b> tr/min</td></tr><tr><td>Impulsions recues</td><td id='imp'></td></tr>";
  h += "<tr><td>Essence</td><td><span id='fuel'></span> mV</td></tr><tr><td>Temperature</td><td><span id='temp'></span> mV</td></tr>";
  h += "<tr><td>Batterie</td><td><span id='vbat'></span> V</td></tr><tr><td>GPS</td><td id='g'></td></tr>";
  h += "<tr><td>Accelerometre</td><td id='m'></td></tr></table><a href='/' class='btn btn-ghost'>Retour</a></div>";
  h += "<script>function $(i){return document.getElementById(i)}function u(){fetch('/diag_live').then(r=>r.json()).then(d=>{";
  h += "d.in.forEach((v,i)=>{$('e'+i).textContent=v?'ACTIF':'eteint';$('e'+i).style.color=v?'#2fb36a':'#98a1b0'});";
  h += "['rpm','imp','fuel','temp','vbat'].forEach(k=>$(k).textContent=d[k]);";
  h += "$('g').textContent=d.gps?(d.fix?'position OK, ':'recherche, ')+d.sat+' satellites, '+d.kmh+' km/h':'aucune donnee';";
  h += "$('m').textContent=d.mpu?'lateral '+d.glat+' G, longitudinal '+d.glon+' G':'non detecte';}).catch(()=>{})}setInterval(u,700);u();</script></main></body></html>";
  server.send(200, "text/html", h);
}

void handleLocate() {
  if (server.hasArg("led")) {
    int n = server.arg("led").toInt();
    if (n >= 0 && n < NUM_LEDS) {
      ledRepere = n;
      ledRepereFin = millis() + 6000;
      ledRepereCouleur = server.hasArg("c") ? strtoul(server.arg("c").c_str(), NULL, 16) : couleurLeds[n];
      if (ledRepereCouleur == 0) ledRepereCouleur = 0xFFFFFF;   // noir = invisible => blanc
    }
  }
  server.send(200, "text/plain", "ok");
}

void handleService() {          // « Entretien effectué » : repart de zéro
  entretienKmDernier = kilometrageTotal;
  sauvegarderConfigGenerale();
  server.sendHeader("Location", "/");
  server.send(303, "text/plain", "");
}

void handleRecordsReset() {
  effacerRecords();
  server.sendHeader("Location", "/");
  server.send(303, "text/plain", "");
}

// Mise à jour du programme par le Wi-Fi (fichier firmware.bin), uniquement voiture à l'arrêt
void handleUpdateUpload() {
  HTTPUpload &up = server.upload();
  if (up.status == UPLOAD_FILE_START) {
    otaAutorise = (modeDemo || vitesseGpsKmph < 2.0f);
    if (otaAutorise) {
      tft.fillScreen(TFT_BLACK);
      tft.setTextDatum(MC_DATUM);
      tft.setTextSize(3);
      tft.setTextColor(TFT_WHITE, TFT_BLACK);
      tft.drawString("MISE A JOUR...", 240, 130);
      tft.setTextSize(2);
      tft.setTextColor(0xFD20, TFT_BLACK);
      tft.drawString("Ne pas couper le contact", 240, 190);
      tft.setTextDatum(TL_DATUM);
      if (!Update.begin(UPDATE_SIZE_UNKNOWN)) otaAutorise = false;
    }
  } else if (up.status == UPLOAD_FILE_WRITE) {
    if (otaAutorise && Update.write(up.buf, up.currentSize) != up.currentSize) otaAutorise = false;
  } else if (up.status == UPLOAD_FILE_END) {
    if (otaAutorise && !Update.end(true)) otaAutorise = false;
    if (!otaAutorise) Update.abort();
  } else if (up.status == UPLOAD_FILE_ABORTED) {
    Update.abort();
    otaAutorise = false;
  }
}

void handleUpdateDone() {
  server.sendHeader("Connection", "close");
  if (otaAutorise) {
    server.send(200, "text/html", pageMessage("Mise a jour reussie", "Redemarrage en cours, reconnecte-toi au Wi-Fi dans quelques secondes."));
    delay(800);
    ESP.restart();
  } else {
    server.send(200, "text/html", pageMessage("Echec de la mise a jour", "Voiture en mouvement ou fichier invalide.", false));
    delay(300);
    dernierePageAffichee = -1;     // redessine la page
  }
}

void demarrerWiFiAP() {
  WiFi.softAP(ssidAP, passwordAP);
  wifiApActif = true;
  static bool routesPretes = false;
  if (routesPretes) { server.begin(); return; }     // les routes ne sont déclarées qu'une fois
  routesPretes = true;
  server.on("/", handleRoot);
  server.on("/live", handleLive);
  server.on("/live.json", handleLiveJson);
  server.on("/couleurs", handleCouleurs);
  server.on("/diag", handleDiag);
  server.on("/diag_live", handleDiagLive);
  server.on("/save", handleSave);
  server.on("/locate", handleLocate);
  server.on("/calibrate", handleCalibrate);
  server.on("/gyroaxes", handleGyroAxes);
  server.on("/calib", handleCalib);
  server.on("/calib_live", handleCalibLive);
  server.on("/trips", handleTrips);
  server.on("/trips_clear", handleTripsClear);
  server.on("/service", handleService);
  server.on("/records_reset", handleRecordsReset);
  server.on("/update", HTTP_POST, handleUpdateDone, handleUpdateUpload);
  server.begin();
}

void arreterWiFiAP() {
  server.stop();
  WiFi.softAPdisconnect(true);
  wifiApActif = false;
}

// ==========================================
// OUTILS GRAPHIQUES COMMUNS (pages 1 et 2)
// ==========================================
#define DEG2RAD_F 0.0174533f

#define RGB565(r, g, b) ((uint16_t)((((r) & 0xF8) << 8) | (((g) & 0xFC) << 3) | ((b) >> 3)))
uint16_t COUL_CADRAN = RGB565(241, 224, 188);  // fond des cadrans : crème Smiths par défaut (réglable)
uint16_t COUL_ENCRE  = 0x1082;  // chiffres, graduations et aiguilles (sombre, sur fond magnolia)
uint16_t COUL_GRIS   = 0x5AEB;  // petits libellés
uint16_t COUL_BRUN   = 0x8200;  // trip
const uint16_t COUL_RADAR  = 0x1082;  // fond du G-meter (page 2)
uint16_t COUL_CHROME = 0xC618;  // anneau chromé
const uint16_t COUL_OMBRE  = 0x7BEF;  // ombre de l'anneau / traits discrets
const uint16_t COUL_ORANGE = 0xFD20;
const uint16_t COUL_PANEL  = 0x2104;  // gris foncé des panneaux
const uint16_t COUL_BLEU   = 0x041F;

// Texte avec alignement (datum) et fond effacé automatiquement (padding) => pas de scintillement
void texte(const char* t, int x, int y, uint8_t datum, uint8_t taille,
           uint16_t fg, uint16_t bg, int padding = 0) {
  tft.setTextDatum(datum);
  tft.setTextSize(taille);
  tft.setTextColor(fg, bg);
  tft.setTextPadding(padding);
  tft.drawString(t, x, y);
  tft.setTextPadding(0);
  tft.setTextDatum(TL_DATUM);
}

// ==========================================
// PAGE 1 : COMPTEUR CLASSIQUE (style cadrans Smiths)
// ==========================================
struct Aiguille {
  int cx;
  int cy;
  int longueur;
  int demiLargeur;
  float angle;      // dernier angle tracé (-999 = rien tracé)
  uint16_t couleur;
};

Aiguille aigCentre  = {240, 160, 98, 3, -999.0f, TFT_RED};   // compte-tours central
Aiguille aigFuel    = { 58,  58, 33, 2, -999.0f, COUL_ENCRE};  // jauge essence
Aiguille aigTemp    = { 58, 262, 33, 2, -999.0f, COUL_ENCRE};

uint16_t vers565(uint32_t c) { return RGB565((c >> 16) & 255, (c >> 8) & 255, c & 255); }

uint16_t melange565(uint32_t a, uint32_t b, int pctB) {
  int r = ((int)((a >> 16) & 255) * (100 - pctB) + (int)((b >> 16) & 255) * pctB) / 100;
  int g = ((int)((a >> 8) & 255) * (100 - pctB) + (int)((b >> 8) & 255) * pctB) / 100;
  int bl = ((int)(a & 255) * (100 - pctB) + (int)(b & 255) * pctB) / 100;
  return RGB565(r, g, bl);
}

// Transforme les 4 couleurs choisies en couleurs d'écran
void appliquerCouleurs() {
  COUL_CADRAN = vers565(couleursCadran[0]);
  COUL_ENCRE  = vers565(couleursCadran[1]);
  COUL_CHROME = vers565(couleursCadran[3]);
  COUL_GRIS   = melange565(couleursCadran[1], couleursCadran[0], 33);   // petits libellés
  COUL_BRUN   = melange565(couleursCadran[1], couleursCadran[0], 20);   // trip
  aigCentre.couleur = vers565(couleursCadran[2]);
  aigFuel.couleur = COUL_ENCRE;
  aigTemp.couleur = COUL_ENCRE;
}

// Caches pour ne redessiner que ce qui change
int p1Badge = -99;
int p1Gear = -99, p1Odo = -1, p1Trip = -1, p1Fuel = -1, p1Lamps = -1, p1Vit = -1, p1Vbat = -1;
int p1Eau = -999, p1Horloge = -1, p1Moteur = -1, p1Service = -1;
float vitAffichee = 0.0f;
float rpmAffichee = 0.0f;

void dessinerAnneau(int cx, int cy, int r) {
  tft.fillCircle(cx, cy, r + 5, COUL_CHROME);
  tft.fillCircle(cx, cy, r + 2, 0x4208);
  tft.fillCircle(cx, cy, r, COUL_CADRAN);
}

void dessinerMoyeu(int cx, int cy, int r) {
  tft.fillCircle(cx, cy, r, 0x9CD3);
  tft.drawCircle(cx, cy, r, COUL_OMBRE);
  tft.fillCircle(cx, cy, r / 3, 0x4208);
}

void tracerAiguille(const Aiguille &a, float angleDeg, uint16_t col) {
  float rad = angleDeg * DEG2RAD_F;
  float ca = cosf(rad), sa = sinf(rad);
  float px = -sa * a.demiLargeur;
  float py =  ca * a.demiLargeur;
  int tx = a.cx + (int)(a.longueur * ca);
  int ty = a.cy + (int)(a.longueur * sa);
  int qx = a.cx - (int)(a.longueur * 0.18f * ca);
  int qy = a.cy - (int)(a.longueur * 0.18f * sa);
  int b1x = a.cx + (int)px, b1y = a.cy + (int)py;
  int b2x = a.cx - (int)px, b2y = a.cy - (int)py;
  tft.fillTriangle(tx, ty, b1x, b1y, b2x, b2y, col);
  tft.fillTriangle(qx, qy, b1x, b1y, b2x, b2y, col);
}

// Efface l'ancienne aiguille (couleur du cadran) et trace la nouvelle. Retourne true si elle a bougé.
bool deplacerAiguille(Aiguille &a, float nouvelAngle) {
  bool dejaTracee = (a.angle > -900.0f);
  if (dejaTracee && fabsf(nouvelAngle - a.angle) < 0.8f) return false;
  if (dejaTracee) tracerAiguille(a, a.angle, COUL_CADRAN);
  tracerAiguille(a, nouvelAngle, a.couleur);
  a.angle = nouvelAngle;
  return true;
}

// ---- Grand compteur central : COMPTE-TOURS (0-8 x1000) avec la vitesse en km/h dedans ----
void dessinerCentreStatique() {
  const int cx = 240, cy = 160, R = 143;
  dessinerAnneau(cx, cy, R);
  for (int k = 0; k <= 16; k++) {            // un trait tous les 500 tr/min
    float ang = (135.0f + k * 270.0f / 16.0f) * DEG2RAD_F;
    float c = cosf(ang), s = sinf(ang);
    bool majeur = (k % 2 == 0);
    int len = majeur ? 12 : 6;
    uint16_t col = (k >= 14) ? TFT_RED : COUL_ENCRE;   // zone rouge à partir de 7000
    int r1 = R - 5, r2 = R - 5 - len;
    int x1 = cx + (int)(r1 * c), y1 = cy + (int)(r1 * s);
    int x2 = cx + (int)(r2 * c), y2 = cy + (int)(r2 * s);
    tft.drawLine(x1, y1, x2, y2, col);
    if (majeur) {
      tft.drawLine(x1 + 1, y1, x2 + 1, y2, col);
      char buf[4];
      snprintf(buf, sizeof(buf), "%d", k / 2);
      texte(buf, cx + (int)(112 * c), cy + (int)(112 * s), MC_DATUM, 2,
            (k >= 14) ? TFT_RED : COUL_ENCRE, COUL_CADRAN);
    }
  }
  texte("x1000 tr/min", cx, cy - 86, MC_DATUM, 1, COUL_GRIS, COUL_CADRAN);
}

// Éléments dessinés PAR-DESSUS l'aiguille : odomètre, vitesse, trip, voyants
void surcoucheCentre() {
  const int cx = 240, cy = 160;
  char buf[24];

  // Vitesse numérique + unité, au milieu du compte-tours
  snprintf(buf, sizeof(buf), "%d", (int)(vitesseGpsKmph + 0.5f));
  texte(buf, cx, cy - 4, MC_DATUM, 5, COUL_ENCRE, COUL_CADRAN, 96);
  texte("km/h", cx, cy + 26, MC_DATUM, 2, COUL_GRIS, COUL_CADRAN);
  texte("x1000 tr/min", cx, cy - 86, MC_DATUM, 1, COUL_GRIS, COUL_CADRAN);   // effacé par le passage de l'aiguille

  snprintf(buf, sizeof(buf), "TRIP %.1f", tripPartiel);
  texte(buf, cx, cy + 46, MC_DATUM, 1, COUL_BRUN, COUL_CADRAN, 70);

  // Tension de batterie (rouge si hors de 11,8 - 15,0 V)
  snprintf(buf, sizeof(buf), "%.1fV", vBatterie);
  bool vbOk = (vBatterie >= 11.8f && vBatterie <= 15.0f && !defautCharge);
  texte(buf, cx, cy - 62, MC_DATUM, 2, vbOk ? COUL_ENCRE : TFT_RED, COUL_CADRAN, 80);

  // Voyant « moteur arrêté » (au-dessus de la vitesse)
  if (moteurCoupe) {
    tft.fillRoundRect(cx - 64, cy - 52, 128, 22, 5, TFT_RED);
    texte("MOTEUR OFF", cx, cy - 41, MC_DATUM, 2, TFT_WHITE, TFT_RED);
  }

  // Voyants : clignotant G, pleins phares, feux, clignotant D
  const int ly = cy + 68;
  const int lx[4] = {cx - 45, cx - 15, cx + 15, cx + 45};
  bool on[4] = {clignotantGauche, pleinsPharesActifs, feuxActifs, clignotantDroit};
  uint16_t col[4] = {COUL_ORANGE, COUL_BLEU, TFT_GREEN, COUL_ORANGE};
  for (int k = 0; k < 4; k++) {
    tft.fillCircle(lx[k], ly, 7, on[k] ? col[k] : COUL_PANEL);
    tft.drawCircle(lx[k], ly, 7, COUL_OMBRE);
  }
  uint16_t flG = on[0] ? TFT_BLACK : COUL_OMBRE;
  uint16_t flD = on[3] ? TFT_BLACK : COUL_OMBRE;
  tft.fillTriangle(lx[0] - 4, ly, lx[0] + 3, ly - 4, lx[0] + 3, ly + 4, flG);
  tft.fillTriangle(lx[3] + 4, ly, lx[3] - 3, ly - 4, lx[3] - 3, ly + 4, flD);

  // Kilométrage total, sous les voyants
  tft.fillRect(cx - 44, cy + 82, 88, 22, TFT_BLACK);
  tft.drawRect(cx - 44, cy + 82, 88, 22, COUL_OMBRE);
  snprintf(buf, sizeof(buf), "%06lu", (unsigned long)kilometrageTotal);
  texte(buf, cx, cy + 93, MC_DATUM, 2, 0xFFFF, TFT_BLACK);
}

// ---- Petit cadran haut-gauche : jauge d'essence (E - F) ----
void dessinerMiniFuelStatique() {
  const int cx = 58, cy = 58, R = 46;
  dessinerAnneau(cx, cy, R);
  for (int i = 0; i <= 8; i++) {
    float ang = (210.0f + i * 120.0f / 8.0f) * DEG2RAD_F;
    float c = cosf(ang), s = sinf(ang);
    int len = (i % 2 == 0) ? 7 : 3;
    uint16_t col = (i <= 1) ? TFT_RED : COUL_ENCRE;
    tft.drawLine(cx + (int)((R - 2) * c), cy + (int)((R - 2) * s),
                 cx + (int)((R - 2 - len) * c), cy + (int)((R - 2 - len) * s), col);
  }
  texte("FUEL", cx, cy + 36, MC_DATUM, 1, COUL_GRIS, COUL_CADRAN);
}

void surcoucheMiniFuel() {
  const int cx = 58, cy = 58;
  const char* lab[3] = {"E", "1/2", "F"};
  for (int k = 0; k < 3; k++) {
    float ang = (210.0f + k * 60.0f) * DEG2RAD_F;
    texte(lab[k], cx + (int)(27 * cosf(ang)), cy + (int)(27 * sinf(ang)), MC_DATUM, 1, COUL_ENCRE, COUL_CADRAN);
  }
  char b[16];
  if (essenceValide) snprintf(b, sizeof(b), "%d%%", constrain((int)niveauEssence, 0, 100));
  else snprintf(b, sizeof(b), "--");
  texte(b, cx, cy + 18, MC_DATUM, 2, (essenceValide && niveauEssence < 15.0f) ? TFT_RED : COUL_ENCRE, COUL_CADRAN, 50);
  dessinerMoyeu(cx, cy, 5);
}

// ---- Petit cadran haut-droit : rapport engagé ----
void dessinerMiniGearStatique() {
  const int cx = 422, cy = 58, R = 46;
  dessinerAnneau(cx, cy, R);
  texte("GEAR", cx, cy + 36, MC_DATUM, 1, COUL_GRIS, COUL_CADRAN);
}

void actualiserMiniGear() {
  const int cx = 422, cy = 58;
  tft.fillRect(cx - 22, cy - 28, 44, 54, COUL_CADRAN);
  char b[3];
  if (rapportEngage == 0) snprintf(b, sizeof(b), "N");
  else snprintf(b, sizeof(b), "%d", rapportEngage);
  texte(b, cx, cy - 2, MC_DATUM, 5, COUL_ENCRE, COUL_CADRAN);   // chiffre noir
}

// ---- Petit cadran bas-gauche : température d'eau ----
void dessinerMiniTempStatique() {
  const int cx = 58, cy = 262, R = 46;
  dessinerAnneau(cx, cy, R);
  for (int i = 0; i <= 8; i++) {
    float ang = (210.0f + i * 120.0f / 8.0f) * DEG2RAD_F;
    float c = cosf(ang), s = sinf(ang);
    int len = (i % 2 == 0) ? 7 : 3;
    uint16_t col = (i >= 7) ? TFT_RED : COUL_ENCRE;
    tft.drawLine(cx + (int)((R - 2) * c), cy + (int)((R - 2) * s),
                 cx + (int)((R - 2 - len) * c), cy + (int)((R - 2 - len) * s), col);
  }
  texte("TEMP", cx, cy + 36, MC_DATUM, 1, COUL_GRIS, COUL_CADRAN);
}

void surcoucheMiniTemp() {
  const int cx = 58, cy = 262;
  const char* lab[3] = {"C", "N", "H"};
  for (int k = 0; k < 3; k++) {
    float ang = (210.0f + k * 60.0f) * DEG2RAD_F;
    texte(lab[k], cx + (int)(27 * cosf(ang)), cy + (int)(27 * sinf(ang)), MC_DATUM, 1, COUL_ENCRE, COUL_CADRAN);
  }
  char b[8];
  if (tempValide) snprintf(b, sizeof(b), "%d", (int)tempEau);
  else snprintf(b, sizeof(b), "--");
  texte(b, cx, cy + 18, MC_DATUM, 2, COUL_ENCRE, COUL_CADRAN, 40);
  dessinerMoyeu(cx, cy, 5);
}

// ---- Petit cadran bas-droit : HORLOGE numérique (heure GPS, fuseau France) ----
// Heure d'été UE : dernier dimanche de mars 01:00 UTC -> dernier dimanche d'octobre 01:00 UTC
int jourSemaineGPS(int a, int m, int j) {      // 0 = dimanche
  static const int t[12] = {0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4};
  if (m < 3) a--;
  return (a + a / 4 - a / 100 + a / 400 + t[m - 1] + j) % 7;
}

void synchroniserHorloge() {
  if (!(gps.time.isValid() && gps.time.isUpdated() && gps.date.isValid())) return;
  int a = gps.date.year(), mo = gps.date.month(), j = gps.date.day();
  if (a < 2024) return;
  int dimMars = 31 - jourSemaineGPS(a, 3, 31);
  int dimOct  = 31 - jourSemaineGPS(a, 10, 31);
  long cle   = ((long)mo * 100 + j) * 100 + gps.time.hour();
  long debut = ((long)3 * 100 + dimMars) * 100 + 1;
  long fin   = ((long)10 * 100 + dimOct) * 100 + 1;
  int decalage = (cle >= debut && cle < fin) ? 2 : 1;       // UTC+2 l'été, UTC+1 l'hiver
  long sec = (long)gps.time.hour() * 3600L + gps.time.minute() * 60L + gps.time.second();
  horlogeBaseSec = (sec + decalage * 3600L) % 86400L;
  horlogeBaseMs = millis();
  horlogeSynchro = true;
}

long horlogeSecondes() {
  return (horlogeBaseSec + (long)((millis() - horlogeBaseMs) / 1000UL)) % 86400L;
}

// Clé de changement : minute affichée + état des deux-points (clignotent chaque seconde)
int horlogeCle() {
  if (!horlogeSynchro) return 0;
  long s = horlogeSecondes();
  return 1 + (int)(s / 60) * 2 + (int)(s % 2);
}

void dessinerMiniHorlogeStatique() {
  const int cx = 422, cy = 262, R = 46;
  dessinerAnneau(cx, cy, R);
  texte("HEURE", cx, cy + 34, MC_DATUM, 1, COUL_GRIS, COUL_CADRAN);
}

void surcoucheMiniHorloge() {
  const int cx = 422, cy = 262;
  char b[8];
  if (!horlogeSynchro) {
    snprintf(b, sizeof(b), "--:--");
  } else {
    long s = horlogeSecondes();
    snprintf(b, sizeof(b), "%02d%c%02d", (int)(s / 3600), (s % 2 == 0) ? ':' : ' ', (int)((s / 60) % 60));
  }
  texte(b, cx, cy - 4, MC_DATUM, 2, COUL_ENCRE, COUL_CADRAN, 70);
}

void dessinerFondPage1() {
  tft.fillScreen(TFT_BLACK);
  dessinerCentreStatique();
  dessinerMiniFuelStatique();
  dessinerMiniGearStatique();
  dessinerMiniTempStatique();
  dessinerMiniHorlogeStatique();

  aigCentre.angle = -999.0f;
  aigFuel.angle = -999.0f;
  aigTemp.angle = -999.0f;
  p1Gear = -99; p1Odo = -1; p1Trip = -1; p1Fuel = -1; p1Lamps = -1; p1Vit = -1; p1Vbat = -1;
  p1Eau = -999; p1Horloge = -1; p1Moteur = -1; p1Service = -1; p1Badge = -99;
}

// ==========================================
// PAGE 2 : TABLEAU DE BORD COURSE
// ==========================================
const int BARRE_X = 12;
const int BARRE_Y = 8;
const int BARRE_W = 456;
const int BARRE_H = 44;
const int BARRE_PX = 168;    // longueur de la barre de chaque côté (bord -> boîte centrale)
const int BARRE_COIN = 22;   // rayon des coins arrondis du haut
const int BOITE_W = 120;     // BARRE_W - 2 * BARRE_PX

const int RADAR_X = 74;
const int RADAR_Y = 204;
const int RADAR_R = 46;

int p2Px = 0, p2Bandes = 0, p2Rpm = -1, p2Vit = -1, p2Trip = -1, p2Odo = -1;
int p2Eau = -999, p2Huile = -1, p2Fuel = -1, p2Lat = -9999, p2Acc = -9999, p2Vbat = -1, p2Moteur = -1, p2Service = -1, p2Froid = -1, p2Auto = -99;

uint16_t couleurBarre(int i) {
  float f = (float)i / (float)(BARRE_PX - 1);
  int r, g;
  if (f < 0.45f) {
    float t = f / 0.45f;
    r = (int)(31 * t);
    g = 63 - (int)(11 * t);
  } else if (f < 0.75f) {
    float t = (f - 0.45f) / 0.30f;
    r = 31;
    g = 52 - (int)(22 * t);
  } else {
    float t = (f - 0.75f) / 0.25f;
    r = 31;
    g = 30 - (int)(30 * t);
  }
  return (uint16_t)((r << 11) | (g << 5));
}

// Dessine la colonne i des deux côtés de la barre (symétrique, coins du haut arrondis)
void colonneBarre(int i, uint16_t col) {
  int dy = 0;
  if (i < BARRE_COIN) {
    float d = (float)(BARRE_COIN - i);
    dy = BARRE_COIN - (int)sqrtf((float)(BARRE_COIN * BARRE_COIN) - d * d);
  }
  int h = BARRE_H - dy;
  tft.drawFastVLine(BARRE_X + i, BARRE_Y + dy, h, col);
  tft.drawFastVLine(BARRE_X + BARRE_W - 1 - i, BARRE_Y + dy, h, col);
}

void bandesCentre(bool allume) {
  uint16_t col = allume ? TFT_RED : COUL_PANEL;
  tft.fillRect(BARRE_X + BARRE_PX, BARRE_Y, BOITE_W, 4, col);
  tft.fillRect(BARRE_X + BARRE_PX, BARRE_Y + BARRE_H - 4, BOITE_W, 4, col);
}

// Panneau à bordure arrondie avec titre posé sur le trait du haut
void panneauContour(int x, int y, int w, int h, const char* titre) {
  tft.drawRoundRect(x, y, w, h, 12, TFT_WHITE);
  tft.drawRoundRect(x + 1, y + 1, w - 2, h - 2, 11, TFT_WHITE);
  int tw = strlen(titre) * 6;
  tft.fillRect(x + w / 2 - tw / 2 - 4, y - 1, tw + 8, 4, TFT_BLACK);
  tft.setTextDatum(TL_DATUM);
  tft.setTextSize(1);
  tft.setTextColor(TFT_WHITE, TFT_BLACK);
  tft.setCursor(x + w / 2 - tw / 2, y - 3);
  tft.print(titre);
}

void radarGrille() {
  tft.drawCircle(RADAR_X, RADAR_Y, RADAR_R, TFT_WHITE);
  tft.drawCircle(RADAR_X, RADAR_Y, RADAR_R / 2, TFT_DARKGREY);
  tft.drawFastHLine(RADAR_X - RADAR_R, RADAR_Y, 2 * RADAR_R + 1, TFT_DARKGREY);
  tft.drawFastVLine(RADAR_X, RADAR_Y - RADAR_R, 2 * RADAR_R + 1, TFT_DARKGREY);
}

// ---- Gros afficheur de rapport (dessiné avec des barres, taille libre) ----
const int NB_RAPPORTS = 4;
const int GEAR_CX = 240;
const int GEAR_CY = 185;
const int GEAR_W  = 160;   // largeur du chiffre
const int GEAR_H  = 230;   // hauteur du chiffre
const int GEAR_T  = 36;    // épaisseur des traits

void barreEpaisse(int x1, int y1, int x2, int y2, int w, uint16_t col) {
  float dx = (float)(x2 - x1), dy = (float)(y2 - y1);
  float L = sqrtf(dx * dx + dy * dy);
  if (L < 1.0f) return;
  float nx = -dy / L * (w / 2.0f), ny = dx / L * (w / 2.0f);
  int ax = x1 + (int)nx, ay = y1 + (int)ny;
  int bx = x1 - (int)nx, by = y1 - (int)ny;
  int ex = x2 - (int)nx, ey = y2 - (int)ny;
  int fx = x2 + (int)nx, fy = y2 + (int)ny;
  tft.fillTriangle(ax, ay, bx, by, ex, ey, col);
  tft.fillTriangle(ax, ay, ex, ey, fx, fy, col);
}

void dessinerRapportGros(int r, uint16_t col) {
  const int W = GEAR_W, H = GEAR_H, T = GEAR_T;
  const int x0 = GEAR_CX - W / 2;
  const int y0 = GEAR_CY - H / 2;
  const int xr = x0 + W - T;          // barre verticale de droite
  const int ym = y0 + H / 2 - T / 2;  // barre horizontale du milieu
  const int yb = y0 + H - T;          // barre horizontale du bas

  switch (r) {
    case 0:  // N : deux montants + diagonale
      tft.fillRect(x0, y0, T, H, col);
      tft.fillRect(xr, y0, T, H, col);
      barreEpaisse(x0 + T / 2, y0 + T / 2, xr + T / 2, y0 + H - T / 2, (T * 9) / 10, col);
      break;
    case 1:
      tft.fillRect(GEAR_CX - T / 2 + 14, y0, T, H, col);
      barreEpaisse(GEAR_CX + 14, y0 + T / 2, x0 + T / 2 + 6, y0 + 82, (T * 8) / 10, col);
      break;
    case 2:
      tft.fillRect(x0, y0, W, T, col);
      tft.fillRect(xr, y0, T, H / 2, col);
      tft.fillRect(x0, ym, W, T, col);
      tft.fillRect(x0, y0 + H / 2, T, H / 2, col);
      tft.fillRect(x0, yb, W, T, col);
      break;
    case 3:
      tft.fillRect(x0, y0, W, T, col);
      tft.fillRect(xr, y0, T, H, col);
      tft.fillRect(x0, ym, W, T, col);
      tft.fillRect(x0, yb, W, T, col);
      break;
    case 4:
      tft.fillRect(x0, y0, T, ym + T - y0, col);
      tft.fillRect(xr, y0, T, H, col);
      tft.fillRect(x0, ym, W, T, col);
      break;
    default:
      break;
  }
}

void dessinerFondPage2() {
  tft.fillScreen(TFT_BLACK);
  dernierRapportAffiche = -99;

  // Barre RPM (vide) + boîte centrale
  for (int i = 0; i < BARRE_PX; i++) colonneBarre(i, COUL_PANEL);
  tft.fillRect(BARRE_X + BARRE_PX, BARRE_Y, BOITE_W, BARRE_H, COUL_PANEL);
  tft.fillRoundRect(BARRE_X + BARRE_PX, BARRE_Y + 4, BOITE_W, BARRE_H - 8, 8, COUL_PANEL);
  tft.fillRoundRect(BARRE_X + BARRE_PX + 2, BARRE_Y + 6, BOITE_W - 4, BARRE_H - 12, 6, 0x0841);

  // Colonne gauche : vitesse puis G-force
  panneauContour(8, 62, 132, 70, "VITESSE");
  panneauContour(8, 140, 132, 168, "G-FORCE");
  texte("km/h", 74, 122, MC_DATUM, 1, TFT_LIGHTGREY, TFT_BLACK);
  tft.fillCircle(RADAR_X, RADAR_Y, RADAR_R - 1, COUL_RADAR);
  radarGrille();
  texte("LAT", 16, 270, ML_DATUM, 1, TFT_LIGHTGREY, TFT_BLACK);
  texte("ACC", 16, 292, ML_DATUM, 1, TFT_LIGHTGREY, TFT_BLACK);

  // Colonne centrale : panneau du rapport sur toute la hauteur
  tft.fillRoundRect(148, 62, 184, 246, 10, COUL_PANEL);

  // Colonne droite
  panneauContour(340, 62, 132, 108, "DISTANCE");
  panneauContour(340, 178, 132, 130, "MOTEUR");
  texte("TRIP KM", 466, 114, TR_DATUM, 1, TFT_LIGHTGREY, TFT_BLACK);
  texte("TOTAL KM", 466, 158, TR_DATUM, 1, TFT_LIGHTGREY, TFT_BLACK);
  texte("EAU", 350, 198, ML_DATUM, 1, TFT_LIGHTGREY, TFT_BLACK);
  texte("HUILE", 350, 226, ML_DATUM, 1, TFT_LIGHTGREY, TFT_BLACK);
  texte("ESSENCE", 350, 250, ML_DATUM, 1, TFT_LIGHTGREY, TFT_BLACK);
  tft.drawRect(350, 262, 112, 12, TFT_WHITE);

  p2Px = 0; p2Bandes = 0; p2Rpm = -1; p2Vit = -1; p2Trip = -1; p2Odo = -1;
  p2Eau = -999; p2Huile = -1; p2Fuel = -1; p2Lat = -9999; p2Acc = -9999; p2Vbat = -1; p2Moteur = -1; p2Service = -1; p2Froid = -1; p2Auto = -99;
  ancienCursorGx = -1;
  ancienCursorGy = -1;
}

void dessinerFondPage3() {
  tft.fillScreen(TFT_NAVY);
  tft.setTextColor(TFT_WHITE, TFT_NAVY);
  tft.setTextSize(3);
  tft.setCursor(20, 15);
  tft.println("PAGE 4 : REGLAGES");
  
  tft.setTextSize(2);
  tft.setCursor(20, 65);
  tft.print("WiFi AP: ");
  
  tft.setCursor(20, 110);
  tft.printf("Odo: %.1f km", kilometrageTotal);
  
  tft.setCursor(20, 155);
  tft.printf("Trip: %.1f km", tripPartiel);
  
  // État MPU6050
  tft.setCursor(20, 205);
  tft.print("MPU6050 : ");

  // État GPS
  tft.setCursor(20, 245);
  tft.print("GPS : ");

  // Mode démo
  tft.setCursor(20, 285);
  tft.print("Mode demo : ");
}

// ==========================================
// MISE À JOUR DES VALEURS (Dynamique)
// ==========================================
void actualiserPage1() {
  // Lissage du régime pour un mouvement fluide de l'aiguille
  rpmAffichee += ((float)rpmBrut - rpmAffichee) * 0.5f;

  // ----- Compte-tours central + vitesse numérique dedans -----
  float aC = 135.0f + constrain(rpmAffichee / 8000.0f, 0.0f, 1.0f) * 270.0f;
  bool bouge = deplacerAiguille(aigCentre, aC);
  int vitI = (int)(vitesseGpsKmph + 0.5f);
  int odoI = (int)kilometrageTotal;
  int tripI = (int)(tripPartiel * 10.0);
  int lampes = (clignotantGauche ? 1 : 0) | (pleinsPharesActifs ? 2 : 0) |
               (feuxActifs ? 4 : 0) | (clignotantDroit ? 8 : 0);
  int vbI = (int)(vBatterie * 10.0f);
  int moteurI = moteurCoupe ? 1 : 0;
  if (moteurI != p1Moteur) {
    if (!moteurCoupe && p1Moteur != -1) tft.fillRect(240 - 64, 160 - 52, 128, 22, COUL_CADRAN);   // le moteur démarre : on efface le voyant
    p1Moteur = moteurI;
    p1Vbat = -1;                      // force le redessin de la surcouche
  }
  if (bouge || vitI != p1Vit || odoI != p1Odo || tripI != p1Trip || lampes != p1Lamps || vbI != p1Vbat) {
    surcoucheCentre();
    p1Vit = vitI; p1Odo = odoI; p1Trip = tripI; p1Lamps = lampes; p1Vbat = vbI;
  }

  // ----- Jauge d'essence (haut gauche) -----
  int fuelI = essenceValide ? constrain((int)niveauEssence, 0, 100) : -5;
  bool fBouge = deplacerAiguille(aigFuel, 210.0f + (fuelI / 100.0f) * 120.0f);
  if (fBouge || fuelI != p1Fuel) {
    surcoucheMiniFuel();
    p1Fuel = fuelI;
  }

  // ----- Rapport engagé -----
  if (rapportEngage != p1Gear) {
    actualiserMiniGear();
    p1Gear = rapportEngage;
  }

  // ----- Température d'eau (40 -> 120 °C) -----
  float fT = constrain((tempEau - 40.0f) / 80.0f, 0.0f, 1.0f);
  bool tBouge = deplacerAiguille(aigTemp, 210.0f + fT * 120.0f);
  int eauI = tempValide ? (int)tempEau : -500;
  if (tBouge || eauI != p1Eau) {
    surcoucheMiniTemp();
    p1Eau = eauI;
  }

  // ----- Voyant SERVICE (entre les deux petits cadrans de gauche) -----
  int svc = entretienEtat();
  if (svc != p1Service) {
    p1Service = svc;
    if (svc) {
      uint16_t c = (svc == 2) ? TFT_RED : COUL_ORANGE;
      tft.fillRoundRect(4, 144, 88, 32, 6, c);
      texte("SERVICE", 48, 160, MC_DATUM, 2, (svc == 2) ? TFT_WHITE : TFT_BLACK, c);
    } else {
      tft.fillRect(4, 144, 88, 32, TFT_BLACK);
    }
  }

  // ----- Entre les deux petits cadrans de droite : CHARGE, sinon FROID, sinon autonomie -----
  // (masqué pendant un message plein écran, qui passe par-dessus)
  int badge = (alerteHuileActive || alerteTempActive || alerteChargeActive) ? -9 : defautCharge ? -3 : (moteurFroid ? -2 : autonomieKm);
  if (badge != p1Badge) {
    p1Badge = badge;
    tft.fillRect(392, 142, 88, 36, TFT_BLACK);
    if (badge == -3) {
      tft.fillRoundRect(392, 144, 84, 32, 6, TFT_RED);
      texte("CHARGE", 434, 160, MC_DATUM, 2, TFT_WHITE, TFT_RED);
    } else if (badge == -2) {
      tft.fillRoundRect(392, 144, 84, 32, 6, COUL_BLEU);
      texte("FROID", 434, 160, MC_DATUM, 2, TFT_WHITE, COUL_BLEU);
    } else if (badge >= 0) {
      char ba[12];
      snprintf(ba, sizeof(ba), "%d km", badge);
      texte("AUTONOMIE", 434, 148, MC_DATUM, 1, TFT_LIGHTGREY, TFT_BLACK);
      texte(ba, 434, 166, MC_DATUM, 2, (badge < 50) ? COUL_ORANGE : TFT_WHITE, TFT_BLACK);
    }
  }

  // ----- Horloge numérique -----
  int cleH = horlogeCle();
  if (cleH != p1Horloge) {
    surcoucheMiniHorloge();
    p1Horloge = cleH;
  }
}

void actualiserPage2() {
  char b[24];

  // ----- Barre RPM symétrique -----
  unsigned int rpm = rpmBrut;
  int maxRpm = (seuilRpmMax > 0) ? seuilRpmMax : 1;
  int px = (int)(((unsigned long)rpm * BARRE_PX) / (unsigned long)maxRpm);
  px = constrain(px, 0, BARRE_PX);
  if (px > p2Px) {
    for (int i = p2Px; i < px; i++) colonneBarre(i, couleurBarre(i));
  } else if (px < p2Px) {
    for (int i = px; i < p2Px; i++) colonneBarre(i, COUL_PANEL);
  }
  p2Px = px;
  int bandes = (px >= BARRE_PX) ? 1 : 0;
  if (bandes != p2Bandes) {
    bandesCentre(bandes == 1);
    p2Bandes = bandes;
  }

  int moteurI = moteurCoupe ? 1 : 0;
  if (moteurI != p2Moteur) {          // voyant « moteur arrêté » dans la boîte centrale
    p2Moteur = moteurI;
    tft.fillRoundRect(BARRE_X + BARRE_PX + 2, BARRE_Y + 6, BOITE_W - 4, BARRE_H - 12, 6, moteurCoupe ? TFT_RED : 0x0841);
    if (moteurCoupe) texte("MOT. OFF", BARRE_X + BARRE_W / 2, BARRE_Y + BARRE_H / 2, MC_DATUM, 2, TFT_WHITE, TFT_RED);
    p2Rpm = -1;
  }
  if (!moteurCoupe && (int)rpm != p2Rpm) {
    snprintf(b, sizeof(b), "%u", rpm);
    texte(b, BARRE_X + BARRE_W / 2, BARRE_Y + BARRE_H / 2, MC_DATUM, 3, TFT_WHITE, 0x0841, 90);
    p2Rpm = (int)rpm;
  }

  // ----- Rapport engagé : gros chiffre, clignote en rouge quand il faut passer la vitesse -----
  bool changerRapport = (rapportEngage >= 1 && rapportEngage < NB_RAPPORTS &&
                         (int)rpmBrut >= (moteurFroid ? std::min(rpmFroid, rpmChangement) : rpmChangement));
  int etatRapport = 0;                                   // 0 = fixe, 1 = clignote allumé, 2 = clignote éteint
  if (changerRapport) etatRapport = (((millis() / 200) % 2) == 0) ? 1 : 2;
  int cleRapport = rapportEngage * 10 + etatRapport;
  if (cleRapport != dernierRapportAffiche) {
    dernierRapportAffiche = cleRapport;
    tft.fillRect(152, 66, 176, 238, COUL_PANEL);
    if (etatRapport != 2) {
      dessinerRapportGros(rapportEngage, (etatRapport == 1) ? TFT_RED : TFT_WHITE);
    }
  }

  // ----- Vitesse -----
  int vit = (int)(vitesseGpsKmph + 0.5f);
  if (vit != p2Vit) {
    snprintf(b, sizeof(b), "%d", vit);
    texte(b, 74, 94, MC_DATUM, 5, TFT_WHITE, TFT_BLACK, 104);
    p2Vit = vit;
  }

  // ----- Essence : jauge verticale (centre) + barre et pourcentage (moteur) -----
  int fuelI = essenceValide ? constrain((int)niveauEssence, 0, 100) : -5;
  if (fuelI != p2Fuel) {
    uint16_t cf = (fuelI < 15) ? TFT_RED : TFT_GREEN;
    int w = (fuelI > 0) ? 110 * fuelI / 100 : 0;
    tft.fillRect(351, 263, w, 10, cf);
    tft.fillRect(351 + w, 263, 110 - w, 10, TFT_BLACK);
    if (fuelI >= 0) snprintf(b, sizeof(b), "%d%%", fuelI);
    else snprintf(b, sizeof(b), "--");
    texte(b, 466, 284, TR_DATUM, 2, TFT_WHITE, TFT_BLACK, 50);
    p2Fuel = fuelI;
  }

  // ----- Autonomie estimée (au-dessus de la barre d'essence) -----
  if (autonomieKm != p2Auto) {
    if (autonomieKm >= 0) snprintf(b, sizeof(b), "%dkm", autonomieKm);
    else snprintf(b, sizeof(b), " ");
    texte(b, 464, 242, TR_DATUM, 2, (autonomieKm < 50) ? COUL_ORANGE : TFT_WHITE, TFT_BLACK, 68);
    p2Auto = autonomieKm;
  }

  // ----- Tension de batterie (à gauche du pourcentage d'essence) -----
  int vbI = (int)(vBatterie * 10.0f);
  if (vbI != p2Vbat) {
    snprintf(b, sizeof(b), "%.1fV", vBatterie);
    bool vbOk = (vBatterie >= 11.8f && vBatterie <= 15.0f && !defautCharge);
    texte(b, 350, 284, ML_DATUM, 2, vbOk ? TFT_WHITE : TFT_RED, TFT_BLACK, 60);
    p2Vbat = vbI;
  }

  // ----- Voyant SERVICE (dans le panneau DISTANCE) -----
  int svc = entretienEtat();
  if (svc != p2Service) {
    p2Service = svc;
    if (svc) {
      uint16_t c = (svc == 2) ? TFT_RED : COUL_ORANGE;
      tft.fillRoundRect(346, 154, 56, 13, 4, c);
      texte("SERVICE", 374, 161, MC_DATUM, 1, (svc == 2) ? TFT_WHITE : TFT_BLACK, c);
    } else {
      tft.fillRect(346, 154, 56, 13, TFT_BLACK);
    }
  }

  // ----- Distance -----
  int tripI = (int)(tripPartiel * 10.0);
  if (tripI != p2Trip) {
    snprintf(b, sizeof(b), "%.1f", tripPartiel);
    texte(b, 464, 80, TR_DATUM, 3, TFT_WHITE, TFT_BLACK, 108);
    p2Trip = tripI;
  }
  int odoI = (int)kilometrageTotal;
  if (odoI != p2Odo) {
    snprintf(b, sizeof(b), "%d", odoI);
    texte(b, 464, 132, TR_DATUM, 3, TFT_WHITE, TFT_BLACK, 112);
    p2Odo = odoI;
  }

  // ----- Moteur : eau / huile -----
  int eauI = tempValide ? (int)tempEau : -500;
  int froidI = moteurFroid ? 1 : 0;
  if (eauI != p2Eau || froidI != p2Froid) {
    if (tempValide) snprintf(b, sizeof(b), "%d C", eauI);
    else snprintf(b, sizeof(b), "-- C");
    texte(b, 464, 186, TR_DATUM, 3, (eauI > seuilSurchauffe) ? TFT_RED : (moteurFroid ? TFT_CYAN : TFT_WHITE), TFT_BLACK, 92);
    if (froidI != p2Froid) {
      tft.fillRect(350, 192, 32, 12, TFT_BLACK);
    }
    texte(moteurFroid ? "FROID" : "EAU", 350, 198, ML_DATUM, 1, moteurFroid ? TFT_CYAN : TFT_LIGHTGREY, TFT_BLACK);
    p2Eau = eauI;
    p2Froid = froidI;
  }
  int huileI = etatAlerteHuile ? 1 : 0;
  if (huileI != p2Huile) {
    if (huileI) texte("LOW", 464, 214, TR_DATUM, 3, TFT_RED, TFT_BLACK, 80);
    else        texte("OK",  464, 214, TR_DATUM, 3, TFT_GREEN, TFT_BLACK, 80);
    p2Huile = huileI;
  }

  // ----- G-meter -----
  float gx = gLat * 40.0f;
  float gy = gLong * 40.0f;
  float lim = (float)(RADAR_R - 7);
  float d = sqrtf(gx * gx + gy * gy);
  if (d > lim) {
    gx *= lim / d;
    gy *= lim / d;
  }
  int nGx = RADAR_X + (int)gx;
  int nGy = RADAR_Y - (int)gy;
  if (nGx != ancienCursorGx || nGy != ancienCursorGy) {
    if (ancienCursorGx >= 0) {
      tft.fillCircle(ancienCursorGx, ancienCursorGy, 6, COUL_RADAR);
      radarGrille();
    }
    tft.fillCircle(nGx, nGy, 5, TFT_RED);
    ancienCursorGx = nGx;
    ancienCursorGy = nGy;
  }
  int latC = (int)(gLat * 100.0f);
  int accC = (int)(gLong * 100.0f);
  if (latC != p2Lat) {
    snprintf(b, sizeof(b), "%+.2f", gLat);
    texte(b, 132, 270, TR_DATUM, 2, TFT_WHITE, TFT_BLACK, 72);
    p2Lat = latC;
  }
  if (accC != p2Acc) {
    snprintf(b, sizeof(b), "%+.2f", gLong);
    texte(b, 132, 292, TR_DATUM, 2, TFT_WHITE, TFT_BLACK, 72);
    p2Acc = accC;
  }
}


void actualiserPage3() {
  tft.setTextColor(TFT_WHITE, TFT_NAVY);
  tft.setTextSize(2);
  
  tft.setCursor(125, 65);
  tft.printf("%s      ", wifiApActif ? "ON (192.168.4.1)" : "OFF");
  
  tft.setCursor(70, 110);
  tft.printf("%.1f km        ", kilometrageTotal);
  
  tft.setCursor(80, 155);
  tft.printf("%.1f km        ", tripPartiel);
  
  // Rafraîchissement État MPU6050
  tft.setCursor(140, 205);
  if (mpuOk) {
    tft.setTextColor(TFT_GREEN, TFT_NAVY);
    tft.print("OK (Operationnel) ");
  } else {
    tft.setTextColor(TFT_RED, TFT_NAVY);
    tft.print("Erreur / Absent   ");
  }

  // Rafraîchissement État GPS
  tft.setCursor(90, 245);
  if (gpsOk) {
    tft.setTextColor(TFT_GREEN, TFT_NAVY);
    tft.print("Actif / Fix     ");
  } else {
    tft.setTextColor(TFT_YELLOW, TFT_NAVY);
    tft.print("Recherche signal ");
  }

  // Rafraîchissement mode démo
  tft.setCursor(170, 285);
  if (modeDemo) {
    tft.setTextColor(TFT_YELLOW, TFT_NAVY);
    tft.print("ACTIF ");
  } else {
    tft.setTextColor(TFT_WHITE, TFT_NAVY);
    tft.print("OFF   ");
  }
}

// ==========================================
// PAGE 4 : PERFORMANCE (chrono 0-100, records, entretien)
// ==========================================
int p4Etat = -1, p4Chrono = -1, p4Vit = -1, p4Best = -1, p4Vmax = -1, p4GL = -1, p4GA = -1, p4GF = -1;
long p4Ent = -99999;

void dessinerFondPage4() {
  tft.fillScreen(TFT_BLACK);
  texte("PERFORMANCE", 240, 6, TC_DATUM, 3, TFT_WHITE, TFT_BLACK);
  tft.drawRoundRect(8, 34, 300, 132, 10, TFT_WHITE);
  texte("0-100 KM/H", 20, 42, TL_DATUM, 2, TFT_LIGHTGREY, TFT_BLACK);
  tft.drawRoundRect(316, 34, 156, 132, 10, TFT_WHITE);
  texte("MEILLEUR", 394, 42, TC_DATUM, 2, TFT_LIGHTGREY, TFT_BLACK);
  const char* noms[4] = {"VITESSE MAX", "G LATERAL", "G ACCEL", "G FREIN"};
  const char* unites[4] = {"km/h", "G", "G", "G"};
  for (int k = 0; k < 4; k++) {
    int x = 8 + k * 118;
    tft.drawRoundRect(x, 174, 110, 84, 10, TFT_WHITE);
    texte(noms[k], x + 55, 184, TC_DATUM, 1, TFT_LIGHTGREY, TFT_BLACK);
    texte(unites[k], x + 55, 240, TC_DATUM, 1, TFT_LIGHTGREY, TFT_BLACK);
  }
  tft.drawRoundRect(8, 266, 464, 46, 10, TFT_WHITE);
  p4Etat = -1; p4Chrono = -1; p4Vit = -1; p4Best = -1; p4Vmax = -1; p4GL = -1; p4GA = -1; p4GF = -1;
  p4Ent = -99999;
}

void actualiserPage4() {
  char b[32];

  int vit = (int)(vitesseGpsKmph + 0.5f);
  if (vit != p4Vit) {
    snprintf(b, sizeof(b), "%d km/h", vit);
    texte(b, 296, 42, TR_DATUM, 2, TFT_WHITE, TFT_BLACK, 110);
    p4Vit = vit;
  }

  // Chrono 0-100
  float ch = chronoDuree;
  if (chronoEtat == CH_COURS) ch = (millis() - chronoDebutMs) / 1000.0f;
  int chI = (int)(ch * 10.0f);
  int etatCle = chronoEtat * 2 + (chronoRecord ? 1 : 0);
  if (chI != p4Chrono || etatCle != p4Etat) {
    uint16_t col = (chronoEtat == CH_FINI) ? TFT_GREEN : (chronoEtat == CH_COURS ? TFT_WHITE : TFT_LIGHTGREY);
    if (ch > 0.0f) snprintf(b, sizeof(b), "%.1f", ch); else snprintf(b, sizeof(b), "--.-");
    texte(b, 158, 92, MC_DATUM, 6, col, TFT_BLACK, 230);
    const char* msg;
    uint16_t cm;
    switch (chronoEtat) {
      case CH_PRET:  msg = "PRET - ACCELEREZ"; cm = TFT_GREEN; break;
      case CH_COURS: msg = "EN COURS...";      cm = COUL_ORANGE; break;
      case CH_FINI:  msg = chronoRecord ? "NOUVEAU RECORD !" : "TERMINE"; cm = chronoRecord ? TFT_YELLOW : TFT_GREEN; break;
      default:       msg = "ARRETEZ-VOUS";     cm = TFT_YELLOW; break;
    }
    texte(msg, 158, 142, MC_DATUM, 2, cm, TFT_BLACK, 270);
    p4Chrono = chI;
    p4Etat = etatCle;
  }

  int bestI = (int)(meilleur0100 * 10.0f);
  if (bestI != p4Best) {
    if (meilleur0100 > 0.0f) snprintf(b, sizeof(b), "%.1f", meilleur0100); else snprintf(b, sizeof(b), "--.-");
    texte(b, 394, 100, MC_DATUM, 4, TFT_YELLOW, TFT_BLACK, 130);
    texte("secondes", 394, 140, MC_DATUM, 1, TFT_LIGHTGREY, TFT_BLACK);
    p4Best = bestI;
  }

  // Records
  int vmI = (int)vitesseMaxRecord;
  if (vmI != p4Vmax) {
    snprintf(b, sizeof(b), "%d", vmI);
    texte(b, 63, 212, MC_DATUM, 3, TFT_WHITE, TFT_BLACK, 100);
    p4Vmax = vmI;
  }
  int glI = (int)(gLatMax * 100.0f), gaI = (int)(gAccMax * 100.0f), gfI = (int)(gFreinMax * 100.0f);
  if (glI != p4GL) { snprintf(b, sizeof(b), "%.2f", gLatMax);   texte(b, 181, 212, MC_DATUM, 3, TFT_WHITE, TFT_BLACK, 100); p4GL = glI; }
  if (gaI != p4GA) { snprintf(b, sizeof(b), "%.2f", gAccMax);   texte(b, 299, 212, MC_DATUM, 3, TFT_WHITE, TFT_BLACK, 100); p4GA = gaI; }
  if (gfI != p4GF) { snprintf(b, sizeof(b), "%.2f", gFreinMax); texte(b, 417, 212, MC_DATUM, 3, TFT_WHITE, TFT_BLACK, 100); p4GF = gfI; }

  // Entretien
  long r = entretienKmRestants();
  if (r != p4Ent) {
    uint16_t cr = (r <= 0) ? TFT_RED : ((r <= 500) ? COUL_ORANGE : TFT_GREEN);
    if (r >= 0) snprintf(b, sizeof(b), "Vidange dans %ld km", r);
    else snprintf(b, sizeof(b), "Vidange depassee de %ld km", -r);
    texte(b, 240, 289, MC_DATUM, 2, cr, TFT_BLACK, 440);
    p4Ent = r;
  }
}

// ==========================================
// GESTION LEDS
// ==========================================
void gererBandeauLEDs() {
  static unsigned long dernier = 0;
  if (millis() - dernier < 20) return;                // 50 images/s suffisent
  dernier = millis();
  effacerLeds();
  FastLED.setBrightness(modeNuit ? (uint8_t)((luminositeLeds * lumNuit) / 255) : luminositeLeds);

  // Moteur froid : même progression, mais avancée pour que tout clignote à rpmFroid
  int rpmLed = (int)rpmBrut;
  if (moteurFroid && rpmFroid < seuilRpmMax) rpmLed = std::max(rpmLed, seuilRpmMax - (rpmFroid - (int)rpmBrut) * 3);
  bool seuilMaxAtteint = (rpmLed >= seuilRpmMax);
  bool phaseRapide = (millis() / 150) % 2 == 0;     // alertes
  bool phaseCligno = (millis() / 250) % 2 == 0;     // clignotants

  for (int i = 0; i < NUM_LEDS; i++) {
    uint8_t role = roleLeds[i];
    uint32_t col = couleurLeds[i];

    // Shift light (rôles 0, 1, 2) : au RPM max, TOUTES ces LEDs clignotent
    if (role <= 2) {
      if (rpmLed >= rpmMinShift) {
        if (seuilMaxAtteint) {
          if (phaseRapide) leds[i] = col;
        } else if ((role == 0 && rpmLed >= rpmSeuilVert) ||
                   (role == 1 && rpmLed >= rpmSeuilRouge) ||
                   (role == 2 && rpmLed >= rpmSeuilBleu)) {
          leds[i] = col;
        }
      }
      continue;
    }

    // Voyants : allumés si actifs ; clignotent si l'option "Clignote" de la LED est cochée
    bool actif = false;
    switch (role) {
      case 3:  actif = clignotantGauche; break;
      case 4:  actif = clignotantDroit; break;
      case 5:  actif = (tempValide && tempEau > seuilSurchauffe); break;
      case 6:  actif = etatAlerteHuile; break;
      case 7:  actif = wifiApActif; break;
      case 8:  actif = feuxActifs; break;               // feux de croisement
      case 9:  actif = (essenceValide && niveauEssence < 15.0f); break;
      case 11: actif = pleinsPharesActifs; break;       // feux de route
      default: break;
    }
    if (alerteHuileActive) {                          // pression d'huile perdue : tous les voyants en rouge clignotant
      if (phaseRapide) leds[i] = CRGB(255, 0, 0);
      continue;
    }
    if (!actif) continue;
    bool phase = (role == 3 || role == 4) ? phaseCligno : phaseRapide;
    if (!clignoteLeds[i] || phase) leds[i] = col;
  }

  // Repérage depuis l'interface Web : seule la LED choisie clignote
  if (ledRepere >= 0) {
    if (millis() < ledRepereFin) {
      effacerLeds();
      if ((millis() / 120) % 2 == 0) leds[ledRepere] = ledRepereCouleur;
    } else {
      ledRepere = -1;
    }
  }
  envoyerLeds();
}

// ==========================================
// ANIMATION DE DÉMARRAGE : Austin Mini blanche sur fond noir
// ==========================================
#define ANIM_DEMARRAGE   1   // 1 = animation au démarrage, 0 = aucune

#if ANIM_DEMARRAGE
const int ANIM_W = 480;      // le sprite couvre toute la largeur (1 bit par pixel = 7 Ko)
const int ANIM_H = 180;
const int ANIM_Y = 36;

void arcSprite(TFT_eSprite &sp, int cx, int cy, int r, int a0, int a1) {
  int px = cx + (int)(r * cosf(a0 * DEG2RAD_F));
  int py = cy + (int)(r * sinf(a0 * DEG2RAD_F));
  for (int a = a0 + 10; a <= a1; a += 10) {
    int nx = cx + (int)(r * cosf(a * DEG2RAD_F));
    int ny = cy + (int)(r * sinf(a * DEG2RAD_F));
    sp.drawLine(px, py, nx, ny, 1);
    sp.drawLine(px, py + 1, nx, ny + 1, 1);
    px = nx;
    py = ny;
  }
}

// Silhouette de la Mini (d'après la photo), bitmap 1 bit de 400 x 169 pixels, avant à GAUCHE.
const int MINI_W = 400;
const int MINI_H = 169;
const uint8_t MINI_BMP[] PROGMEM = {
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFE, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
  0xFF, 0xFF, 0xFF, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x07, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
  0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
  0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xE0, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x3F, 0xFF, 0xFF, 0xFF, 0xFF, 0xFC,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x03, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xC0, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0xFF, 0xFF, 0xFF, 0xFF,
  0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x03, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
  0xFE, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x0F, 0xFF, 0xFF,
  0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x0F,
  0xFF, 0xFF, 0xFF, 0xE0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x1F,
  0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x80, 0x00,
  0x00, 0x00, 0x00, 0x7F, 0xFF, 0xFE, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x3F, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
  0xFF, 0xFF, 0xFF, 0xC0, 0x00, 0x01, 0xFF, 0xFF, 0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x3F, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
  0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFE, 0x07, 0xFF, 0xF8, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x7F, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
  0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFE, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
  0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xC0,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0xFE, 0x1F, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
  0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
  0xFF, 0xE0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0xFC, 0x03, 0xFF, 0xFF, 0xFF,
  0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
  0xFF, 0xFF, 0xFF, 0xF0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x03, 0xF8, 0x07, 0xFF,
  0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
  0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xF0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x07, 0xF0,
  0x07, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFC, 0x00, 0x00, 0x0F,
  0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xE7, 0xF8, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x0F, 0xF0, 0x0F, 0xFF, 0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0xF8, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x7F, 0xFF, 0xFF, 0xFF, 0xE3, 0xFC, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x1F, 0xE0, 0x0F, 0xFF, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x07, 0xFF,
  0xE0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0xF3, 0xFC, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x3F, 0xC0, 0x1F, 0xFE, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x01, 0xFF, 0xE0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x03, 0xFF, 0xF9, 0xFE, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x3F, 0x80, 0x3F, 0xFC, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0xFF, 0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xF8, 0xFF,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x7F, 0x00, 0x7F, 0xF8, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x7F, 0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x3F,
  0xFC, 0x7F, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xFE, 0x00, 0x7F, 0xF8, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x7F, 0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x1F, 0xFC, 0x7F, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0xFE, 0x00, 0xFF, 0xF0,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x3F, 0xC0, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x0F, 0xFE, 0x3F, 0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x03, 0xFC, 0x01,
  0xFF, 0xE0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x3F, 0xC0, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x07, 0xFF, 0x1F, 0xE0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x07,
  0xF8, 0x03, 0xFF, 0xE0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x3F, 0xC0, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x07, 0xFF, 0x0F, 0xF0, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x07, 0xF0, 0x03, 0xFF, 0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x3F,
  0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x03, 0xFF, 0x8F, 0xF0, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x0F, 0xE0, 0x07, 0xFF, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x3F, 0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0xFF, 0xC7, 0xF8, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x1F, 0xE0, 0x0F, 0xFF, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x3F, 0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xC3,
  0xFC, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x3F, 0xC0, 0x1F, 0xFF, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x3F, 0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x7F, 0xE1, 0xFC, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x7F, 0x80, 0x1F, 0xFE, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x1F, 0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x7F, 0xF1, 0xFE, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x7F, 0x00, 0x3F, 0xFC, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x1F, 0xC0, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x3F, 0xF0, 0xFF, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xFE, 0x00, 0x7F,
  0xF8, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x1F, 0xC0, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x1F, 0xF8, 0x7F, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0xFC,
  0x00, 0xFF, 0xF8, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x1F, 0xC0, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x1F, 0xF8, 0x3F, 0x80, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x03, 0xFC, 0x00, 0xFF, 0xF0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x1F,
  0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x0F, 0xFC, 0x3F, 0xC0, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x07, 0xF8, 0x01, 0xFF, 0xE0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x1F, 0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x07, 0xFE, 0x1F, 0xE0,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x0F, 0xF0, 0x03, 0xFF, 0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x1F, 0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x07, 0xFE,
  0x0F, 0xF0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x0F, 0xE0, 0x03, 0xFF, 0xC0, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x1F, 0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x03, 0xFF, 0x07, 0xF0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x1F, 0xC0, 0x07, 0xFF, 0x80, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x1F, 0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x03, 0xFF, 0x87, 0xF8, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x3F, 0x80, 0x0F, 0xFF, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x1F, 0xC0, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x01, 0xFF, 0x83, 0xFC, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x7F, 0x80, 0x0F, 0xFF,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x1F, 0xC0, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0xFF, 0xC1, 0xFE, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xFF, 0x00,
  0x1F, 0xFE, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x1F, 0xC0, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xE1, 0xFE, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01,
  0xFE, 0x00, 0x3F, 0xFC, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x1F,
  0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x7F, 0xE0, 0xFF, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x01, 0xFC, 0x00, 0x3F, 0xF8, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x1F, 0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x7F, 0xF0, 0x7F,
  0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x03, 0xF8, 0x00, 0x7F, 0xF8, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x1F, 0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x3F,
  0xF0, 0x3F, 0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x07, 0xF0, 0x00, 0xFF, 0xF0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x1F, 0xE0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x3F, 0xF8, 0x3F, 0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x0F, 0xF0, 0x01, 0xFF, 0xE0, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x1F, 0xE0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x1F, 0xFC, 0x1F, 0xE0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x1F, 0xE0, 0x03, 0xFF, 0xC0, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x1F, 0xE0, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x1F, 0xFC, 0x0F, 0xF0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x3F, 0xC0, 0x03, 0xFF, 0xC0,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x1F, 0xE0, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x0F, 0xFE, 0x07, 0xF8, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x3F, 0xC0, 0x0F,
  0xFF, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x1F, 0xE0, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x0F, 0xFF, 0x03, 0xFC, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x7F,
  0x80, 0x1F, 0xFF, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x1F,
  0xE0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x07, 0xFF, 0x03, 0xFC, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0xFF, 0x80, 0xFF, 0xFE, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x1F, 0xE0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x07, 0xFF, 0x81,
  0xFE, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x03, 0xFF, 0xFF, 0xFF, 0xFE, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x1F, 0xE0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x07,
  0xFF, 0xC0, 0xFF, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x3F, 0xFF, 0xFF, 0xFF, 0xFC, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x1F, 0xF0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x07, 0xFF, 0xC0, 0x7F, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x1F, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFC, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x1F, 0xF8, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x0F, 0xFF, 0xE0, 0x7F, 0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x03, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xC0, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x1F, 0xFC, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x0F, 0xFF, 0xE0, 0x3F, 0xE0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x07, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
  0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x80, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x1F, 0xFF, 0xF0, 0x1F, 0xF0, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x5F, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
  0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
  0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFD, 0x00, 0x00, 0x00, 0x3F, 0xFF, 0xF8, 0x1F, 0xF8, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x7F, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFE, 0x7F,
  0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
  0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFC,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x3F, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFE,
  0x00, 0x1F, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
  0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
  0xFF, 0xFE, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x03, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
  0x00, 0x00, 0x00, 0x0F, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
  0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
  0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x3F, 0xFF, 0xFF, 0xFF, 0xFF,
  0xF8, 0x00, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
  0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
  0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0xFF,
  0xFF, 0xF0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x03, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
  0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
  0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x07, 0xFF,
  0xFF, 0xFF, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x3E, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x0F, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
  0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xE0, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x1F, 0xFF, 0xFF, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x3E, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0xF0, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x3F, 0xFF, 0xFF, 0xF8, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x7F, 0xFF, 0xF0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x3C,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xF8, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x07, 0xF8, 0xFF, 0xFC, 0x00,
  0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x3C, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x78, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x03, 0xF9, 0xFF,
  0xFC, 0x00, 0x00, 0x00, 0x00, 0x01, 0xFF, 0xFC, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x3C, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x78, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01,
  0xFD, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00, 0x03, 0xFF, 0xE0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x3C, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x78, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00, 0x0F, 0xFF, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x3C, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x78, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x7F, 0xFF, 0xFF, 0x80, 0x00, 0x00, 0x00, 0x1F, 0xFC, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0xFC, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x78, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x1F, 0xFF, 0xFF, 0xC0, 0x00, 0x00, 0x00, 0x3F, 0xF0, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x3F, 0xFF, 0xFF, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x78, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x1F, 0xFF, 0xFF, 0xE0, 0x00, 0x00, 0x00, 0x7F,
  0xF0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x7F, 0xFF, 0xFF, 0xF8,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x78, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x0F, 0xFF, 0xFF, 0xE0, 0x00, 0x00,
  0x00, 0x7F, 0xF0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x7F, 0xFF,
  0xFF, 0xFC, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x78, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x07, 0xFF, 0x8F, 0xF0,
  0x00, 0x00, 0x00, 0xFF, 0xF0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x3F, 0xFF, 0xFF, 0xF8, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x78, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x03, 0xF8,
  0x07, 0xF8, 0x00, 0x00, 0x00, 0xFF, 0xF0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x07, 0xFF, 0xFE, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x38, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x01, 0xF8, 0x07, 0xF8, 0x00, 0x00, 0x01, 0xFF, 0xF0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x7C, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x38, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0xF8, 0x03, 0xFC, 0x00, 0x00, 0x01, 0xFD, 0xF0, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x7C, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x3C, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0xFC, 0x01, 0xFE, 0x00, 0x00, 0x01, 0xFD, 0xE0, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x78, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x3C, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x7E, 0x01, 0xFE, 0x00, 0x00, 0x01, 0xFD, 0xE0, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x7C, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x3C, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x3E, 0x00, 0xFF, 0x00, 0x00, 0x01, 0xF9,
  0xE0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x7C, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x3C, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x1F, 0x00, 0x7F, 0x80, 0x00,
  0x01, 0xF9, 0xE0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x78,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x3C, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x1F, 0x80, 0x7F,
  0x80, 0x00, 0x01, 0xF9, 0xE0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x78, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x3C, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x0F,
  0x80, 0x3F, 0xC0, 0x00, 0x01, 0xFD, 0xE0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x78, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x3C, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x07, 0xC0, 0x3F, 0xC0, 0x00, 0x01, 0xFD, 0xE0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x78, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x3C, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x07, 0xE0, 0x1F, 0xE0, 0x00, 0x01, 0xFF, 0xE0, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x0E, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x78, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x3C, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x03, 0xE0, 0x0F, 0xF0, 0x00, 0x01, 0xFF, 0xE0, 0x00, 0x00, 0x00,
  0x00, 0x1F, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00, 0x00, 0x78, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x3C, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0xF0, 0x0F, 0xFF, 0x80, 0x01, 0xFF, 0xE0, 0x00,
  0x00, 0x00, 0x01, 0xFF, 0xFF, 0xFF, 0xF0, 0x00, 0x00, 0x00, 0x00, 0x78, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x3C, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0xF0, 0x0F, 0xFF, 0x80, 0x00, 0xFF,
  0xE0, 0x00, 0x00, 0x00, 0x0F, 0xFF, 0xFF, 0xFF, 0xFE, 0x00, 0x00, 0x00, 0x00, 0x78, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x3C, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x0F, 0xF0, 0x00, 0x00, 0x00, 0xF8, 0x07, 0xFF, 0x80,
  0x00, 0xFF, 0xE0, 0x00, 0x00, 0x00, 0x7F, 0xFF, 0xFF, 0xFF, 0xFF, 0xC0, 0x00, 0x00, 0x00, 0x78,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x3C, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x03, 0xFF, 0xFF, 0xE0, 0x00, 0x00, 0xF8, 0x07,
  0xFF, 0x80, 0x00, 0x7F, 0xE0, 0x00, 0x00, 0x01, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xF0, 0x00, 0x00,
  0x00, 0x78, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x3C, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x1F, 0xFF, 0xFF, 0xFE, 0x00, 0x00,
  0x7C, 0x03, 0xFF, 0x80, 0x00, 0x3F, 0xE0, 0x00, 0x00, 0x07, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFC,
  0x00, 0x00, 0x00, 0x78, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x3C, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF,
  0xC0, 0x00, 0x7E, 0x01, 0xFF, 0x80, 0x00, 0x1F, 0xE0, 0x00, 0x00, 0x0F, 0xFF, 0xFF, 0xFF, 0xFF,
  0xFF, 0xFE, 0x00, 0x00, 0x00, 0x78, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x3C, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x03, 0xFF, 0xFF,
  0xFF, 0xFF, 0xF8, 0x00, 0x3E, 0x01, 0xFF, 0x80, 0x00, 0x0F, 0xE0, 0x00, 0x00, 0x3F, 0xFF, 0xFC,
  0x00, 0x00, 0xFF, 0xFF, 0x80, 0x00, 0x00, 0x78, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x3C, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x0F,
  0xFF, 0xFF, 0xFF, 0xFF, 0xFE, 0x00, 0x3F, 0x01, 0xFF, 0x80, 0x00, 0x07, 0xF0, 0x00, 0x00, 0x7F,
  0xFF, 0x80, 0x00, 0x00, 0x0F, 0xFF, 0xE0, 0x00, 0x00, 0x78, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x3C, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x3F, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x1F, 0x01, 0xFF, 0x80, 0x00, 0x07, 0xF0, 0x00,
  0x00, 0xFF, 0xFC, 0x00, 0x00, 0x00, 0x01, 0xFF, 0xF0, 0x00, 0x00, 0x78, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x3C, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x7F, 0xFF, 0xC0, 0x07, 0xFF, 0xFF, 0xC0, 0x1F, 0x80, 0xFF, 0xC0, 0x00, 0x07,
  0xF0, 0x00, 0x03, 0xFF, 0xF0, 0x00, 0x00, 0x00, 0x00, 0x7F, 0xF8, 0x00, 0x00, 0x78, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x3C, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xF8, 0x00, 0x00, 0x3F, 0xFF, 0xF0, 0x0F, 0x80, 0xFF, 0xC0,
  0x00, 0x07, 0xF0, 0x00, 0x07, 0xFF, 0xC0, 0x00, 0x00, 0x00, 0x00, 0x1F, 0xFC, 0x00, 0x00, 0x78,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x3C, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0xFF, 0xC0, 0x00, 0x00, 0x03, 0xFF, 0xF8, 0x0F, 0xC0,
  0xFF, 0xC0, 0x00, 0x03, 0xF0, 0x00, 0x0F, 0xFF, 0x00, 0x00, 0x00, 0x00, 0x00, 0x07, 0xFE, 0x00,
  0x00, 0x78, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x3C, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x07, 0xFF, 0x80, 0x00, 0x00, 0x00, 0xFF, 0xFC,
  0x07, 0xC0, 0xFF, 0xC0, 0x00, 0x03, 0xF0, 0x00, 0x1F, 0xFE, 0x00, 0x03, 0xFF, 0xE0, 0x00, 0x03,
  0xFF, 0x00, 0x00, 0x78, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x3C, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x0F, 0xFE, 0x00, 0x00, 0x00, 0x00,
  0x3F, 0xFE, 0x07, 0xC0, 0x7F, 0xC0, 0x00, 0x03, 0xF8, 0x00, 0x3F, 0xF8, 0x00, 0x3F, 0xFF, 0xFE,
  0x00, 0x00, 0xFF, 0x80, 0x00, 0x78, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x3C, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x1F, 0xFC, 0x00, 0x00,
  0x00, 0x00, 0x0F, 0xFF, 0x83, 0xE0, 0x7F, 0xC0, 0x00, 0x03, 0xF8, 0x00, 0x7F, 0xF0, 0x01, 0xFF,
  0xFF, 0xFF, 0xC0, 0x00, 0x7F, 0xC0, 0x00, 0x78, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x3C, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x3F, 0xF0,
  0x00, 0x00, 0x00, 0x00, 0x03, 0xFF, 0xC3, 0xE0, 0x7F, 0xC0, 0x00, 0x03, 0xF8, 0x00, 0xFF, 0xE0,
  0x07, 0xFF, 0xFF, 0xFF, 0xF0, 0x00, 0x3F, 0xC0, 0x00, 0x78, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x3C, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x3F, 0xE0, 0x00, 0x00, 0x00, 0x00, 0x01, 0xFF, 0xE1, 0xF0, 0x7F, 0xC0, 0x00, 0x0F, 0xF8, 0x00,
  0xFF, 0xC0, 0x1F, 0xFF, 0xFF, 0xFF, 0xF8, 0x00, 0x1F, 0xE0, 0x00, 0x78, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x3C, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x7F, 0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xF1, 0xF0, 0xFF, 0xC0, 0x00, 0x1F,
  0xF8, 0x01, 0xFF, 0x80, 0x3F, 0xFF, 0xFF, 0xFF, 0xFE, 0x00, 0x0F, 0xF0, 0x00, 0x78, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x3C, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0xFF, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x3F, 0xF9, 0xF8, 0xFF, 0xC0,
  0x00, 0x3F, 0xF8, 0x03, 0xFF, 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x80, 0x0F, 0xF0, 0x00, 0x78,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x3C, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0xFF, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x1F, 0xFC, 0xF8,
  0xFF, 0xC0, 0x00, 0x7F, 0xFC, 0x07, 0xFE, 0x01, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xC0, 0x07, 0xF8,
  0x00, 0x78, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x3C, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x03, 0xFE, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x0F,
  0xFE, 0xF8, 0xFF, 0xC0, 0x00, 0x3F, 0xFC, 0x07, 0xFC, 0x03, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xE0,
  0x03, 0xF8, 0x00, 0x78, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x3C, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x03, 0xFC, 0x00, 0x00, 0x7F, 0xFF, 0xC0,
  0x00, 0x07, 0xFE, 0xFC, 0xFF, 0x80, 0x3F, 0x9F, 0xFC, 0x0F, 0xF8, 0x07, 0xFF, 0xFF, 0xFF, 0xFF,
  0xFF, 0xF0, 0x03, 0xFC, 0x00, 0x78, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x3C, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x07, 0xFC, 0x00, 0x03, 0xFF,
  0xFF, 0xF8, 0x00, 0x03, 0xFF, 0x7C, 0xFE, 0xD0, 0x7F, 0xCF, 0xFC, 0x1F, 0xF8, 0x0F, 0xFF, 0xFF,
  0xE0, 0xFF, 0xFF, 0xF8, 0x01, 0xFC, 0x00, 0x78, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x3C, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x07, 0xF8, 0x00,
  0x0F, 0xFF, 0xFF, 0xFF, 0x00, 0x01, 0xFF, 0xFC, 0xFF, 0xF8, 0x7F, 0xC7, 0xFC, 0x1F, 0xF0, 0x1F,
  0xFF, 0xFC, 0x00, 0x07, 0xFF, 0xFC, 0x01, 0xFE, 0x00, 0x78, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x3C, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x0F,
  0xF0, 0x00, 0x3F, 0xFF, 0xFF, 0xFF, 0xC0, 0x00, 0xFF, 0xFE, 0xFF, 0xFC, 0xFF, 0xC3, 0xFC, 0x3F,
  0xE0, 0x3F, 0xFF, 0xE0, 0x00, 0x01, 0xFF, 0xFC, 0x01, 0xFE, 0x00, 0x78, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x3C, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x0F, 0xF0, 0x00, 0x7F, 0xFF, 0xFF, 0xFF, 0xE0, 0x00, 0xFF, 0xFE, 0xFF, 0xFC, 0xFF, 0xE3,
  0xFC, 0x3F, 0xE0, 0x7F, 0xFF, 0xC0, 0x00, 0x00, 0x7F, 0xFE, 0x00, 0xFE, 0x00, 0xF8, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x1E, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x1F, 0xE0, 0x01, 0xFF, 0xFF, 0xFF, 0xFF, 0xF8, 0x00, 0x7F, 0xFE, 0xFF, 0xFC,
  0xFF, 0xE3, 0xFC, 0x7F, 0xC0, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x3F, 0xFF, 0x00, 0xFF, 0xFF, 0xFF,
  0xE0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x1E, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x1F, 0xE0, 0x03, 0xFF, 0xFF, 0xFF, 0xFF, 0xFC, 0x00, 0x3F, 0xFF,
  0xFF, 0xFE, 0xFF, 0xE3, 0xFE, 0x7F, 0xC0, 0xFF, 0xFE, 0x00, 0x00, 0x00, 0x1F, 0xFF, 0x00, 0x7F,
  0xFF, 0xFF, 0xFF, 0xE0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x1E, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x3F, 0xC0, 0x07, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00,
  0x1F, 0xFF, 0xFF, 0xFE, 0xFF, 0xF3, 0xFF, 0xFF, 0x81, 0xFF, 0xF8, 0x00, 0x00, 0x00, 0x0F, 0xFF,
  0x80, 0x7F, 0xFF, 0xFF, 0xFF, 0xF0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x1E, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x3F, 0xC0, 0x0F, 0xFF, 0xFF, 0xFF, 0xFF,
  0xFF, 0x80, 0x1F, 0xFF, 0xFF, 0xFE, 0xFF, 0xFF, 0xFF, 0xFF, 0x81, 0xFF, 0xF0, 0x00, 0x00, 0x00,
  0x07, 0xFF, 0x80, 0x7F, 0xFF, 0xFF, 0xFF, 0xF0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x1E, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x3F, 0x80, 0x1F, 0xFF, 0xFF,
  0xFF, 0xFF, 0xFF, 0xC0, 0x0F, 0xFF, 0xFF, 0xFE, 0xFF, 0xFF, 0xFF, 0xFF, 0x03, 0xFF, 0xF0, 0x00,
  0x00, 0x00, 0x03, 0xFF, 0xC0, 0x3F, 0xFF, 0xFF, 0xF8, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x1E, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x7F, 0x80, 0x3F,
  0xFF, 0xF0, 0x01, 0xFF, 0xFF, 0xE0, 0x0F, 0xFF, 0xFF, 0xFE, 0xFB, 0xFF, 0xFF, 0xFF, 0x03, 0xFF,
  0xE0, 0x00, 0x00, 0x00, 0x03, 0xFF, 0xC0, 0x3F, 0xF0, 0xFC, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x1E, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x7F,
  0x80, 0x7F, 0xFF, 0xC0, 0x00, 0x3F, 0xFF, 0xF0, 0x0F, 0xFF, 0xFF, 0xFE, 0xFB, 0xFF, 0xFF, 0xFE,
  0x07, 0xFF, 0xC0, 0x00, 0x00, 0x00, 0x01, 0xFF, 0xE0, 0x3F, 0xE0, 0x7C, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x1E, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x7F, 0x00, 0xFF, 0xFF, 0x00, 0x00, 0x0F, 0xFF, 0xF0, 0x07, 0xFF, 0xFF, 0xFE, 0xF9, 0xFF,
  0xFF, 0xFE, 0x07, 0xFF, 0x80, 0x00, 0x00, 0x00, 0x01, 0xFF, 0xE0, 0x1F, 0xC0, 0x7C, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x1E, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0xFF, 0x00, 0xFF, 0xFC, 0x00, 0x00, 0x03, 0xFF, 0xF8, 0x07, 0xFF, 0xFF, 0xFE,
  0xF8, 0xFF, 0xFF, 0xFE, 0x0F, 0xFF, 0x80, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xE0, 0x1F, 0xE0, 0x7C,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x1E, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0xFF, 0x01, 0xFF, 0xF8, 0x00, 0x00, 0x01, 0xFF, 0xFC, 0x07, 0xFF,
  0xFF, 0xFF, 0xF8, 0x3F, 0xFF, 0xFE, 0x0F, 0xFF, 0x00, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xF0, 0x1F,
  0xF0, 0x7C, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x3C, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0xFE, 0x03, 0xFF, 0xF0, 0x00, 0x00, 0x00, 0xFF, 0xFC,
  0x03, 0xFF, 0xFF, 0xFF, 0xFB, 0xFF, 0xFF, 0xFE, 0x0F, 0xFF, 0x00, 0x00, 0x00, 0x00, 0x00, 0xFF,
  0xF0, 0x0F, 0xF0, 0xFC, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x7C, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0xFE, 0x03, 0xFF, 0xE0, 0x00, 0x00, 0x00,
  0x7F, 0xFE, 0x03, 0xFF, 0xFF, 0xFF, 0xFB, 0xFF, 0xFF, 0xFC, 0x1F, 0xFE, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x7F, 0xF0, 0x0F, 0xFC, 0xFE, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0xFC, 0x00, 0x00, 0x00, 0x00, 0x00, 0x03, 0xFE, 0x03, 0xFF, 0xC0, 0x00,
  0x00, 0x00, 0x3F, 0xFE, 0x03, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xF8, 0x1F, 0xFE, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x7F, 0xF0, 0x07, 0xFE, 0xFF, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0xFC, 0x00, 0x00, 0x00, 0x00, 0x00, 0x07, 0xFC, 0x07, 0xFF,
  0xC0, 0x00, 0x00, 0x00, 0x1F, 0xFF, 0x03, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xF0, 0x1F, 0xFE,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x7F, 0xF0, 0x07, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
  0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFE,
  0x07, 0xFF, 0x80, 0x00, 0x00, 0x00, 0x0F, 0xFF, 0x01, 0xFF, 0xF9, 0xFF, 0xFF, 0xFF, 0xFF, 0xC0,
  0x1F, 0xFC, 0x00, 0x00, 0x00, 0x00, 0x00, 0x7F, 0xF0, 0x03, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
  0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
  0xFF, 0xFE, 0x07, 0xFF, 0x00, 0x00, 0x00, 0x00, 0x0F, 0xFF, 0x81, 0xFF, 0xE0, 0xFF, 0xFF, 0xFE,
  0x3F, 0x80, 0x3F, 0xFC, 0x00, 0x00, 0x00, 0x00, 0x00, 0x7F, 0xF0, 0x03, 0xFF, 0xFF, 0xFF, 0xFF,
  0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
  0xFF, 0xFF, 0xFF, 0xFF, 0x0F, 0xFF, 0x00, 0x00, 0x00, 0x00, 0x07, 0xFF, 0x81, 0xFF, 0xC0, 0x7F,
  0xFF, 0xFF, 0x1F, 0x00, 0x3F, 0xFC, 0x00, 0x00, 0x00, 0x00, 0x00, 0x3F, 0xF0, 0x03, 0xFF, 0xFF,
  0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
  0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xE7, 0x8F, 0xFF, 0x00, 0x00, 0x00, 0x00, 0x07, 0xFF, 0xC1, 0xFF,
  0x80, 0x7F, 0x7F, 0xFF, 0xFF, 0x00, 0x3F, 0xFC, 0x00, 0x00, 0x00, 0x00, 0x00, 0x7F, 0xF0, 0x03,
  0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
  0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xC7, 0x8F, 0xFE, 0x00, 0x00, 0x00, 0x00, 0x03, 0xFF,
  0xC1, 0xFF, 0x00, 0x7F, 0x3F, 0xDF, 0xFE, 0x00, 0x3F, 0xFC, 0x00, 0x00, 0x00, 0x00, 0x00, 0x7F,
  0xF0, 0x07, 0x9F, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
  0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x83, 0xCF, 0xFE, 0x00, 0x00, 0x00, 0x00,
  0x03, 0xFF, 0xC1, 0xFE, 0x00, 0x7F, 0x1F, 0x8F, 0xFE, 0x00, 0x3F, 0xFC, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x7F, 0xF0, 0x0F, 0x03, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFD, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02, 0x1F, 0xFF, 0xFF, 0xFC, 0x03, 0xDF, 0xFE, 0x00, 0x00,
  0x00, 0x00, 0x01, 0xFF, 0xE1, 0xFC, 0x00, 0x3E, 0x06, 0x0F, 0xFE, 0x00, 0x3F, 0xFC, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x7F, 0xF0, 0x1E, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x03, 0xDF, 0xFC,
  0x00, 0x00, 0x00, 0x00, 0x01, 0xFF, 0xFF, 0xF8, 0x00, 0x3E, 0x00, 0x07, 0xFF, 0x00, 0x3F, 0xFC,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x7F, 0xF0, 0x3C, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x07,
  0xFF, 0xFC, 0x00, 0x00, 0x00, 0x00, 0x01, 0xFF, 0xFF, 0xF0, 0x00, 0x00, 0x00, 0x01, 0xFF, 0xC0,
  0x3F, 0xFC, 0x00, 0x00, 0x00, 0x00, 0x00, 0x7F, 0xF0, 0x78, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x0F, 0xFF, 0xFC, 0x00, 0x00, 0x00, 0x00, 0x01, 0xFF, 0xFF, 0xE0, 0x00, 0x00, 0x00, 0x00,
  0x7F, 0xF8, 0x3F, 0xFC, 0x00, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xF0, 0xF0, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x1F, 0xFF, 0xFC, 0x00, 0x00, 0x00, 0x00, 0x01, 0xFF, 0xFE, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x0F, 0xFF, 0xBF, 0xFE, 0x00, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xF3, 0xE0, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x1F, 0xFF, 0xFC, 0x00, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xF0, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x01, 0xFF, 0xFF, 0xFE, 0x00, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xFB, 0xC0,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x7F, 0xFF, 0xFC, 0x00, 0x00, 0x00, 0x00, 0x00, 0xFF,
  0xE0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x3F, 0xFF, 0xFE, 0x00, 0x00, 0x00, 0x00, 0x01, 0xFF,
  0xFF, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x0F, 0xFF, 0xFF, 0xFC, 0x00, 0x00, 0x00, 0x00,
  0x00, 0xFF, 0xE0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x07, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00,
  0x01, 0xFF, 0xFF, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x1F, 0xFC, 0x1F, 0xFE, 0x00, 0x00,
  0x00, 0x00, 0x00, 0xFF, 0xE0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0xFF, 0xFF, 0x00, 0x00,
  0x00, 0x00, 0x03, 0xFF, 0xFF, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x3F, 0x00, 0x1F, 0xFE,
  0x00, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xE0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x3F, 0xFF,
  0x80, 0x00, 0x00, 0x00, 0x07, 0xFF, 0xFF, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x3C, 0x00,
  0x0F, 0xFE, 0x00, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xE0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x0F, 0xFF, 0x80, 0x00, 0x00, 0x00, 0x07, 0xFF, 0x8F, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x07, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xC0, 0x00,
  0x78, 0x00, 0x0F, 0xFE, 0x00, 0x00, 0x00, 0x00, 0x01, 0xFF, 0xE0, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x07, 0xFF, 0xC0, 0x00, 0x00, 0x00, 0x0F, 0xFF, 0x87, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
  0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
  0xFF, 0xFF, 0xF0, 0x00, 0x0F, 0xFF, 0x00, 0x00, 0x00, 0x00, 0x01, 0xFF, 0xE0, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x07, 0xFF, 0xE0, 0x00, 0x00, 0x00, 0x1F, 0xFF, 0x03, 0xFF, 0xFF, 0xFF,
  0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
  0xFF, 0xFF, 0xFF, 0xFF, 0xF0, 0x00, 0x07, 0xFF, 0x00, 0x00, 0x00, 0x00, 0x01, 0xFF, 0xE0, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x03, 0xFF, 0xE0, 0x00, 0x00, 0x00, 0x3F, 0xFF, 0x00, 0xFF,
  0xFF, 0xFF, 0xE0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x07, 0xFF, 0x80, 0x00, 0x00, 0x00, 0x03, 0xFF,
  0xE0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x03, 0xFF, 0xF0, 0x00, 0x00, 0x00, 0x7F, 0xFE,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x07, 0xFF, 0x80, 0x00, 0x00, 0x00,
  0x03, 0xFF, 0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0xFF, 0xFC, 0x00, 0x00, 0x00,
  0xFF, 0xFC, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x03, 0xFF, 0xC0, 0x00,
  0x00, 0x00, 0x07, 0xFF, 0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xFE, 0x00,
  0x00, 0x03, 0xFF, 0xFC, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x03, 0xFF,
  0xC0, 0x00, 0x00, 0x00, 0x07, 0xFF, 0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xFF,
  0xFF, 0x00, 0x00, 0x0F, 0xFF, 0xF8, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x03, 0xFF, 0xE0, 0x00, 0x00, 0x00, 0x07, 0xFF, 0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x7F, 0xFF, 0xC0, 0x00, 0x3F, 0xFF, 0xF0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x01, 0xFF, 0xF0, 0x00, 0x00, 0x00, 0x0F, 0xFF, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x3F, 0xFF, 0xFC, 0x01, 0xFF, 0xFF, 0xE0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x01, 0xFF, 0xF0, 0x00, 0x00, 0x00, 0x1F, 0xFF, 0x80, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x1F, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xC0, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xF8, 0x00, 0x00, 0x00, 0x3F, 0xFF, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x1F, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x80, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x7F, 0xFC, 0x00, 0x00, 0x00, 0x7F, 0xFF,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x0F, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x7F, 0xFF, 0x00, 0x00, 0x00,
  0xFF, 0xFE, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x03, 0xFF, 0xFF, 0xFF, 0xFF,
  0xFE, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x3F, 0xFF, 0x80,
  0x00, 0x01, 0xFF, 0xFE, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0xFF, 0xFF,
  0xFF, 0xFF, 0xF8, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x1F,
  0xFF, 0xE0, 0x00, 0x07, 0xFF, 0xFC, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x7F, 0xFF, 0xFF, 0xFF, 0xF0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x0F, 0xFF, 0xF8, 0x00, 0x1F, 0xFF, 0xF8, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x3F, 0xFF, 0xFF, 0xFF, 0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x0F, 0xFF, 0xFF, 0x81, 0xFF, 0xFF, 0xF0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x0F, 0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x03, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xF0, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x03, 0xFF, 0xFF, 0xFC, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xE0, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x3F, 0xFF, 0xC0, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xC0,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x7F, 0xFF, 0xFF, 0xFF,
  0xFF, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x3F, 0xFF,
  0xFF, 0xFF, 0xFE, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x0F, 0xFF, 0xFF, 0xFF, 0xFC, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x03, 0xFF, 0xFF, 0xFF, 0xF0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x1F, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0xFF, 0xF8, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00,
};

// Dessine la Mini avec son coin haut-gauche en (ox, 0). La route défile sous les roues.
void dessinerMiniSprite(TFT_eSprite &sp, int ox, float defilement, bool phares) {
  sp.fillSprite(0);
  const int octetsParLigne = MINI_W / 8;
  for (int y = 0; y < MINI_H; y++) {
    int runDebut = -1;
    for (int x = 0; x <= MINI_W; x++) {
      bool allume = false;
      if (x < MINI_W) allume = (pgm_read_byte(&MINI_BMP[y * octetsParLigne + (x >> 3)]) & (0x80 >> (x & 7))) != 0;
      if (allume && runDebut < 0) runDebut = x;
      if (!allume && runDebut >= 0) {
        int a = ox + runDebut, b = ox + x - 1;           // pixels écran du segment
        if (b >= 0 && a < ANIM_W) {
          if (a < 0) a = 0;
          if (b > ANIM_W - 1) b = ANIM_W - 1;
          sp.drawFastHLine(a, y, b - a + 1, 1);
        }
        runDebut = -1;
      }
    }
  }

  // Route avec traits qui défilent vers la droite (la voiture avance vers la gauche)
  const int yRoute = MINI_H;
  sp.drawFastHLine(0, yRoute, ANIM_W, 1);
  int dec = (int)defilement % 60;
  for (int x = -60 + dec; x < ANIM_W; x += 60) {
    int a = x, b = x + 24;
    if (b < 0 || a >= ANIM_W) continue;
    if (a < 0) a = 0;
    if (b > ANIM_W - 1) b = ANIM_W - 1;
    sp.drawFastHLine(a, yRoute + 6, b - a + 1, 1);
  }

  // Faisceau du phare, une fois arrêtée
  if (phares) {
    for (int k = -2; k <= 2; k++) sp.drawLine(ox + 4, 80, 0, 80 + k * 26, 1);
  }
}

void animationDemarrage() {
  tft.fillScreen(TFT_BLACK);

  TFT_eSprite voiture = TFT_eSprite(&tft);
  voiture.setColorDepth(1);
  bool spriteOk = (voiture.createSprite(ANIM_W, ANIM_H) != nullptr);
  if (spriteOk) voiture.setBitmapColor(TFT_WHITE, TFT_BLACK);

  const unsigned long DUREE_ROUTE = 1800;   // la Mini arrive
  const unsigned long DUREE_TOTALE = 4300;
  const int xFin = (480 - 400) / 2;      // position finale (centrée)     // position finale de la voiture
  const char* titre = "AUSTIN MINI";
  const int nbLettres = 11;

  float roue = 0.0f;
  int lettresAffichees = -1;
  bool sousTitre = false;
  unsigned long t0 = millis();

  while (millis() - t0 < DUREE_TOTALE) {
    if (digitalRead(PIN_PAGE_BTN) == LOW) break;      // un appui sur le bouton passe l'animation
    unsigned long t = millis() - t0;
    float p = (t < DUREE_ROUTE) ? (float)t / (float)DUREE_ROUTE : 1.0f;
    float e = 1.0f - (1.0f - p) * (1.0f - p);          // freinage progressif
    int x = 480 - (int)((480 - xFin) * e);   // arrive de la droite, avant vers la gauche
    roue += 38.0f * (1.0f - p) + 2.0f;
    bool phares = (t > DUREE_ROUTE);

    if (spriteOk) {
      dessinerMiniSprite(voiture, x, roue, phares);
      voiture.pushSprite(0, ANIM_Y);
    }

    // Titre lettre par lettre
    if (t > DUREE_ROUTE) {
      int n = (int)((t - DUREE_ROUTE) / 90);
      if (n > nbLettres) n = nbLettres;
      if (n != lettresAffichees) {
        lettresAffichees = n;
        char buf[16];
        strncpy(buf, titre, n);
        buf[n] = 0;
        texte(buf, 240, 238, MC_DATUM, 3, TFT_WHITE, TFT_BLACK, 220);
      }
      if (!sousTitre && n >= nbLettres) {
        sousTitre = true;
        texte("COSMOPOLITAN", 240, 276, MC_DATUM, 2, TFT_DARKGREY, TFT_BLACK);
      }
    }

    // Bandeau de LEDs : comète blanche pendant l'arrivée, puis remplissage depuis les extrémités
    effacerLeds();
    FastLED.setBrightness(luminositeLeds);
    if (t < DUREE_ROUTE) {
      int pos = (int)(p * (NUM_LEDS + 4));
      for (int k = 0; k < 4; k++) {
        int idx = pos - k;
        if (idx >= 0 && idx < NUM_LEDS) leds[idx] = CRGB(255 >> (k * 2), 255 >> (k * 2), 255 >> (k * 2));
      }
    } else {
      int n = (int)((t - DUREE_ROUTE) / 150);
      if (n > NUM_LEDS / 2) n = NUM_LEDS / 2;
      for (int k = 0; k < n; k++) {
        leds[k] = couleurLeds[k];
        leds[NUM_LEDS - 1 - k] = couleurLeds[NUM_LEDS - 1 - k];
      }
    }
    envoyerLeds();
  }

  if (spriteOk) voiture.deleteSprite();
  effacerLeds();
  envoyerLeds();
  tft.fillScreen(TFT_BLACK);
}
#endif

// ==========================================
// SUIVI DES TRAJETS
// ==========================================
bool trajetEnCours = false;
unsigned long trajetDebutMs = 0, trajetDernierMouvementMs = 0, trajetDernierSaveMs = 0;
double trajetDistKm = 0.0;
float trajetVmax = 0.0f, trajetEauMax = 0.0f, trajetEssenceDebut = 0.0f;
char trajetDate[12] = "?";
char trajetHeure[8] = "--:--";

String formaterTrajet(unsigned long dureeS, double dist, float vmax, float eauMax, float essDebut, float essFin,
                      const char* date, const char* heure) {
  float h = dureeS / 3600.0f;
  float vmoy = (h > 0.001f) ? (float)(dist / h) : 0.0f;
  char buf[160];
  snprintf(buf, sizeof(buf), "%s;%s;%lu;%.1f;%.0f;%.0f;%.0f;%.0f;%.0f",
           date, heure, (dureeS + 30) / 60, dist, vmax, vmoy, eauMax, essDebut, essFin);
  return String(buf);
}

// Sauvegarde du trajet en cours (la coupure du contact éteint l'ESP32 sans prévenir)
void sauvegarderTrajetEnCours() {
  preferences.begin("trajet", false);
  preferences.putBool("on", true);
  preferences.putUInt("dur", (trajetDernierMouvementMs - trajetDebutMs) / 1000);
  preferences.putFloat("dist", (float)trajetDistKm);
  preferences.putFloat("vmax", trajetVmax);
  preferences.putFloat("eau", trajetEauMax);
  preferences.putFloat("es0", trajetEssenceDebut);
  preferences.putFloat("es1", niveauEssence);
  preferences.putString("date", trajetDate);
  preferences.putString("heure", trajetHeure);
  preferences.end();
  trajetDernierSaveMs = millis();
}

// Au démarrage : un trajet interrompu par la coupure du contact est ajouté au journal
void recupererTrajetInterrompu() {
  preferences.begin("trajet", false);
  if (preferences.getBool("on", false)) {
    unsigned long dur = preferences.getUInt("dur", 0);
    float dist = preferences.getFloat("dist", 0.0f);
    float vmax = preferences.getFloat("vmax", 0.0f);
    float eau = preferences.getFloat("eau", 0.0f);
    float es0 = preferences.getFloat("es0", 0.0f);
    float es1 = preferences.getFloat("es1", 0.0f);
    String date = preferences.getString("date", "?");
    String heure = preferences.getString("heure", "--:--");
    if (dist >= 0.1f) ajouterLigneJournal(formaterTrajet(dur, dist, vmax, eau, es0, es1, date.c_str(), heure.c_str()));
    preferences.putBool("on", false);
  }
  preferences.end();
}

void demarrerTrajet() {
  trajetEnCours = true;
  trajetDebutMs = millis();
  trajetDernierMouvementMs = trajetDebutMs;
  trajetDernierSaveMs = trajetDebutMs;
  trajetDistKm = 0.0;
  trajetVmax = 0.0f;
  trajetEauMax = tempValide ? tempEau : 0.0f;
  trajetEssenceDebut = niveauEssence;
  if (gps.date.isValid() && gps.date.year() >= 2024)
    snprintf(trajetDate, sizeof(trajetDate), "%04d-%02d-%02d", gps.date.year(), gps.date.month(), gps.date.day());
  else
    snprintf(trajetDate, sizeof(trajetDate), "?");
  if (horlogeSynchro) {
    long sec = horlogeSecondes();
    snprintf(trajetHeure, sizeof(trajetHeure), "%02d:%02d", (int)(sec / 3600), (int)((sec / 60) % 60));
  } else {
    snprintf(trajetHeure, sizeof(trajetHeure), "--:--");
  }
}

// Fin normale : arrêt de plus de 5 minutes
void terminerTrajet() {
  if (trajetDistKm >= 0.1) {
    ajouterLigneJournal(formaterTrajet((trajetDernierMouvementMs - trajetDebutMs) / 1000, trajetDistKm, trajetVmax,
                                       trajetEauMax, trajetEssenceDebut, niveauEssence, trajetDate, trajetHeure));
  }
  preferences.begin("trajet", false);
  preferences.putBool("on", false);
  preferences.end();
  trajetEnCours = false;
}

void gererJournalTrajet() {
  static unsigned long dernier = 0;
  unsigned long maintenant = millis();
  unsigned long dt = maintenant - dernier;
  if (dt < 1000) return;
  dernier = maintenant;
  if (dt > 5000) dt = 5000;

  float v = vitesseGpsKmph;
  if (!trajetEnCours) {
    if (v > 5.0f) demarrerTrajet();
    return;
  }
  if (v > 2.0f) trajetDistKm += v * (dt / 3600000.0);
  if (v > trajetVmax) trajetVmax = v;
  if (tempValide && tempEau > trajetEauMax) trajetEauMax = tempEau;
  if (v > 3.0f) trajetDernierMouvementMs = maintenant;

  if (maintenant - trajetDernierSaveMs >= 30000) sauvegarderTrajetEnCours();
  if (maintenant - trajetDernierMouvementMs > 300000) terminerTrajet();
}

// ==========================================
// LUMINOSITÉ AUTOMATIQUE
// ==========================================
void gererLuminosite() {
  static unsigned long dernier = 0;
  static int dernierEcrit = -1;
  if (millis() - dernier < 100) return;
  dernier = millis();

  modeNuit = (lumAuto && (feuxActifs || pleinsPharesActifs)) || (lumSoleil && soleilCouche);
  int cible = modeNuit ? lumNuit : lumJour;
  if (lumCourante < cible) { lumCourante += 10; if (lumCourante > cible) lumCourante = cible; }
  else if (lumCourante > cible) { lumCourante -= 10; if (lumCourante < cible) lumCourante = cible; }

  if (lumCourante != dernierEcrit) {
    analogWrite(PIN_BACKLIGHT, lumCourante);
    dernierEcrit = lumCourante;
  }
}

// ==========================================
// CHRONO 0-100 + RECORDS
// ==========================================
void gererPerformance() {
  float v = vitesseGpsKmph;

  if (v > vitesseMaxRecord && v < 220.0f && (gpsOk || modeDemo)) { vitesseMaxRecord = v; recordsModifies = true; }
  if (v > 5.0f) {                                   // les G à l'arrêt ou presque sont du bruit
    if (fabsf(gLat) < 2.5f && fabsf(gLat) > gLatMax) { gLatMax = fabsf(gLat); recordsModifies = true; }
    if (gLong < 2.5f && gLong > gAccMax)             { gAccMax = gLong;       recordsModifies = true; }
    if (gLong > -2.5f && -gLong > gFreinMax)         { gFreinMax = -gLong;    recordsModifies = true; }
  }

  // Le GPS ne donne qu'une vitesse par seconde : le départ et le passage à 100 sont interpolés entre deux mesures.
  static float vPrec = 0.0f;
  static unsigned long tPrec = 0;
  static bool departAffine = false;
  static unsigned long departMin = 0;
  if (nouvelleVitesse || modeDemo) {
    unsigned long t = millis();
    switch (chronoEtat) {
      case CH_ATTENTE:
        if (v < 1.5f) chronoEtat = CH_PRET;
        break;
      case CH_PRET:
        if (v >= 3.0f) {
          chronoEtat = CH_COURS;
          chronoDebutMs = t;
          chronoDuree = 0.0f;
          chronoRecord = false;
          departAffine = false;
          if (departMin == 0) departMin = t;
        } else if (v < 1.5f) {
          departMin = t;                              // dernière mesure à l'arrêt : le départ vient après
        }
        break;
      case CH_COURS:
        if (!departAffine && v > vPrec + 0.05f && t > tPrec && tPrec >= departMin) {
          // on prolonge la pente d'accélération jusqu'à 0 km/h
          float recul = vPrec * (float)(t - tPrec) / (v - vPrec);
          unsigned long depart = tPrec - (unsigned long)constrain(recul, 0.0f, (float)(tPrec - departMin));
          chronoDebutMs = depart;
          departAffine = true;
        }
        if (v >= 100.0f) {
          float part = (v > vPrec) ? (100.0f - vPrec) / (v - vPrec) : 1.0f;
          unsigned long passage = tPrec + (unsigned long)(constrain(part, 0.0f, 1.0f) * (float)(t - tPrec));
          chronoDuree = (passage - chronoDebutMs) / 1000.0f;
          chronoEtat = CH_FINI;
          if (meilleur0100 <= 0.0f || chronoDuree < meilleur0100) {
            meilleur0100 = chronoDuree;
            chronoRecord = true;
            recordsModifies = true;
          }
        } else if (v < 1.5f) {                        // arrêt avant 100 : abandon
          chronoEtat = CH_PRET;
          chronoDuree = 0.0f;
        }
        break;
      case CH_FINI:
        if (v < 1.5f) chronoEtat = CH_PRET;
        break;
    }
    vPrec = v;
    tPrec = t;
  }
  // Signal GPS perdu pendant un chrono : résultat faux, on annule
  if (!modeDemo && chronoEtat == CH_COURS && millis() - derniereVitesseMs > 2500) {
    chronoEtat = CH_ATTENTE;
    chronoDuree = 0.0f;
  }

  // Enregistrement en flash à l'arrêt (jamais en roulant, jamais plus d'une fois toutes les 10 s)
  if (recordsModifies && v < 1.5f && millis() - derniereSauvRecordsMs > 10000) sauvegarderRecords();
}

// ==========================================
// RAPPEL D'ENTRETIEN AU DÉMARRAGE
// ==========================================
void afficherRappelEntretien() {
  long r = entretienKmRestants();
  if (r > 300) return;
  bool depasse = (r <= 0);
  uint16_t col = depasse ? TFT_RED : COUL_ORANGE;
  char b[48];
  tft.fillScreen(TFT_BLACK);
  tft.fillRoundRect(30, 50, 420, 220, 14, col);
  texte("ENTRETIEN", 240, 105, MC_DATUM, 5, TFT_WHITE, col);
  if (depasse) snprintf(b, sizeof(b), "Vidange depassee de %ld km", -r);
  else snprintf(b, sizeof(b), "Vidange dans %ld km", r);
  texte(b, 240, 175, MC_DATUM, 2, TFT_WHITE, col);
  texte("Bouton = continuer", 240, 225, MC_DATUM, 2, TFT_WHITE, col);
  unsigned long t0 = millis();
  while (millis() - t0 < 6000) {
    if (digitalRead(PIN_PAGE_BTN) == LOW) break;
    delay(20);
  }
  while (digitalRead(PIN_PAGE_BTN) == LOW) delay(10);   // attend le relâchement
  delay(50);
}

// ==========================================
// ALERTE SURCHAUFFE MOTEUR (plein écran, clignotante)
// ==========================================
void afficherAlerte(const char* msg) {
  // Texte rouge par-dessus la page (fond transparent, ombre noire pour rester lisible)
  tft.setTextDatum(MC_DATUM);
  tft.setTextSize(4);
  tft.setTextColor(TFT_BLACK);
  tft.drawString(msg, 242, 162);
  tft.drawString(msg, 238, 158);
  tft.setTextColor(TFT_RED);
  tft.drawString(msg, 240, 160);
  tft.setTextDatum(TL_DATUM);
}

// ==========================================
// SETUP
// ==========================================
void setup() {
  Serial.begin(115200);
  delay(500);

  pinMode(PIN_PAGE_BTN, INPUT_PULLUP);
  pinMode(PIN_WIFI_BTN, INPUT_PULLUP);
  pinMode(PIN_OIL, INPUT_PULLUP);
  pinMode(PIN_RPM, INPUT_PULLUP);
  pinMode(PIN_IND_L, INPUT_PULLUP);
  pinMode(PIN_IND_R, INPUT_PULLUP);
  pinMode(PIN_LIGHTS, INPUT_PULLUP);
  pinMode(PIN_HIGH_BEAM, INPUT_PULLUP);

  pinMode(PIN_BACKLIGHT, OUTPUT);
  analogWrite(PIN_BACKLIGHT, 255);

  tft.init();
  tft.setRotation(1);
  tft.fillScreen(TFT_BLACK);

  pinMode(PIN_VBAT, INPUT);

  // Réglages enregistrés + LEDs (nécessaires pour l'animation de démarrage)
  chargerDonneesFlash();
  initialiserJournal();
  recupererTrajetInterrompu();
  if (entretienKmDernier < 0.0) {          // premier démarrage : l'entretien est compté à partir d'aujourd'hui
    entretienKmDernier = kilometrageTotal;
    sauvegarderConfigGenerale();
  }
  FastLED.addLeds<WS2812B, PIN_LED_DATA, GRB>(ledsSortie, NUM_LEDS);
  FastLED.setBrightness(luminositeLeds);


#if ANIM_DEMARRAGE
  animationDemarrage();
#endif

  if (!modeDemo) afficherRappelEntretien();
  dernierRpmVuMs = millis();

  attachInterrupt(digitalPinToInterrupt(PIN_RPM), ISR_CompteTours, FALLING);

  gpsSerial.begin(9600, SERIAL_8N1, PIN_GPS_RX, PIN_GPS_TX);

  Wire.begin(PIN_SDA, PIN_SCL);
  if (mpu.begin()) {
    mpu.setAccelerometerRange(MPU6050_RANGE_2_G);
    mpuOk = true;
  } else {
    mpuOk = false;
  }

  dessinerFondPage1();
  dernierePageAffichee = 1;
}

// ==========================================
// MODE DEMO : simulation d'un cycle de conduite (36 s en boucle)
// ==========================================
void simulerDemo() {
  static unsigned long dernierMs = 0;
  unsigned long ms = millis();
  float dt = (dernierMs == 0) ? 0.0f : (ms - dernierMs) / 1000.0f;
  if (dt > 0.5f) dt = 0.0f;     // reprise après une pause du mode démo
  dernierMs = ms;

  const float CYCLE = 36.0f;
  float t = fmodf(ms / 1000.0f, CYCLE);

  // Vitesse : ralenti, accélération 0->120, décélération 120->0, ralenti
  float vit, acc;
  if (t < 2.0f)        { vit = 0.0f;                          acc = 0.0f;  }
  else if (t < 22.0f)  { vit = (t - 2.0f) * 6.0f;             acc = 0.35f; }
  else if (t < 34.0f)  { vit = 120.0f - (t - 22.0f) * 10.0f;  acc = -0.45f; }
  else                 { vit = 0.0f;                          acc = 0.0f;  }
  vitesseGpsKmph = vit;

  // Rapport et régime selon la vitesse
  const float bas[4]  = {0.0f, 25.0f, 50.0f, 80.0f};
  const float haut[4] = {25.0f, 50.0f, 80.0f, 125.0f};
  int rapport = 0;
  if (vit > 3.0f) {
    rapport = 1;
    for (int g = 3; g >= 0; g--) {
      if (vit >= bas[g]) { rapport = g + 1; break; }
    }
    float f = (vit - bas[rapport - 1]) / (haut[rapport - 1] - bas[rapport - 1]);
    rpmBrut = 2000 + (unsigned int)(f * 5600.0f);
  } else {
    rpmBrut = 900 + (unsigned int)(60.0f * sinf(t * 9.0f)) + (t < 2.0f ? 0 : 0);
  }
  rapportEngage = rapport;

  // Température d'eau : part à froid (45 °C), dépasse 100 °C en fin de cycle (test alerte)
  tempEau = 45.0f + 63.0f * (0.5f + 0.5f * sinf(t * 2.0f * PI / CYCLE - 1.2f));

  // Essence : descend de 100 % à 10 % en 3 cycles puis repart
  float cyc = fmodf(ms / 1000.0f, CYCLE * 3.0f) / (CYCLE * 3.0f);
  niveauEssence = 100.0f - 90.0f * cyc;

  // Voyants
  etatAlerteHuile    = (t < 2.0f);                 // pression d'huile basse au démarrage
  vBatterie = (t < 2.0f) ? 11.7f : 14.0f + 0.3f * sinf(t * 0.5f);   // batterie : basse au démarrage, puis charge
  feuxActifs         = (t > 1.0f);
  clignotantGauche   = (t > 4.0f && t < 10.0f);
  clignotantDroit    = (t > 14.0f && t < 20.0f);
  pleinsPharesActifs = (t > 24.0f && t < 30.0f);

  // Forces G
  gLong = acc;
  gLat  = (vit > 3.0f) ? 0.6f * sinf(t * 0.9f) : 0.0f;

  // Compteurs (en RAM seulement)
  double d = (vit / 3600.0f) * dt;
  kilometrageTotal += d;
  tripPartiel += d;

  gpsOk = true;

  // Horloge fictive en démo : 08:30 au démarrage
  if (!horlogeSynchro) {
    horlogeBaseSec = 8L * 3600L + 30L * 60L;
    horlogeBaseMs = millis();
    horlogeSynchro = true;
  }
}

// ==========================================
// CALCUL DU RAPPORT ENGAGÉ (régime + vitesse GPS + rapports de boîte)
// ==========================================
void calculerRapportEngage() {
  static int candidat = -1;
  static unsigned long debutCandidat = 0;

  float vit = vitesseGpsKmph;
  int nouveau;

  if (vit < 3.0f || rpmBrut < 300) {
    nouveau = 0;                                   // quasi à l'arrêt => point mort
    ratioMesure = 0.0f;
  } else {
    // ratio total = régime x circonférence(m) x 60 / (1000 x vitesse)
    ratioMesure = ((float)rpmBrut * (circRoueMm / 1000.0f) * 0.06f) / vit;
    int meilleur = -1;
    float meilleurEcart = 1e9f;
    for (int g = 0; g < 4; g++) {
      float ratioG = ratioBoite[g] * ratioPont;
      float ecart = fabsf(ratioMesure / ratioG - 1.0f);
      if (ecart < meilleurEcart) { meilleurEcart = ecart; meilleur = g + 1; }
    }
    // Écart trop grand (embrayage, patinage, vitesse GPS en retard) : on garde le rapport actuel
    nouveau = (meilleurEcart < 0.20f) ? meilleur : -1;
  }

  if (nouveau < 0) { candidat = -1; return; }

  if (nouveau != candidat) {
    candidat = nouveau;
    debutCandidat = millis();
  } else if (nouveau != rapportEngage && millis() - debutCandidat >= 400) {
    rapportEngage = nouveau;                       // stable depuis 400 ms => on valide
  }
}

// ==========================================
// CAPTEURS
// ==========================================
bool calibrationFaite(const float* mv) {           // les valeurs d'usine ne correspondent à aucune vraie sonde
  return !(mv[0] == 0.0f && mv[1] == 1650.0f && mv[2] == 3300.0f);
}

void lireCapteurs() {
  static unsigned long dernier = 0;
  static bool premiere = true;
  unsigned long maintenant = millis();
  if (!premiere && maintenant - dernier < 50) return;
  float dt = premiere ? 0.05f : (maintenant - dernier) / 1000.0f;
  dernier = maintenant;

  float mvT = (float)analogReadMilliVolts(PIN_TEMP);
  float mvF = (float)analogReadMilliVolts(PIN_FUEL);
  float vLue = (analogReadMilliVolts(PIN_VBAT) / 1000.0f) * vbatFacteur;

  // Fil coupé ou en court-circuit : tension collée au 3,3 V ou à la masse
  bool tOk = calibrationFaite(tempMv) && mvT > 20.0f && mvT < 3100.0f;
  bool fOk = calibrationFaite(fuelMv) && mvF < 3100.0f;

  float tInst = interpoler3(mvT, tempMv, tempDeg);
  float fInst = interpoler3(mvF, fuelMv, fuelPct);
  if (!tempValide || modeDemo) tempEau = tInst;
  else tempEau += (tInst - tempEau) * constrain(dt / 1.0f, 0.0f, 1.0f);

  // Essence : très amortie en roulant (le carburant bouge dans le réservoir), plus vive à l'arrêt
  float tau = (vitesseGpsKmph > 3.0f) ? 20.0f : 3.0f;
  if (!essenceValide || modeDemo) niveauEssence = fInst;
  else niveauEssence += (fInst - niveauEssence) * constrain(dt / tau, 0.0f, 1.0f);

  if (premiere || modeDemo) vBatterie = vLue;
  else vBatterie += (vLue - vBatterie) * constrain(dt / 0.5f, 0.0f, 1.0f);

  tempValide = tOk;
  essenceValide = fOk;
  premiere = false;
}

void lireAccelerometre() {
  static unsigned long dernier = 0;
  if (!mpuOk || millis() - dernier < 20) return;
  dernier = millis();
  sensors_event_t a, g, t;
  if (!mpu.getEvent(&a, &g, &t)) return;
  float ax = (a.acceleration.x - offsetX) / 9.80665f;
  float ay = (a.acceleration.y - offsetY) / 9.80665f;
  if (gyroEchange) { float tmp = ax; ax = ay; ay = tmp; }
  if (gyroInvLat) ax = -ax;
  if (gyroInvLong) ay = -ay;
  gLat  += (ax - gLat) * 0.15f;                    // lissage ~0,12 s : les bosses ne font plus de faux records
  gLong += (ay - gLong) * 0.15f;
}

// Pression d'huile basse alors que le moteur tourne depuis plus de 3 s : alerte plein écran
void gererAlerteHuile() {
  static unsigned long tourneDepuis = 0, basseDepuis = 0;
  unsigned long m = millis();
  if (modeDemo || rpmBrut < 500) tourneDepuis = m;
  if (!etatAlerteHuile) basseDepuis = m;
  bool defaut = (m - tourneDepuis > 3000) && (m - basseDepuis > 1000);
  if (defaut && !alerteHuileActive && !alerteHuileAcquittee) alerteHuileActive = true;
  if (!defaut) {
    alerteHuileAcquittee = false;
    if (alerteHuileActive) { alerteHuileActive = false; dernierePageAffichee = -1; }
  }
}

// ==========================================
// MOTEUR FROID, CHARGE, AUTONOMIE, COUCHER DU SOLEIL
// ==========================================
void gererMoteurFroid() {
  if (seuilFroid <= 0 || !tempValide || moteurCoupe) { moteurFroid = false; return; }
  if (tempEau < seuilFroid) moteurFroid = true;
  else if (tempEau > seuilFroid + 3) moteurFroid = false;      // écart pour ne pas clignoter autour du seuil
}

// L'alternateur charge peu au ralenti : on ne compte que le temps au-dessus de 1200 tr/min.
void gererCharge() {
  static unsigned long dernier = 0;
  static float duree = 0.0f;
  unsigned long m = millis();
  if (m - dernier < 200) return;
  float dt = (m - dernier) / 1000.0f;
  dernier = m;
  if (dt > 1.0f) dt = 1.0f;

  bool possible = !modeDemo && seuilCharge > 0.0f && !moteurCoupe && vBatterie > 6.0f;   // sous 6 V : fil de mesure débranché
  if (!possible || vBatterie >= seuilCharge + 0.2f) {
    duree = 0.0f;
    if (alerteChargeActive) dernierePageAffichee = -1;
    alerteChargeActive = false;
    if (defautCharge) { p1Vbat = -1; p2Vbat = -1; }
    defautCharge = false;
    return;
  }
  if (vBatterie < seuilCharge && rpmBrut >= 1200) duree += dt;
  if (duree >= 15.0f && !defautCharge) {
    defautCharge = true;
    alerteChargeActive = true;
    p1Vbat = -1; p2Vbat = -1;
  }
}

void gererAutonomie() {
  static unsigned long dernier = 0, rouleDepuis = 0;
  unsigned long m = millis();
  if (vitesseGpsKmph < 20.0f) rouleDepuis = m;
  if (m - dernier < 1000) return;
  dernier = m;
  if (!essenceValide) { autonomieKm = -1; return; }

  // Consommation réelle : mesurée chaque fois que la jauge a perdu 20 %, hors plein
  if (!modeDemo && m - rouleDepuis > 60000) {
    if (consoRefPct < 0.0f || niveauEssence > consoRefPct + 8.0f || kilometrageTotal < consoRefKm) {
      consoRefPct = niveauEssence;                 // premier relevé, ou plein détecté
      consoRefKm = kilometrageTotal;
      sauvegarderConso();
    } else if (consoRefPct - niveauEssence >= 20.0f) {
      double km = kilometrageTotal - consoRefKm;
      float c = (km > 30.0) ? (float)((consoRefPct - niveauEssence) * reservoirL / km) : 0.0f;
      if (c > 3.0f && c < 20.0f) consoMoy = consoMoy * 0.6f + c * 0.4f;
      consoRefPct = niveauEssence;
      consoRefKm = kilometrageTotal;
      sauvegarderConso();
    }
  }

  // 3 L gardés en réserve : la jauge est imprécise près du vide
  float litres = niveauEssence * reservoirL / 100.0f - 3.0f;
  float km = (litres > 0.0f) ? litres * 100.0f / consoMoy : 0.0f;
  if (autonomieKm < 0 || fabsf(km - (autonomieKm + 5)) > 8.0f) autonomieKm = ((int)km / 10) * 10;   // au pas de 10 km, stable
}

// Hauteur du soleil (degrés) : jour de l'année, heure UTC, latitude, longitude
float hauteurSoleil(int jourAnnee, float heureUtc, float lat, float lon) {
  float g = 2.0f * PI / 365.0f * (jourAnnee - 1 + (heureUtc - 12.0f) / 24.0f);
  float eq = 229.18f * (0.000075f + 0.001868f * cosf(g) - 0.032077f * sinf(g) - 0.014615f * cosf(2 * g) - 0.040849f * sinf(2 * g));
  float dec = 0.006918f - 0.399912f * cosf(g) + 0.070257f * sinf(g) - 0.006758f * cosf(2 * g) + 0.000907f * sinf(2 * g)
              - 0.002697f * cosf(3 * g) + 0.00148f * sinf(3 * g);
  float angle = ((heureUtc * 60.0f + eq + 4.0f * lon) / 4.0f - 180.0f) * DEG2RAD_F;
  float la = lat * DEG2RAD_F;
  return asinf(constrain(sinf(la) * sinf(dec) + cosf(la) * cosf(dec) * cosf(angle), -1.0f, 1.0f)) / DEG2RAD_F;
}

void gererSoleil() {
  static unsigned long dernier = 0;
  static bool calcule = false;
  if (modeDemo || !lumSoleil) { soleilCouche = false; calcule = false; return; }
  if (calcule && millis() - dernier < 20000) return;
  if (!(gps.date.isValid() && gps.time.isValid() && gps.date.year() >= 2024 && gps.time.age() < 5000)) return;   // on garde le dernier état connu
  static const int cumul[12] = {0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334};
  int mois = constrain((int)gps.date.month(), 1, 12);
  int jour = cumul[mois - 1] + gps.date.day();
  if (gps.date.year() % 4 == 0 && mois > 2) jour++;
  float lat = 43.12f, lon = 5.93f;                 // Toulon, en attendant la position GPS
  if (gps.location.isValid()) { lat = gps.location.lat(); lon = gps.location.lng(); }
  float h = hauteurSoleil(jour, gps.time.hour() + gps.time.minute() / 60.0f, lat, lon);
  soleilCouche = (h < -0.8f);
  calcule = true;
  dernier = millis();
}

// ==========================================
// LOOP
// ==========================================
void loop() {
  if (wifiApActif) {
    server.handleClient();
  }

  while (gpsSerial.available() > 0) {
    char c = gpsSerial.read();
    gps.encode(c);
    dernierOctetGpsRecu = millis();
  }

  if (millis() - dernierOctetGpsRecu < 3000) {
    gpsOk = true;
  } else {
    gpsOk = false;
  }

  nouvelleVitesse = false;
  if (gps.speed.isUpdated() && gps.speed.isValid()) {
    float v = gps.speed.kmph();
    vitesseGpsKmph = (v < 1.5f) ? 0.0f : v;        // bruit du GPS à l'arrêt
    derniereVitesseMs = millis();
    nouvelleVitesse = true;
  }
  // Signal perdu (tunnel, antenne) : sans ça, la dernière vitesse restait figée et l'odomètre continuait de tourner
  if (!modeDemo && millis() - derniereVitesseMs > 3000) vitesseGpsKmph = 0.0f;

  if (!modeDemo) synchroniserHorloge();

  if (!modeDemo) mettreAJourOdometre();

  etatAlerteHuile    = entreeActive(0);
  clignotantGauche   = entreeActive(1);
  clignotantDroit    = entreeActive(2);
  feuxActifs         = entreeActive(3);
  pleinsPharesActifs = entreeActive(4);

  lireCapteurs();
  calculerRpm();

  if (rpmBrut > 0) { dernierRpmVuMs = millis(); moteurCoupe = false; }
  else if (millis() - dernierRpmVuMs > 2000) moteurCoupe = true;

  if (!modeDemo) calculerRapportEngage();

  lireAccelerometre();

  if (modeDemo) simulerDemo();
  if (modeDemo) { moteurCoupe = false; dernierRpmVuMs = millis(); tempValide = true; essenceValide = true; }   // en démo, le moteur est « allumé »
  if (!modeDemo) gererJournalTrajet();
  gererMoteurFroid();
  gererCharge();
  gererAutonomie();
  gererSoleil();
  gererPerformance();
  gererLuminosite();

  // Alerte surchauffe moteur : se déclenche au-dessus du seuil, se réarme 3 °C en dessous
  static unsigned long chaudDepuis = 0;
  if (!tempValide || tempEau <= seuilSurchauffe) chaudDepuis = millis();
  if (!alerteTempActive && !alerteTempAcquittee && millis() - chaudDepuis > 2000) {     // 2 s de suite : pas d'alerte sur un parasite
    alerteTempActive = true;
    alerteRedessiner = true;
  }
  if (!tempValide || tempEau < seuilSurchauffe - 3) {
    alerteTempAcquittee = false;
    if (alerteTempActive) {
      alerteTempActive = false;
      dernierePageAffichee = -1;          // redessine la page
    }
  }

  gererAlerteHuile();

  static unsigned long tempsAppuiBtn = 0;
  static bool boutonEnCours = false;
  bool etatBtn = digitalRead(PIN_PAGE_BTN);

  if (etatBtn == LOW && !boutonEnCours) {
    boutonEnCours = true;
    tempsAppuiBtn = millis();
  } 
  else if (etatBtn == HIGH && boutonEnCours) {
    unsigned long dureeAppui = millis() - tempsAppuiBtn;
    boutonEnCours = false;

    if (dureeAppui >= 2000) {
      tripPartiel = 0.0;          // appui long : trip partiel + performances remis à zéro
      sauvegarderOdometre();
      effacerRecords();
      if (pageActuelle == 4) {
        dessinerFondPage3();
      }
    } else if (dureeAppui > 40) {
      if (alerteHuileActive) {             // un appui acquitte l'alerte d'huile
        alerteHuileActive = false;
        alerteHuileAcquittee = true;
        dernierePageAffichee = -1;
      } else if (alerteTempActive) {       // un appui acquitte l'alerte de surchauffe
        alerteTempActive = false;
        alerteTempAcquittee = true;
        dernierePageAffichee = -1;
      } else if (alerteChargeActive) {     // le message disparaît, le badge CHARGE reste
        alerteChargeActive = false;
        dernierePageAffichee = -1;
      } else {
        pageActuelle++;
        if (pageActuelle > 4) pageActuelle = 1;
      }
    }
  }

  static bool etatPrecedentWifiBtn = HIGH;
  bool etatWifiBtn = digitalRead(PIN_WIFI_BTN);
  if (etatWifiBtn == LOW && etatPrecedentWifiBtn == HIGH) {
    delay(40);
    if (!wifiApActif) {
      demarrerWiFiAP();
    } else {
      arreterWiFiAP();
    }
  }
  etatPrecedentWifiBtn = etatWifiBtn;

  if (pageActuelle != dernierePageAffichee) {
    switch (pageActuelle) {
      case 1: dessinerFondPage1(); break;
      case 2: dessinerFondPage2(); break;
      case 3: dessinerFondPage4(); break;      // page 3 = performance
      case 4: dessinerFondPage3(); break;      // page 4 = réglages / système
    }
    dernierePageAffichee = pageActuelle;
  }

  gererBandeauLEDs();

  static unsigned long dernierRafraichissement = 0;
  if (millis() - dernierRafraichissement > 100) {
    switch (pageActuelle) {
      case 1: actualiserPage1(); break;
      case 2: actualiserPage2(); break;
      case 3: actualiserPage4(); break;
      case 4: actualiserPage3(); break;
    }
    if (alerteHuileActive) afficherAlerte("PRESSION D'HUILE");
    else if (alerteTempActive) afficherAlerte("SURCHAUFFE MOTEUR");
    else if (alerteChargeActive) afficherAlerte("DEFAUT DE CHARGE");     // par-dessus la page, redessiné après chaque mise à jour
    dernierRafraichissement = millis();
  }
}
