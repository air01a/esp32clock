#include <WiFi.h>
#include <BLE.h>
#include <Preferences.h>
#include "time.h"
#include <sys/time.h>
#include "driver/touch_sens.h"
#include "secrets.h"
#include <Wire.h>
#include "RTClib.h"
#include <Adafruit_GFX.h>
#include <Adafruit_ST7789.h>
#include <SPI.h>
#include <Fonts/FreeSansBold24pt7b.h>
#include <Fonts/FreeSans9pt7b.h>
#include <Fonts/FreeMono9pt7b.h>


// === CONFIGURATION ===
// ST7789 screen pins
#define TFT_MOSI 23
#define TFT_SCLK 18
#define TFT_CS   15
#define TFT_DC    2
#define TFT_RST   4
#define TFT_BLK   5

// Bouton tactile : fil sur GPIO 32 (canal tactile T9)
#define TOUCH_CHANNEL 9

// Wi-Fi + NTP
const char* WIFI_SSID = WIFI_SSID_VALUE;
const char* WIFI_PASSWORD = WIFI_PASSWORD_VALUE;
const char* NTP_SERVER = "pool.ntp.org";
const char* TIMEZONE = "CET-1CEST,M3.5.0,M10.5.0/3";

// Bluetooth (BLE, service UART Nordic) actif après le démarrage et après un
// appui long pour régler les paramètres, puis éteint. Commandes : voir handleCommand().
// À chaque connexion, un code à 6 chiffres s'affiche à l'écran et doit être
// envoyé avant tout réglage.
const char* BLE_NAME = "Horloge ESP32";
const unsigned long BLE_WINDOW_MS = 5UL * 60 * 1000;

// Day/Night parameters : valeurs par défaut, modifiables en Bluetooth
// (enregistrées dans la mémoire NVS)
const int DAY_START_H = 9;
const int DAY_START_M = 00;
const int DAY_END_H = 19;
const int DAY_END_M = 45;
// Soleil haut dans le ciel entre ces heures (début inclus, fin exclue)
const int SUN_HIGH_START_H = 11;
const int SUN_HIGH_END_H = 15;
// Tests : 0 = automatique (selon l'heure), 1 = jour soleil bas,
// 2 = nuit, 3 = jour soleil haut
const int FORCE_DAY_NIGHT = 0;

// Display options
const bool SHOW_DAY_INSTEAD_OF_DATE = false;
const bool IS_24H_FORMAT = false;   // par défaut, modifiable en Bluetooth
// Mode d'affichage par défaut, modifiable en Bluetooth
enum DisplayMode { DISPLAY_DIGITAL, DISPLAY_ANALOG, DISPLAY_BUTTON };
const DisplayMode DISPLAY_MODE = DISPLAY_BUTTON;   // DISPLAY_BUTTON : bascule par appui court

// Custom colors (RGB565)
#define RGB565(r, g, b) ((uint16_t)((((r) & 0xF8) << 8) | (((g) & 0xFC) << 3) | ((b) >> 3)))

// Ciel (dégradé du haut vers l'horizon)
#define COLOR_SKY_DAY_TOP        RGB565( 40, 115, 215)
#define COLOR_SKY_DAY_BOTTOM     RGB565(175, 220, 250)
#define COLOR_SKY_NIGHT_TOP      RGB565(  4,   8,  30)
#define COLOR_SKY_NIGHT_BOTTOM   RGB565( 50,  40, 105)
// Panneau central (heure + date)
#define COLOR_PANEL_DAY          RGB565( 22,  55, 115)
#define COLOR_PANEL_NIGHT        RGB565( 14,  16,  48)
#define COLOR_PANEL_BORDER_DAY   RGB565(150, 200, 245)
#define COLOR_PANEL_BORDER_NIGHT RGB565( 85,  90, 160)
// Astres et nuages
#define COLOR_SUN                RGB565(255, 200,   0)
#define COLOR_SUN_CORE           RGB565(255, 235, 130)
#define COLOR_MOON               RGB565(245, 242, 220)
#define COLOR_MOON_CRATER        RGB565(205, 202, 185)
#define COLOR_STARS              0xFFFF
#define COLOR_STAR_DIM           RGB565(170, 175, 210)
#define COLOR_CLOUD              0xFFFF
#define COLOR_CLOUD_SHADE        RGB565(205, 222, 242)
// Paysage
#define COLOR_HILL_BACK_DAY      RGB565( 95, 175,  85)
#define COLOR_HILL_FRONT_DAY     RGB565( 50, 135,  60)
#define COLOR_HILL_BACK_NIGHT    RGB565( 22,  45,  60)
#define COLOR_HILL_FRONT_NIGHT   RGB565( 10,  26,  36)
#define COLOR_HOUSE_DAY          RGB565(240, 225, 200)
#define COLOR_HOUSE_NIGHT        RGB565( 35,  35,  55)
#define COLOR_ROOF_DAY           RGB565(200,  70,  55)
#define COLOR_ROOF_NIGHT         RGB565( 55,  30,  45)
#define COLOR_WINDOW_DAY         RGB565(130, 190, 235)
#define COLOR_WINDOW_NIGHT       RGB565(255, 210,  90)
#define COLOR_DOOR               RGB565(125,  75,  45)
// Texte
#define COLOR_TIME               0xFFE0
#define COLOR_SCHOOL             0xFDA0
#define COLOR_OFFDAY             0x87F0
#define COLOR_SHADOW             RGB565(  4,   8,  22)

// === GLOBAL OBJECTS ===
Adafruit_ST7789 tft = Adafruit_ST7789(TFT_CS, TFT_DC, TFT_RST);
RTC_DS3231 rtc;

// State variables
int lastHour = -1;
int lastMinute = -1;
int lastDay = -1;
int lastWasNight = -1;
int lastSunHigh = -1;
unsigned long lastNTPSync = 0;
const unsigned long NTP_SYNC_INTERVAL = 7UL * 24 * 60 * 60 * 1000;
int lastNTPAttemptDay = -1;

// Réglages (minutes depuis minuit), chargés depuis la NVS
int dayStartMin = DAY_START_H * 60 + DAY_START_M;
int dayEndMin = DAY_END_H * 60 + DAY_END_M;
int displayMode = DISPLAY_MODE;
bool is24h = IS_24H_FORMAT;

