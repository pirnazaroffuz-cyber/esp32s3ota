// ESP32-S3: Wi-Fi + obnovlenie proshivki cherez brauzer (OTA)
//
// 1-y zapusk: ESP sozdayot set "ESP32-S3-Setup". Podklyuchites s telefona,
//   vyberite svoy domashniy Wi-Fi i vvedite parol.
// Dalee: otkroyte http://esp32-ota.local (ili IP iz monitora porta)
//   i zagruzite fayl ota-update.bin — plata obnovitsya sama.

#include <Arduino.h>
#include <WiFi.h>
#include <WebServer.h>
#include <ESPmDNS.h>
#include <Update.h>
#include <WiFiManager.h>
#include <DHT.h>

WebServer server(80);

// --- Datchiki (domashnyaya stanciya) ---
// DHT11 (KY-015): S -> GPIO4, sredniy -> 3.3V, minus -> GND
// PMS5003: 1 krasnyy -> 5V, 2 chernyy -> GND, 5 (TX datchika) -> GPIO18
#define DHT_PIN 4
#define PMS_RX_PIN 18

DHT dht(DHT_PIN, DHT11);
HardwareSerial pmsSerial(1);

float tempC = NAN, hum = NAN;
int pm1 = -1, pm25 = -1, pm10 = -1;
unsigned long lastDht = 0, lastPms = 0;

void readDht() {
  if (millis() - lastDht < 2500) return;
  lastDht = millis();
  float t = dht.readTemperature();
  float h = dht.readHumidity();
  if (!isnan(t)) tempC = t;
  if (!isnan(h)) hum = h;
}

// Kadr PMS5003: 0x42 0x4D, dlina, dannye, kontrolnaya summa (32 bayta)
void readPms() {
  static uint8_t buf[32];
  static int idx = 0;
  while (pmsSerial.available()) {
    uint8_t b = pmsSerial.read();
    if (idx == 0 && b != 0x42) continue;
    if (idx == 1 && b != 0x4D) { idx = 0; continue; }
    buf[idx++] = b;
    if (idx == 32) {
      idx = 0;
      uint16_t sum = 0;
      for (int i = 0; i < 30; i++) sum += buf[i];
      if (sum == ((buf[30] << 8) | buf[31])) {
        pm1  = (buf[10] << 8) | buf[11];   // atmosfernye znacheniya
        pm25 = (buf[12] << 8) | buf[13];
        pm10 = (buf[14] << 8) | buf[15];
        lastPms = millis();
      }
    }
  }
}

String airQuality() {
  if (pm25 < 0) return "нет данных";
  if (pm25 <= 12) return "хороший";
  if (pm25 <= 35) return "нормальный";
  if (pm25 <= 55) return "плохой для чувствительных";
  if (pm25 <= 150) return "плохой";
  return "очень плохой";
}

String num(float v, int d) { return isnan(v) ? String("--") : String(v, d); }
String num(int v) { return v < 0 ? String("--") : String(v); }

void handleData() {
  String j = "{\"temp\":" + (isnan(tempC) ? String("null") : String(tempC, 1)) +
             ",\"hum\":" + (isnan(hum) ? String("null") : String(hum, 0)) +
             ",\"pm1\":" + (pm1 < 0 ? String("null") : String(pm1)) +
             ",\"pm25\":" + (pm25 < 0 ? String("null") : String(pm25)) +
             ",\"pm10\":" + (pm10 < 0 ? String("null") : String(pm10)) + "}";
  server.send(200, "application/json", j);
}

#ifndef FW_VERSION
#define FW_VERSION ""
#endif

String version() {
  String v = FW_VERSION;
  return v.length() ? v : String("dev");
}

void handleRoot() {
  String html =
    "<!DOCTYPE html><html><head><meta charset='utf-8'>"
    "<meta name='viewport' content='width=device-width,initial-scale=1'>"
    "<meta http-equiv='refresh' content='10'>"
    "<title>ESP32-S3 OTA</title>"
    "<style>body{font-family:sans-serif;max-width:420px;margin:30px auto;padding:0 12px}"
    "button{padding:10px 18px;font-size:16px}</style></head><body>"
    "<h2>pirnazar</h2>"
    "<p>Версия прошивки: <b>" + version() + "</b></p>"
    "<p>IP: " + WiFi.localIP().toString() + "</p>"
    "<h3>Дома сейчас</h3>"
    "<p>Температура: <b>" + num(tempC, 1) + " °C</b><br>"
    "Влажность: <b>" + num(hum, 0) + " %</b></p>"
    "<p>PM1.0: <b>" + num(pm1) + "</b> мкг/м³<br>"
    "PM2.5: <b>" + num(pm25) + "</b> мкг/м³<br>"
    "PM10: <b>" + num(pm10) + "</b> мкг/м³<br>"
    "Воздух: <b>" + airQuality() + "</b></p>"
    "<p><a href='/'>Обновить</a></p><hr>"
    "<form method='POST' action='/update' enctype='multipart/form-data'>"
    "<p>Файл <b>ota-update.bin</b>:</p>"
    "<input type='file' name='firmware' accept='.bin'><br><br>"
    "<button type='submit'>Обновить</button></form>"
    "</body></html>";
  server.send(200, "text/html; charset=utf-8", html);
}

void handleUpdateDone() {
  server.sendHeader("Connection", "close");
  if (Update.hasError()) {
    server.send(500, "text/plain; charset=utf-8", "Ошибка обновления");
  } else {
    server.send(200, "text/plain; charset=utf-8", "Готово! Перезагрузка...");
    delay(1000);
    ESP.restart();
  }
}

void handleUpdateUpload() {
  HTTPUpload &up = server.upload();
  if (up.status == UPLOAD_FILE_START) {
    Serial.printf("OTA start: %s\n", up.filename.c_str());
    if (!Update.begin(UPDATE_SIZE_UNKNOWN)) Update.printError(Serial);
  } else if (up.status == UPLOAD_FILE_WRITE) {
    if (Update.write(up.buf, up.currentSize) != up.currentSize) Update.printError(Serial);
  } else if (up.status == UPLOAD_FILE_END) {
    if (Update.end(true)) Serial.printf("OTA ok: %u bytes\n", up.totalSize);
    else Update.printError(Serial);
  }
}

void setup() {
  Serial.begin(115200);
  delay(500);
  Serial.println("\nESP32-S3 OTA, version " + version());

  dht.begin();
  pmsSerial.begin(9600, SERIAL_8N1, PMS_RX_PIN, -1);

  WiFiManager wm;
  wm.setConfigPortalTimeout(180);           // 3 minuty na nastroyku
  if (!wm.autoConnect("ESP32-S3-Setup")) {  // set dlya nastroyki Wi-Fi
    Serial.println("Wi-Fi ne nastroen, perezagruzka");
    ESP.restart();
  }
  Serial.print("IP: ");
  Serial.println(WiFi.localIP());

  if (MDNS.begin("esp32-ota")) MDNS.addService("http", "tcp", 80);

  server.on("/", handleRoot);
  server.on("/data", handleData);
  server.on("/update", HTTP_POST, handleUpdateDone, handleUpdateUpload);
  server.begin();
}

void loop() {
  server.handleClient();
  readDht();
  readPms();
  static unsigned long lastLog = 0;
  if (millis() - lastLog > 10000) {
    lastLog = millis();
    Serial.printf("T=%s C  H=%s %%  PM1=%d PM2.5=%d PM10=%d\n",
                  num(tempC, 1).c_str(), num(hum, 0).c_str(), pm1, pm25, pm10);
  }
}
