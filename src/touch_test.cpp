// Firmware de test du bouton tactile (GPIO 32 / T9).
// Compilé uniquement par l'environnement "touchtest" de platformio.ini.
#include <Adafruit_GFX.h>
#include <Adafruit_ST7789.h>
#include <SPI.h>
#include "driver/touch_sens.h"

#define TFT_MOSI 23
#define TFT_SCLK 18
#define TFT_CS   15
#define TFT_DC    2
#define TFT_RST   4
#define TFT_BLK   5

#define TOUCH_PIN 32
#define TOUCH_CHANNEL 9   // T9 = GPIO 32

Adafruit_ST7789 tft = Adafruit_ST7789(TFT_CS, TFT_DC, TFT_RST);

touch_channel_handle_t touchChannel = NULL;

// touchRead() du core Arduino 4.x renvoie toujours 0 sur l'ESP32 :
// lecture directe de la valeur brute avec le driver ESP-IDF.
bool initTouch() {
  touch_sensor_handle_t sensor;
  touch_sensor_sample_config_t sample = TOUCH_SENSOR_V1_DEFAULT_SAMPLE_CONFIG(5.0f, TOUCH_VOLT_LIM_L_0V5, TOUCH_VOLT_LIM_H_1V7);
  touch_sensor_config_t sensorCfg = TOUCH_SENSOR_DEFAULT_BASIC_CONFIG(1, &sample);
  touch_channel_config_t channelCfg = TOUCH_CHANNEL_DEFAULT_CONFIG();
  esp_err_t err;
  if ((err = touch_sensor_new_controller(&sensorCfg, &sensor)) != ESP_OK ||
      (err = touch_sensor_new_channel(sensor, TOUCH_CHANNEL, &channelCfg, &touchChannel)) != ESP_OK ||
      (err = touch_sensor_enable(sensor)) != ESP_OK ||
      (err = touch_sensor_start_continuous_scanning(sensor)) != ESP_OK) {
    Serial.printf("❌ Init tactile : %s\n", esp_err_to_name(err));
    return false;
  }
  return true;
}

int readTouch() {
  uint32_t value = 0;
  touch_channel_read_data(touchChannel, TOUCH_CHAN_DATA_TYPE_RAW, &value);
  return value;
}

int baseline = 0;
int minValue = 9999;
int maxValue = 0;

void setup() {
  Serial.begin(115200);
  Serial.println("\n=== Test bouton tactile GPIO 32 ===");

  // Vérification du câblage : à 0 avec pull-up, la broche est reliée à la masse
  pinMode(TOUCH_PIN, INPUT_PULLUP);
  delay(10);
  Serial.printf("GPIO %d en pull-up : %d (1 attendu)\n", TOUCH_PIN, digitalRead(TOUCH_PIN));
  pinMode(TOUCH_PIN, INPUT);
  initTouch();
  delay(100);

  pinMode(TFT_BLK, OUTPUT);
  digitalWrite(TFT_BLK, HIGH);
  SPI.begin(TFT_SCLK, -1, TFT_MOSI, TFT_CS);
  tft.init(240, 320);
  tft.setRotation(0);
  tft.sendCommand(ST77XX_MADCTL);
  tft.spiWrite(ST77XX_MADCTL_MX | 0x08);
  tft.fillScreen(0x0000);

  // Valeur de repos : moyenne au démarrage, sans toucher
  tft.setTextSize(2);
  tft.setTextColor(0xFFFF);
  tft.setCursor(10, 10);
  tft.print("Ne pas toucher...");
  long sum = 0;
  for (int i = 0; i < 50; i++) {
    sum += readTouch();
    delay(20);
  }
  baseline = sum / 50;
  Serial.printf("Repos : %d, seuil : %d\n", baseline, baseline * 7 / 10);

  tft.fillScreen(0x0000);
  tft.setCursor(10, 10);
  tft.print("Test tactile GPIO32");
  tft.setCursor(10, 40);
  tft.printf("Repos : %d", baseline);
  tft.setCursor(10, 65);
  tft.printf("Seuil : %d", baseline * 7 / 10);
}

void loop() {
  int value = readTouch();
  bool touched = value < baseline * 7 / 10;
  if (value < minValue) minValue = value;
  if (value > maxValue) maxValue = value;

  Serial.printf("valeur=%3d min=%3d max=%3d %s\n", value, minValue, maxValue,
                touched ? "TOUCHE" : "");

  tft.setTextColor(0xFFFF, 0x0000);
  tft.setTextSize(2);
  tft.setCursor(10, 100);
  tft.printf("Min : %-4d Max : %-4d", minValue, maxValue);

  tft.setTextSize(6);
  tft.setCursor(50, 150);
  tft.printf("%-4d", value);

  tft.fillRect(20, 230, 200, 60, touched ? 0x07E0 : 0x4208);
  tft.setTextSize(3);
  tft.setTextColor(touched ? 0x0000 : 0xFFFF);
  tft.setCursor(touched ? 66 : 48, 250);
  tft.print(touched ? "TOUCHE" : "au repos");

  delay(150);
}