int forceDayNight = FORCE_DAY_NIGHT;
bool analogDisplay = DISPLAY_MODE == DISPLAY_ANALOG;
// Forçage jour/nuit fait au doigt : valable jusqu'au prochain changement automatique
bool touchDayNightOverride = false;
bool overrideAutoNight = false;

unsigned long lastClockUpdate = 0;

// === RTC ===
const uint8_t DS3231_ADDR = 0x68;
const int RTC_STUCK_LIMIT = 3;   // lectures consécutives avec les mêmes secondes

static uint8_t bcd2dec(uint8_t v) { return (v >> 4) * 10 + (v & 0x0F); }

// Lecture du DS3231 avec vérification de chaque étape I2C et des valeurs lues.
// RTClib ignore les erreurs I2C et renvoie alors la dernière heure lue,
// ce qui fige l'affichage.
bool readRTC(DateTime &out) {
  Wire.beginTransmission(DS3231_ADDR);
  Wire.write((uint8_t)0x00);
  if (Wire.endTransmission() != 0) return false;
  if (Wire.requestFrom(DS3231_ADDR, (uint8_t)7) != 7) return false;

  uint8_t b[7];
  for (int i = 0; i < 7; i++) b[i] = Wire.read();

  int s  = bcd2dec(b[0] & 0x7F);
  int m  = bcd2dec(b[1] & 0x7F);
  int h  = bcd2dec(b[2] & 0x3F);
  int d  = bcd2dec(b[4] & 0x3F);
  int mo = bcd2dec(b[5] & 0x1F);
  int y  = bcd2dec(b[6]) + 2000;
  if (s > 59 || m > 59 || h > 23 || d < 1 || d > 31 || mo < 1 || mo > 12) return false;

  out = DateTime(y, mo, d, h, m, s);
  return true;
}

// Réinitialise le bus I2C (débloque le contrôleur de l'ESP32 après un parasite).
void resetI2C() {
  Wire.end();
  delay(10);
  Wire.begin();
}

// Heure de l'horloge interne de l'ESP32 (valide seulement si elle a été réglée).
bool readSystemTime(DateTime &out) {
  struct tm t;
  if (!getLocalTime(&t, 10)) return false;
  out = DateTime(t.tm_year + 1900, t.tm_mon + 1, t.tm_mday,
                 t.tm_hour, t.tm_min, t.tm_sec);
  return true;
}

// Règle l'horloge interne de l'ESP32 depuis le RTC (heure locale).
void setSystemTimeFromRTC(const DateTime &dt) {
  struct tm t = {};
  t.tm_year = dt.year() - 1900;
  t.tm_mon  = dt.month() - 1;
  t.tm_mday = dt.day();
  t.tm_hour = dt.hour();
  t.tm_min  = dt.minute();
  t.tm_sec  = dt.second();
  t.tm_isdst = -1;
  struct timeval tv = { mktime(&t), 0 };
  settimeofday(&tv, nullptr);
}

// Heure courante : RTC si la lecture est fiable, sinon horloge interne.
bool getCurrentTime(DateTime &out) {
  static int lastSecond = -1;
  static int sameSecondCount = 0;

  bool ok = readRTC(out);
  if (ok) {
    if (out.second() == lastSecond) {
      sameSecondCount++;
    } else {
      sameSecondCount = 0;
      lastSecond = out.second();
    }
    if (sameSecondCount >= RTC_STUCK_LIMIT) {
      Serial.println("⚠️ RTC figé (secondes inchangées)");
      ok = false;
    }
  }

  if (ok) return true;

  Serial.println("⚠️ Lecture RTC échouée, réinitialisation I2C");
  resetI2C();
  return readSystemTime(out);
}

// === LAYOUT ===
const int SCREEN_W = 240;
const int SCREEN_H = 320;

const int PANEL_X = 14, PANEL_Y = 78, PANEL_W = 212, PANEL_H = 138, PANEL_R = 16;
const int INNER_X = PANEL_X + 8, INNER_W = PANEL_W - 16;   // zone effaçable dans le panneau
const int TIME_BASELINE = 130;
const int TIME_CLEAR_Y = 86, TIME_CLEAR_H = 66;
const int SEPARATOR_Y = 158;
const int DATE_BASELINE = 190;
const int DATE_CLEAR_Y = 166, DATE_CLEAR_H = 42;

// Cadran à aiguilles (entre le soleil haut et les étoiles du bas)
const int DIAL_CX = 120, DIAL_CY = 148, DIAL_R = 72;

// === COLOR HELPERS ===

// Mélange deux couleurs RGB565 (t de 0 à 255)
uint16_t lerp565(uint16_t a, uint16_t b, int t) {
  int ar = (a >> 11) & 0x1F, ag = (a >> 5) & 0x3F, ab = a & 0x1F;
  int br = (b >> 11) & 0x1F, bg = (b >> 5) & 0x3F, bb = b & 0x1F;
  int r = ar + (br - ar) * t / 255;
  int g = ag + (bg - ag) * t / 255;
  int bl = ab + (bb - ab) * t / 255;
  return (uint16_t)((r << 11) | (g << 5) | bl);
}

uint16_t skyColorAt(int y, bool isNight) {
  if (y < 0) y = 0;
  if (y >= SCREEN_H) y = SCREEN_H - 1;
  uint16_t top = isNight ? COLOR_SKY_NIGHT_TOP : COLOR_SKY_DAY_TOP;
  uint16_t bottom = isNight ? COLOR_SKY_NIGHT_BOTTOM : COLOR_SKY_DAY_BOTTOM;
  return lerp565(top, bottom, y * 255 / (SCREEN_H - 1));
}

// === GRAPHIC FUNCTIONS ===

void drawSky(bool isNight) {
  for (int y = 0; y < SCREEN_H; y++) {
    tft.drawFastHLine(0, y, SCREEN_W, skyColorAt(y, isNight));
  }
}

void drawSun(int x, int y, int r) {
  uint16_t sky = skyColorAt(y, false);
  // Halo en anneaux fondus dans le ciel
  tft.fillCircle(x, y, r + 16, lerp565(sky, 0xFFFF, 70));
  tft.fillCircle(x, y, r + 9,  lerp565(sky, COLOR_SUN_CORE, 170));
  tft.fillCircle(x, y, r, COLOR_SUN);
  tft.fillCircle(x - 4, y - 4, r - 9, COLOR_SUN_CORE);
}

// Croissant de lune dessiné ligne par ligne : la partie "coupée" laisse voir
// le dégradé du ciel au lieu d'un disque de couleur unie.
void drawMoon(int cx, int cy, int r) {
  const int cutDx = 9, cutDy = -6, cutR = r - 3;
  for (int dy = -r; dy <= r; dy++) {
    int half = (int)sqrtf((float)(r * r - dy * dy));
    int x0 = cx - half, x1 = cx + half;

    int cdy = dy - cutDy;
    if (abs(cdy) > cutR) {
      tft.drawFastHLine(x0, cy + dy, x1 - x0 + 1, COLOR_MOON);
      continue;
    }
    int chalf = (int)sqrtf((float)(cutR * cutR - cdy * cdy));
    int c0 = cx + cutDx - chalf, c1 = cx + cutDx + chalf;
    if (c0 > x0) tft.drawFastHLine(x0, cy + dy, min(x1, c0 - 1) - x0 + 1, COLOR_MOON);
    if (c1 < x1) tft.drawFastHLine(max(x0, c1 + 1), cy + dy, x1 - max(x0, c1 + 1) + 1, COLOR_MOON);
  }
  // Cratères sur la partie éclairée
  tft.fillCircle(cx - 11, cy + 3, 3, COLOR_MOON_CRATER);
  tft.fillCircle(cx - 5, cy + 12, 2, COLOR_MOON_CRATER);
  tft.fillCircle(cx - 14, cy - 5, 2, COLOR_MOON_CRATER);
}

// Étoiles : au-dessus du panneau et entre le panneau et les collines
const int STARS[][2] = {
  {18, 20}, {60, 44}, {100, 14}, {140, 50}, {205, 24}, {226, 60},
  {36, 66}, {170, 12}, {84, 64}, {122, 32}, {190, 70},
  {22, 232}, {62, 226}, {104, 234}, {140, 228}
};
const int NUM_STARS = sizeof(STARS) / sizeof(STARS[0]);

// size 0 : point ; 1 : petite étoile ; 2 : étoile scintillante en croix
void drawStar(int i, int size) {
  int x = STARS[i][0], y = STARS[i][1];
  // Effacer avec le dégradé du ciel
  for (int dy = -4; dy <= 4; dy++) {
    tft.drawFastHLine(x - 4, y + dy, 9, skyColorAt(y + dy, true));
  }
  if (size == 0) {
    tft.drawPixel(x, y, COLOR_STAR_DIM);
  } else if (size == 1) {
    tft.fillRect(x - 1, y, 3, 1, COLOR_STAR_DIM);
    tft.fillRect(x, y - 1, 1, 3, COLOR_STAR_DIM);
    tft.drawPixel(x, y, COLOR_STARS);
  } else {
    tft.drawFastHLine(x - 4, y, 9, COLOR_STAR_DIM);
    tft.drawFastVLine(x, y - 4, 9, COLOR_STAR_DIM);
    tft.fillRect(x - 1, y - 1, 3, 3, COLOR_STARS);
  }
}

int baseStarSize(int i) { return i % 3 == 0 ? 2 : (i % 3 == 1 ? 1 : 0); }

void drawStars() {
  for (int i = 0; i < NUM_STARS; i++) drawStar(i, baseStarSize(i));
}

// Fait scintiller une étoile différente à chaque appel (nuit uniquement)
void twinkleStars() {
  static int current = -1;
  if (current >= 0) drawStar(current, baseStarSize(current));
  current = random(NUM_STARS);
  drawStar(current, baseStarSize(current) == 2 ? 1 : 2);
}

void drawCloud(int x, int y, int s) {
  for (int pass = 0; pass < 2; pass++) {
    uint16_t c = pass == 0 ? COLOR_CLOUD_SHADE : COLOR_CLOUD;
    int o = pass == 0 ? 3 : 0;
    tft.fillCircle(x - s, y + o, s * 2 / 3, c);
    tft.fillCircle(x, y - s / 3 + o, s, c);
    tft.fillCircle(x + s, y + o, s * 3 / 4, c);
    tft.fillRoundRect(x - s - s * 2 / 3, y + o, 2 * s + s * 2 / 3 + s * 3 / 4, s * 2 / 3 + 1, s / 3, c);
  }
}

int backHillY(int x)  { return 255 - (int)(14 * sinf(x * 0.022f + 0.6f)); }
int frontHillY(int x) { return 286 - (int)(10 * sinf(x * 0.030f + 2.5f)); }

void drawHouse(bool isNight) {
  const int left = 34, right = 62;
  int base = SCREEN_H;
  for (int x = left; x <= right; x++) base = min(base, frontHillY(x));   // point le plus haut du sol
  int wallTop = base - 20;
  int mid = (left + right) / 2;

  // Les murs descendent jusqu'en bas : la colline de devant les recouvre ensuite
  tft.fillRect(left, wallTop, right - left + 1, SCREEN_H - wallTop, isNight ? COLOR_HOUSE_NIGHT : COLOR_HOUSE_DAY);
  tft.fillTriangle(left - 5, wallTop, right + 5, wallTop, mid, wallTop - 16, isNight ? COLOR_ROOF_NIGHT : COLOR_ROOF_DAY);
  tft.fillRect(left + 4, wallTop + 5, 9, 7, isNight ? COLOR_WINDOW_NIGHT : COLOR_WINDOW_DAY);
  tft.fillRect(mid + 3, wallTop + 6, 8, 14, isNight ? COLOR_HOUSE_NIGHT : COLOR_DOOR);
  if (isNight) {
    // Halo de la fenêtre allumée
    tft.drawRect(left + 3, wallTop + 4, 11, 9, lerp565(COLOR_HOUSE_NIGHT, COLOR_WINDOW_NIGHT, 90));
  }
}

void drawLandscape(bool isNight) {
  uint16_t back = isNight ? COLOR_HILL_BACK_NIGHT : COLOR_HILL_BACK_DAY;
  uint16_t front = isNight ? COLOR_HILL_FRONT_NIGHT : COLOR_HILL_FRONT_DAY;
  for (int x = 0; x < SCREEN_W; x++) {
    int y = backHillY(x);
    tft.drawFastVLine(x, y, SCREEN_H - y, back);
  }
  drawHouse(isNight);
  for (int x = 0; x < SCREEN_W; x++) {
    int y = frontHillY(x);
    tft.drawFastVLine(x, y, SCREEN_H - y, front);
  }
}

void drawPanel(bool isNight) {
  uint16_t panel = isNight ? COLOR_PANEL_NIGHT : COLOR_PANEL_DAY;
  uint16_t border = isNight ? COLOR_PANEL_BORDER_NIGHT : COLOR_PANEL_BORDER_DAY;
  uint16_t shadow = lerp565(skyColorAt(PANEL_Y + PANEL_H / 2, isNight), 0x0000, 90);

  tft.fillRoundRect(PANEL_X + 3, PANEL_Y + 4, PANEL_W, PANEL_H, PANEL_R, shadow);
  tft.fillRoundRect(PANEL_X, PANEL_Y, PANEL_W, PANEL_H, PANEL_R, panel);
  tft.drawRoundRect(PANEL_X, PANEL_Y, PANEL_W, PANEL_H, PANEL_R, border);
  tft.drawRoundRect(PANEL_X + 1, PANEL_Y + 1, PANEL_W - 2, PANEL_H - 2, PANEL_R - 1, lerp565(panel, border, 110));

  // Séparateur entre l'heure et la date
  const int sepW = 90;
  int sepX = (SCREEN_W - sepW) / 2;
  tft.drawFastHLine(sepX, SEPARATOR_Y, sepW, lerp565(panel, border, 150));
  tft.fillCircle(sepX, SEPARATOR_Y, 2, border);
  tft.fillCircle(sepX + sepW, SEPARATOR_Y, 2, border);
}

void drawDial(bool isNight) {
  uint16_t border = isNight ? COLOR_PANEL_BORDER_NIGHT : COLOR_PANEL_BORDER_DAY;
  uint16_t shadow = lerp565(skyColorAt(DIAL_CY, isNight), 0x0000, 90);

  tft.fillCircle(DIAL_CX + 3, DIAL_CY + 4, DIAL_R, shadow);
  tft.fillCircle(DIAL_CX, DIAL_CY, DIAL_R, isNight ? COLOR_PANEL_NIGHT : COLOR_PANEL_DAY);
  tft.drawCircle(DIAL_CX, DIAL_CY, DIAL_R, border);
}

void drawScene(bool isNight, bool sunHigh) {
  drawSky(isNight);
  if (isNight) {
    drawStars();
    drawMoon(182, 252, 20);
  } else {
    if (sunHigh) drawSun(122, 38, 22);   // entre les deux nuages, au-dessus du panneau
    drawCloud(56, 42, 12);
    drawCloud(178, 56, 9);
    if (!sunHigh) drawSun(184, 262, 22);
  }
  drawLandscape(isNight);
  if (analogDisplay) drawDial(isNight);
  else drawPanel(isNight);
}

// 🕒 Time display
void displayTime(int hour, int minute, bool forceRedraw = false) {
  static char lastBuffer[6] = "";
  char buffer[6];

  if (is24h) {
    sprintf(buffer, "%02d:%02d", hour, minute);
  } else {
    int displayHour = hour % 12;
    if (displayHour == 0) displayHour = 12;
    sprintf(buffer, "%02d:%02d", displayHour, minute);
  }

  if (strcmp(buffer, lastBuffer) == 0 && !forceRedraw) {
    return;
  }
  strcpy(lastBuffer, buffer);

  bool isNight = lastWasNight == 1;
  tft.fillRect(INNER_X, TIME_CLEAR_Y, INNER_W, TIME_CLEAR_H, isNight ? COLOR_PANEL_NIGHT : COLOR_PANEL_DAY);

  tft.setFont(&FreeSansBold24pt7b);
  tft.setTextSize(1);
  int16_t x1, y1;
  uint16_t w, h;
  tft.getTextBounds(buffer, 0, 0, &x1, &y1, &w, &h);
  int xPos = (SCREEN_W - w) / 2 - x1;

  tft.setTextColor(COLOR_SHADOW);
  tft.setCursor(xPos + 2, TIME_BASELINE + 2);
  tft.print(buffer);

  tft.setTextColor(COLOR_TIME);
  tft.setCursor(xPos, TIME_BASELINE);
  tft.print(buffer);

  tft.setFont();
}

// Texte du jour ou de la date (buffer de 20 caractères)
void formatDayOrDate(char* buffer, int dayOfWeek, int day, int month) {
  const char* days[] = {"Dimanche", "Lundi", "Mardi", "Mercredi", "Jeudi", "Vendredi", "Samedi"};
  const char* months[] = {"", "Jan", "Fev", "Mars", "Avril", "Mai", "Juin",
                          "Jui", "Aout", "Sep", "Oct", "Nov", "Dec"};
  const char* daysShort[] = {"Dim", "Lun", "Mar", "Mer", "Jeu", "Ven", "Sam"};

  if (SHOW_DAY_INSTEAD_OF_DATE) {
    sprintf(buffer, "%s", days[dayOfWeek]);
  } else {
    sprintf(buffer, "%s %d %s", daysShort[dayOfWeek], day, months[month]);
  }
}

uint16_t dayColor(int dayOfWeek) {
  bool isNoSchoolDay = (dayOfWeek == 0 || dayOfWeek == 3 || dayOfWeek == 6);
  return isNoSchoolDay ? COLOR_OFFDAY : COLOR_SCHOOL;
}

// 📅 Day or date display
void displayDayOrDate(int dayOfWeek, int day, int month, int year, bool forceRedraw = false) {
  static char lastBuffer[20] = "";

  char buffer[20];
  formatDayOrDate(buffer, dayOfWeek, day, month);
  uint16_t color = dayColor(dayOfWeek);

  if (strcmp(buffer, lastBuffer) == 0 && !forceRedraw) {
    return;
  }
  strcpy(lastBuffer, buffer);

  bool isNight = lastWasNight == 1;
  tft.fillRect(INNER_X, DATE_CLEAR_Y, INNER_W, DATE_CLEAR_H, isNight ? COLOR_PANEL_NIGHT : COLOR_PANEL_DAY);

  tft.setFont(&FreeMono9pt7b);
  tft.setTextSize(1);
  int16_t x1, y1;
  uint16_t w, h;
  tft.getTextBounds(buffer, 0, 0, &x1, &y1, &w, &h);
  int16_t xPos = (SCREEN_W - w) / 2 - x1;

  tft.setTextColor(COLOR_SHADOW);
  tft.setCursor(xPos + 1, DATE_BASELINE + 1);
  tft.print(buffer);

  tft.setTextColor(color);
  tft.setCursor(xPos, DATE_BASELINE);
  tft.print(buffer);

  tft.setFont();
}

// Aiguille en losange : pointe à "length", queue à "tail" de l'autre côté du centre
void drawHand(float angleDeg, int length, int tail, int halfWidth, int dx, int dy, uint16_t color) {
  float a = angleDeg * PI / 180;
  float sx = sinf(a), sy = -cosf(a);
  int cx = DIAL_CX + dx, cy = DIAL_CY + dy;
  int tipX = cx + sx * length, tipY = cy + sy * length;
  int tailX = cx - sx * tail, tailY = cy - sy * tail;
  int lx = cx - sy * halfWidth, ly = cy + sx * halfWidth;
  int rx = cx + sy * halfWidth, ry = cy - sx * halfWidth;
  tft.fillTriangle(tipX, tipY, lx, ly, rx, ry, color);
  tft.fillTriangle(tailX, tailY, lx, ly, rx, ry, color);
}

// 🕰️ Analog display : le cadran entier est redessiné à chaque minute
void displayAnalog(int hour, int minute, int dayOfWeek, int day, int month) {
  bool isNight = lastWasNight == 1;
  uint16_t panel = isNight ? COLOR_PANEL_NIGHT : COLOR_PANEL_DAY;
  uint16_t border = isNight ? COLOR_PANEL_BORDER_NIGHT : COLOR_PANEL_BORDER_DAY;

  tft.fillCircle(DIAL_CX, DIAL_CY, DIAL_R - 1, panel);
  tft.drawCircle(DIAL_CX, DIAL_CY, DIAL_R - 1, lerp565(panel, border, 110));

  // Graduations : points pour les minutes, traits pour les heures
  for (int i = 0; i < 60; i++) {
    float a = i * 6 * PI / 180;
    float sx = sinf(a), sy = -cosf(a);
    if (i % 5 == 0) {
      int inner = (i % 15 == 0) ? DIAL_R - 14 : DIAL_R - 11;
      for (int w = -1; w <= 1; w++) {
        tft.drawLine(DIAL_CX + sx * inner - sy * w, DIAL_CY + sy * inner + sx * w,
                     DIAL_CX + sx * (DIAL_R - 5) - sy * w, DIAL_CY + sy * (DIAL_R - 5) + sx * w, border);
      }
    } else {
      tft.drawPixel(DIAL_CX + sx * (DIAL_R - 6), DIAL_CY + sy * (DIAL_R - 6), lerp565(panel, border, 150));
    }
  }

  // Chiffres 12, 3, 6, 9
  tft.setFont(&FreeSans9pt7b);
  tft.setTextSize(1);
  tft.setTextColor(COLOR_TIME);
  const char* labels[] = {"12", "3", "6", "9"};
  for (int i = 0; i < 4; i++) {
    float a = i * 90 * PI / 180;
    int px = DIAL_CX + sinf(a) * (DIAL_R - 26);
    int py = DIAL_CY - cosf(a) * (DIAL_R - 26);
    int16_t x1, y1;
    uint16_t w, h;
    tft.getTextBounds(labels[i], 0, 0, &x1, &y1, &w, &h);
    tft.setCursor(px - w / 2 - x1, py - h / 2 - y1);
    tft.print(labels[i]);
  }

  // Date dans le bas du cadran
  char buffer[20];
  formatDayOrDate(buffer, dayOfWeek, day, month);
  tft.setFont(&FreeMono9pt7b);
  int16_t x1, y1;
  uint16_t w, h;
  tft.getTextBounds(buffer, 0, 0, &x1, &y1, &w, &h);
  int xPos = DIAL_CX - w / 2 - x1;
  tft.setTextColor(COLOR_SHADOW);
  tft.setCursor(xPos + 1, DIAL_CY + 25);
  tft.print(buffer);
  tft.setTextColor(dayColor(dayOfWeek));
  tft.setCursor(xPos, DIAL_CY + 24);
  tft.print(buffer);
  tft.setFont();

  // Aiguilles : ombres puis aiguilles
  float hourAngle = (hour % 12) * 30 + minute * 0.5f;
  float minuteAngle = minute * 6;
  drawHand(hourAngle, DIAL_R / 2, 8, 5, 2, 2, COLOR_SHADOW);
  drawHand(minuteAngle, DIAL_R - 14, 10, 4, 2, 2, COLOR_SHADOW);
  drawHand(hourAngle, DIAL_R / 2, 8, 5, 0, 0, COLOR_TIME);
  drawHand(minuteAngle, DIAL_R - 14, 10, 4, 0, 0, 0xFFFF);
  tft.fillCircle(DIAL_CX, DIAL_CY, 5, COLOR_TIME);
  tft.fillCircle(DIAL_CX, DIAL_CY, 2, panel);
}

// === WI-FI ===
bool connectWiFi() {
  if (WiFi.status() == WL_CONNECTED) return true;

  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  Serial.print("Wi-Fi connecting");

  int tries = 0;
  while (WiFi.status() != WL_CONNECTED && tries < 30) {
    delay(300);
    Serial.print(".");
    tries++;
  }

  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("\n⚠️ Wi-Fi failed");
    return false;
  }
  Serial.println("\n✅ Wi-Fi connected");
  return true;
}

void disconnectWiFi() {
  WiFi.disconnect(true);
  WiFi.mode(WIFI_OFF);
}

// === TOUCH BUTTON ===
// touchRead() du core Arduino 4.x renvoie toujours 0 sur l'ESP32 :
// lecture de la valeur brute avec le driver ESP-IDF.
touch_channel_handle_t touchChannel = NULL;
int touchBaseline = 0;

int readTouch() {
  uint32_t value = 0;
  touch_channel_read_data(touchChannel, TOUCH_CHAN_DATA_TYPE_RAW, &value);
  return value;
}

void initTouch() {
  touch_sensor_handle_t sensor;
  touch_sensor_sample_config_t sample = TOUCH_SENSOR_V1_DEFAULT_SAMPLE_CONFIG(5.0f, TOUCH_VOLT_LIM_L_0V5, TOUCH_VOLT_LIM_H_1V7);
  touch_sensor_config_t sensorCfg = TOUCH_SENSOR_DEFAULT_BASIC_CONFIG(1, &sample);
  touch_channel_config_t channelCfg = TOUCH_CHANNEL_DEFAULT_CONFIG();
  esp_err_t err;
  if ((err = touch_sensor_new_controller(&sensorCfg, &sensor)) != ESP_OK ||
      (err = touch_sensor_new_channel(sensor, TOUCH_CHANNEL, &channelCfg, &touchChannel)) != ESP_OK ||
      (err = touch_sensor_enable(sensor)) != ESP_OK ||
      (err = touch_sensor_start_continuous_scanning(sensor)) != ESP_OK) {
    Serial.printf("❌ Touch init failed: %s\n", esp_err_to_name(err));
    touchChannel = NULL;
    return;
  }

  // Valeur au repos (le fil ne doit pas être touché au démarrage)
  delay(100);
  long sum = 0;
  for (int i = 0; i < 20; i++) {
    sum += readTouch();
    delay(10);
  }
  touchBaseline = sum / 20;
  Serial.printf("✅ Touch baseline: %d\n", touchBaseline);
}

enum TouchEvent { TOUCH_NONE, TOUCH_SHORT, TOUCH_DOUBLE, TOUCH_LONG };
const unsigned long TOUCH_LONG_MS = 2000;
const unsigned long TOUCH_DOUBLE_MS = 400;   // délai max entre deux appuis courts

// Appui court : signalé une fois le délai de double appui écoulé sans second appui.
// Double appui : signalé au second relâchement. Appui long : signalé dès TOUCH_LONG_MS.
TouchEvent touchEvent() {
  static bool touched = false;
  static bool longReported = false;
  static bool shortPending = false;
  static unsigned long touchStart = 0;
  static unsigned long lastRelease = 0;
  if (touchChannel == NULL) return TOUCH_NONE;

  int value = readTouch();
  if (!touched) {
    if (shortPending && millis() - lastRelease >= TOUCH_DOUBLE_MS) {
      shortPending = false;
      return TOUCH_SHORT;
    }
    if (value < touchBaseline * 7 / 10) {
      touched = true;
      longReported = false;
      touchStart = millis();
    } else {
      // Suivi lent de la dérive (température, humidité) quand le fil n'est pas touché
      touchBaseline = (touchBaseline * 31 + value) / 32;
    }
    return TOUCH_NONE;
  }

  if (value > touchBaseline * 85 / 100) {
    touched = false;
    if (longReported) return TOUCH_NONE;
    if (shortPending) {
      shortPending = false;
      return TOUCH_DOUBLE;
    }
    shortPending = true;
    lastRelease = millis();
    return TOUCH_NONE;
  }
  if (!longReported && millis() - touchStart >= TOUCH_LONG_MS) {
    longReported = true;
    shortPending = false;
    return TOUCH_LONG;
  }
  return TOUCH_NONE;
}

// === SETTINGS ===
Preferences prefs;

void loadSettings() {
  prefs.begin("clock", true);
  dayStartMin = prefs.getInt("dayStart", dayStartMin);
  dayEndMin = prefs.getInt("dayEnd", dayEndMin);
  displayMode = prefs.getInt("display", displayMode);
  is24h = prefs.getBool("24h", is24h);
  prefs.end();
  analogDisplay = displayMode == DISPLAY_ANALOG;
}

void saveSettings() {
  prefs.begin("clock", false);
  prefs.putInt("dayStart", dayStartMin);
  prefs.putInt("dayEnd", dayEndMin);
  prefs.putInt("display", displayMode);
  prefs.putBool("24h", is24h);
  prefs.end();
}

String settingsText() {
  const char* modes[] = {"digital", "analog", "button"};
  char buffer[64];
  sprintf(buffer, "day=%02d:%02d night=%02d:%02d display=%s format=%d",
          dayStartMin / 60, dayStartMin % 60, dayEndMin / 60, dayEndMin % 60, modes[displayMode],
          is24h ? 24 : 12);
  return String(buffer);
}

// "HH:MM" -> minutes depuis minuit, -1 si invalide
int parseTime(const String &value) {
  int h, m;
  char extra;
  if (sscanf(value.c_str(), "%d:%d%c", &h, &m, &extra) != 2) return -1;
  if (h < 0 || h > 23 || m < 0 || m > 59) return -1;
  return h * 60 + m;
}

// === BLUETOOTH ===
const unsigned long BLE_PIN_RETRY_MS = 2000;   // attente imposée après un code faux

BLEStream bleStream;
bool bleActive = false;
unsigned long bleStartTime = 0;
char blePin[7] = "";
bool bleAuthenticated = false;
volatile bool bleConnectionChanged = false;   // positionné par les callbacks BLE
unsigned long blePinLockUntil = 0;
bool blePinVisible = false;   // code affiché : client connecté, pas encore authentifié

// Ouvre une fenêtre Bluetooth de BLE_WINDOW_MS (la prolonge si déjà ouverte)
void startBLE() {
  if (!bleActive) {
    bleStream.onConnect([](const BLEConnInfo &) { bleConnectionChanged = true; });
    bleStream.onDisconnect([](const BLEConnInfo &, uint8_t) { bleConnectionChanged = true; });
    BTStatus status = bleStream.begin(BLE_NAME);
    if (!status) {
      Serial.printf("❌ BLE start failed: %s\n", status.toString());
      return;
    }
    bleAuthenticated = false;
    bleActive = true;
  }
  bleStartTime = millis();
  Serial.printf("✅ BLE \"%s\" active for %lu min\n", BLE_NAME, BLE_WINDOW_MS / 60000);
}

void stopBLE() {
  bleStream.end();
  BLE.end();   // mémoire du contrôleur conservée : un appui long peut relancer le Bluetooth
  bleActive = false;
  bleAuthenticated = false;
  blePinVisible = false;
  Serial.println("🔕 BLE stopped");
}

// Commandes (une par ligne) :
//   pin=XXXXXX                   code affiché à l'écran, obligatoire en premier
//   get                          réglages courants
//   day=HH:MM                    heure de passage au jour
//   night=HH:MM                  heure de passage à la nuit
//   display=digital|analog|button
//   format=12|24                 heure sur 12 h ou 24 h (affichage en chiffres)
// Réponse : "OK <réglages>" ou "ERR <message>"
void handleCommand(String cmd) {
  cmd.trim();
  cmd.toLowerCase();
  if (cmd.length() == 0) return;
  Serial.printf("📶 BLE command: %s\n", cmd.startsWith("pin=") ? "pin=******" : cmd.c_str());

  if (cmd == "help") {
    bleStream.println("pin=XXXXXX | get | day=HH:MM | night=HH:MM | display=digital|analog|button | format=12|24");
    return;
  }
  if (cmd.startsWith("pin=")) {
    if (millis() < blePinLockUntil) {
      bleStream.println("ERR patiente avant un nouvel essai");
    } else if (cmd.substring(4) == blePin) {
      bleAuthenticated = true;
      bleStream.println("OK");
    } else {
      blePinLockUntil = millis() + BLE_PIN_RETRY_MS;
      bleStream.println("ERR code incorrect");
    }
    return;
  }
  if (!bleAuthenticated) {
    bleStream.println("ERR code requis : pin=XXXXXX");
    return;
  }

  if (cmd == "get") {
    bleStream.println("OK " + settingsText());
    return;
  }
  int eq = cmd.indexOf('=');
  String key = eq < 0 ? cmd : cmd.substring(0, eq);
  String value = eq < 0 ? "" : cmd.substring(eq + 1);
  key.trim();
  value.trim();

  if (key == "day" || key == "night") {
    int minutes = parseTime(value);
    if (minutes < 0) {
      bleStream.println("ERR heure invalide, format HH:MM");
      return;
    }
    int newStart = key == "day" ? minutes : dayStartMin;
    int newEnd = key == "night" ? minutes : dayEndMin;
    if (newStart >= newEnd) {
      bleStream.println("ERR le jour doit commencer avant la nuit");
      return;
    }
    dayStartMin = newStart;
    dayEndMin = newEnd;
  } else if (key == "format") {
    if (value == "12" || value == "12h") is24h = false;
    else if (value == "24" || value == "24h") is24h = true;
    else {
      bleStream.println("ERR format=12|24");
      return;
    }
  } else if (key == "display") {
    if (value == "digital") displayMode = DISPLAY_DIGITAL;
    else if (value == "analog") displayMode = DISPLAY_ANALOG;
    else if (value == "button") displayMode = DISPLAY_BUTTON;
    else {
      bleStream.println("ERR display=digital|analog|button");
      return;
    }
    if (displayMode != DISPLAY_BUTTON) analogDisplay = displayMode == DISPLAY_ANALOG;
  } else {
    bleStream.println("ERR commande inconnue (help)");
    return;
  }

  saveSettings();
  lastWasNight = -1;   // redessin complet avec les nouveaux réglages
  bleStream.println("OK " + settingsText());
}

// Lit les commandes reçues et éteint le Bluetooth à la fin de la fenêtre
void handleBLE() {
  static String line;
  if (!bleActive) return;

  // Toute connexion ou déconnexion oblige à renvoyer le code ;
  // une nouvelle connexion tire un nouveau code
  if (bleConnectionChanged) {
    bleConnectionChanged = false;
    bleAuthenticated = false;
    line = "";
    if (bleStream.isConnected()) {
      sprintf(blePin, "%06lu", (unsigned long)(esp_random() % 1000000));
      Serial.printf("📶 BLE client connected, code %s\n", blePin);
    }
  }

  // Le code n'est affiché qu'en attente de saisie : redessin quand cela change
  bool pinVisible = bleStream.isConnected() && !bleAuthenticated;
  if (pinVisible != blePinVisible) {
    blePinVisible = pinVisible;
    lastWasNight = -1;
  }

  while (bleStream.available()) {
    char c = bleStream.read();
    if (c == '\n' || c == '\r') {
      handleCommand(line);
      line = "";
    } else if (line.length() < 64) {
      line += c;
    }
  }

  if (millis() - bleStartTime > BLE_WINDOW_MS) {
    stopBLE();
    lastWasNight = -1;   // efface l'indicateur Bluetooth
  }
}

// Pastille "BT" en bas de l'écran, sur la colline (aucune étoile ni astre),
// avec le code tant qu'un client connecté ne l'a pas saisi
void drawBLEIndicator() {
  const int w = blePinVisible ? 124 : 40, h = 22;
  const int x = blePinVisible ? (SCREEN_W - w) / 2 + 20 : 160, y = SCREEN_H - h - 4;
  tft.fillRoundRect(x, y, w, h, 6, RGB565(0, 90, 220));
  tft.setFont();
  tft.setTextSize(2);
  tft.setTextColor(0xFFFF);
  tft.setCursor(x + 8, y + 4);
  tft.print("BT");
  if (blePinVisible) {
    tft.print(" ");
    tft.print(blePin);
  }
}

// === NTP SYNC ===
bool syncTimeWithNTP(bool showMessages = true) {
  if (showMessages) {
    tft.fillScreen(0x0000);
    tft.setTextSize(2);
    tft.setTextColor(0xFFFF);
    tft.setCursor(30, 140);
    tft.print("Connecting WiFi...");
  }

  if (!connectWiFi()) return false;

  // Remettre l'horloge interne à 1970 : getLocalTime() ne réussit alors qu'une
  // fois l'heure reçue du serveur NTP (sntp_get_sync_status() n'est pas mis à
  // jour par le core Arduino 3.x).
  struct timeval epoch = { 0, 0 };
  settimeofday(&epoch, nullptr);
  configTzTime(TIMEZONE, NTP_SERVER);

  struct tm timeinfo;
  if (!getLocalTime(&timeinfo, 10000)) {
    Serial.println("❌ NTP error");
    // Rétablir l'horloge interne depuis le RTC
    DateTime dt;
    if (readRTC(dt)) setSystemTimeFromRTC(dt);
    disconnectWiFi();
    return false;
  }

  rtc.adjust(DateTime(
    timeinfo.tm_year + 1900,
    timeinfo.tm_mon + 1,
    timeinfo.tm_mday,
    timeinfo.tm_hour,
    timeinfo.tm_min,
    timeinfo.tm_sec
  ));

  Serial.printf("✅ Synced time: %02d:%02d:%02d\n",
                timeinfo.tm_hour, timeinfo.tm_min, timeinfo.tm_sec);

  disconnectWiFi();
  return true;
}

// === SETUP ===
void setup() {
  Serial.begin(115200);
  Serial.println("\n=== ESP32 ST7789 Clock ===");

  SPI.begin(TFT_SCLK, -1, TFT_MOSI, TFT_CS);
  Wire.begin();

  if (!rtc.begin()) {
    Serial.println("❌ RTC not detected!");
    while (1) delay(10);
  }

  ledcAttach(TFT_BLK, 5000, 8);
  ledcWrite(TFT_BLK, 1);

  tft.init(240, 320);
  tft.setRotation(0);
  tft.invertDisplay(false);
  tft.sendCommand(ST77XX_MADCTL);
  tft.spiWrite(ST77XX_MADCTL_MX | 0x08);
  tft.sendCommand(ST77XX_COLMOD);
  tft.spiWrite(0x55);
  tft.fillScreen(0x0000);

  loadSettings();
  Serial.println("⚙️ Settings: " + settingsText());
  initTouch();

  setenv("TZ", TIMEZONE, 1);
  tzset();

  if (!syncTimeWithNTP()) {
    if (rtc.lostPower()) {
      rtc.adjust(DateTime(F(__DATE__), F(__TIME__)));
    }
    // Sans NTP, régler l'horloge interne depuis le RTC pour disposer d'un repli
    DateTime dt;
    if (readRTC(dt)) setSystemTimeFromRTC(dt);
  } else {
    lastNTPSync = millis();
  }

  startBLE();

  Serial.println("✅ Initialization complete\n");
}

void loop() {
  handleBLE();

  // Appui court : bascule chiffres / aiguilles (mode "button").
  // Double appui : bascule jour / nuit. Appui long : synchro NTP.
  // Sinon l'horloge n'est mise à jour qu'une fois par seconde.
  TouchEvent touch = touchEvent();
  bool toggleDayNight = touch == TOUCH_DOUBLE;
  if (touch == TOUCH_SHORT && displayMode == DISPLAY_BUTTON) {
    analogDisplay = !analogDisplay;
    lastWasNight = -1;
    Serial.printf("👆 Touch: %s\n", analogDisplay ? "analog" : "digital");
  } else if (touch == TOUCH_LONG) {
    Serial.println("👆 Long touch: NTP sync + Bluetooth");
    if (syncTimeWithNTP()) lastNTPSync = millis();
    startBLE();
    // L'écran a été effacé par le message de connexion
    lastWasNight = -1;
  } else if (!toggleDayNight && millis() - lastClockUpdate < 1000) {
    delay(20);
    return;
  }
  lastClockUpdate = millis();

  DateTime now;
  if (!getCurrentTime(now)) {
    // Ni RTC ni horloge interne disponibles : on réessaie plus tard
    delay(1000);
    return;
  }
  int hour = now.hour();
  int minute = now.minute();
  int day = now.day();

  // Weekly NTP resync (une seule tentative par jour, sans effacer l'écran)
  if (hour == 3 && minute == 0 && day != lastNTPAttemptDay &&
      (millis() - lastNTPSync > NTP_SYNC_INTERVAL)) {
    lastNTPAttemptDay = day;
    if (syncTimeWithNTP(false)) {
      lastNTPSync = millis();
    }
  }

  // Détection du changement jour/nuit
  int nowMin = hour * 60 + minute;
  bool isNight = nowMin < dayStartMin || nowMin >= dayEndMin;
  bool sunHigh = hour >= SUN_HIGH_START_H && hour < SUN_HIGH_END_H;

  // Fin du forçage fait au doigt au premier changement jour/nuit automatique :
  // retour au réglage de base
  if (touchDayNightOverride && isNight != overrideAutoNight) {
    touchDayNightOverride = false;
    forceDayNight = FORCE_DAY_NIGHT;
    Serial.printf("🔄 Touch override ended: daynight=%d\n", forceDayNight);
  }

  // Double appui : inverse l'état affiché ; retour en automatique si l'état
  // voulu correspond à celui de l'heure courante.
  if (toggleDayNight) {
    bool wantNight = lastWasNight != 1;
    if (wantNight == isNight) forceDayNight = 0;
    else if (wantNight) forceDayNight = 2;
    else forceDayNight = sunHigh ? 3 : 1;
    touchDayNightOverride = forceDayNight != 0;
    overrideAutoNight = isNight;
    Serial.printf("👆 Double touch: daynight=%d\n", forceDayNight);
  }

  if (forceDayNight == 1) { isNight = false; sunHigh = false; }
  if (forceDayNight == 2) isNight = true;
  if (forceDayNight == 3) { isNight = false; sunHigh = true; }

  bool needsFullRedraw = false;

  // Transition jour/nuit ou changement de position du soleil : scène complète
  if (isNight != lastWasNight || (!isNight && sunHigh != lastSunHigh)) {
    lastWasNight = isNight;
    lastSunHigh = sunHigh;
    needsFullRedraw = true;

    drawScene(isNight, sunHigh);
    if (bleActive) drawBLEIndicator();
    ledcWrite(TFT_BLK, isNight ? 1 : 250);
  }

  // Mise à jour de l'heure
  if (hour != lastHour || minute != lastMinute || needsFullRedraw) {
    lastHour = hour;
    lastMinute = minute;
    if (analogDisplay) {
      displayAnalog(hour, minute, now.dayOfTheWeek(), now.day(), now.month());
    } else {
      displayTime(hour, minute, needsFullRedraw);
    }
    
    Serial.printf("🕐 %02d:%02d | %s\n", hour, minute, isNight ? "🌙 Night" : "☀️ Day");
  }

  // Mise à jour de la date
  if (day != lastDay || needsFullRedraw) {
    lastDay = day;
    if (!analogDisplay) {
      displayDayOrDate(now.dayOfTheWeek(), now.day(), now.month(), now.year(), needsFullRedraw);
    }
  }

  if (isNight) twinkleStars();
}