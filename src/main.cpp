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
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <Preferences.h>
#include <ArduinoJson.h>
#include <MD_Parola.h>
#include <MD_MAX72xx.h>

// --- Begushchaya stroka MAX7219 ---
// VCC -> 3V3, GND -> GND, DIN -> GPIO11, CS -> GPIO10, CLK -> GPIO12
// Esli bukvy zerkalnye ili perevernutye, pomenyat FC16_HW na GENERIC_HW
#define MX_HW   MD_MAX72XX::FC16_HW
#define MX_DEVS 4
#define MX_DIN  11
#define MX_CLK  12
#define MX_CS   10
MD_Parola matrix(MX_HW, MX_DIN, MX_CLK, MX_CS, MX_DEVS);
char mxBuf[200];
String mxMessage = "";          // tekst iz Telegram
unsigned long mxMsgUntil = 0;   // do kakogo vremeni pokazyvat soobshchenie
bool mxShowTemp = true;

// --- Pishchalka i ultrazvuk HC-SR04 ---
// Pishchalka: minus -> GND, S -> GPIO13
// HC-SR04: VCC -> 5V (otdelnoe pitanie), GND -> GND, TRIG -> GPIO5,
//          ECHO -> GPIO6 cherez delitel (1 kOm + 2 kOm), t.k. ECHO vydayot 5V
#define BUZZER_PIN 13
#define TRIG_PIN 5
#define ECHO_PIN 6
#define NEAR_CM 50
float distCm = -1;
bool wasNear = false;
bool guardOn = false;          // /guard - soobshchat v Telegram, kogda kto-to podoshel
unsigned long lastDist = 0, lastAlert = 0;
void beep(int ms);

// --- Kartinki 8x8: serdechko i smaylik (pokazyvayutsya, kogda podnosish ruku) ---
const uint8_t IMG_HEART[8]  = {0x00,0x66,0xFF,0xFF,0xFF,0x7E,0x3C,0x18};
const uint8_t IMG_HEART2[8] = {0x00,0x00,0x24,0x7E,0x7E,0x3C,0x18,0x00};
const uint8_t IMG_SMILE[8]  = {0x3C,0x42,0xA5,0x81,0xA5,0x99,0x42,0x3C};
unsigned long faceStart = 0;
bool faceOn = false;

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


// --- Telegram-bot: pokazaniya iz lyubogo mesta ---
// Token vvoditsya na stranice platy (ne hranitsya na GitHub).
// Pervyy, kto napishet botu, stanovitsya vladelcem (chat sohranyaetsya).
Preferences prefs;
String tgToken, tgChat;
long tgOffset = 0;
unsigned long lastTg = 0;

String urlEncode(const String &s) {
  String o; char b[4];
  for (size_t i = 0; i < s.length(); i++) {
    char c = s[i];
    if (isalnum((unsigned char)c) || c == '-' || c == '_' || c == '.') o += c;
    else { snprintf(b, sizeof(b), "%%%02X", (uint8_t)c); o += b; }
  }
  return o;
}

String tgCall(const String &method, const String &query) {
  WiFiClientSecure client;
  client.setInsecure();
  HTTPClient http;
  http.setTimeout(5000);
  String url = "https://api.telegram.org/bot" + tgToken + "/" + method + "?" + query;
  if (!http.begin(client, url)) return "";
  int code = http.GET();
  String body = code == 200 ? http.getString() : "";
  http.end();
  return body;
}

String num(float v, int d);
String num(int v);
String airQuality();

String readingsText() {
  String t = "🏠 Дома сейчас\n";
  t += "🌡 Температура: " + num(tempC, 1) + " °C\n";
  t += "💧 Влажность: " + num(hum, 0) + " %";
  if (pm25 >= 0) t += "\n🌫 PM2.5: " + num(pm25) + " мкг/м³ (" + airQuality() + ")";
  return t;
}

void tgSend(const String &chat, const String &text) {
  tgCall("sendMessage", "chat_id=" + chat + "&text=" + urlEncode(text));
}

void pollTelegram() {
  if (tgToken.length() < 20 || WiFi.status() != WL_CONNECTED) return;
  if (millis() - lastTg < 3000) return;
  lastTg = millis();
  String body = tgCall("getUpdates", "timeout=0&limit=5&offset=" + String(tgOffset));
  if (body.isEmpty()) return;
  JsonDocument doc;
  if (deserializeJson(doc, body)) return;
  for (JsonObject u : doc["result"].as<JsonArray>()) {
    tgOffset = u["update_id"].as<long>() + 1;
    JsonObject m = u["message"];
    if (m.isNull()) continue;
    String chat = String(m["chat"]["id"].as<long long>());
    String text = m["text"] | "";
    if (tgChat.isEmpty()) {
      tgChat = chat;
      prefs.putString("chat", tgChat);
    }
    if (chat != tgChat) { tgSend(chat, "Этот бот уже привязан к другому владельцу."); continue; }
    if (text == "/start" || text == "/help")
      tgSend(chat, "Привет! Я твоя домашняя станция.\n/temp — температура и влажность\nЛюбой другой текст — покажу на бегущей строке (10 минут).\n/clear — убрать текст со строки\n/guard — вкл/выкл охрану\n/beep — пикнуть\n/love — сердечко и смайлик");
    else if (text == "/temp")
      tgSend(chat, readingsText());
    else if (text == "/guard") {
      guardOn = !guardOn;
      tgSend(chat, guardOn ? "Охрана включена: напишу, если кто-то подойдёт." : "Охрана выключена.");
    } else if (text == "/love") {
      faceOn = true; faceStart = millis();
      tgSend(chat, "❤️ Показываю сердечко и смайлик!");
    } else if (text == "/beep") {
      beep(300);
      tgSend(chat, "Пикнула!");
    } else if (text == "/clear") {
      mxMessage = ""; mxMsgUntil = 0;
      tgSend(chat, "Строка снова показывает температуру.");
    } else if (text.length() && text[0] != '/') {
      mxMessage = text; mxMsgUntil = millis() + 600000UL;
      tgSend(chat, "Показываю на бегущей строке: " + text);
    } else
      tgSend(chat, readingsText());
  }
}

void handleTg() {
  if (server.hasArg("token")) {
    tgToken = server.arg("token");
    tgToken.trim();
    tgChat = "";
    tgOffset = 0;
    prefs.putString("token", tgToken);
    prefs.putString("chat", "");
  }
  server.sendHeader("Location", "/");
  server.send(303);
}

// Matrica umeet tolko latinicu: russkie bukvy perevodim v translit
String translit(const String &in) {
  static const char *ru[] = {"а","б","в","г","д","е","ё","ж","з","и","й","к","л","м","н","о","п","р","с","т","у","ф","х","ц","ч","ш","щ","ъ","ы","ь","э","ю","я"};
  static const char *la[] = {"a","b","v","g","d","e","yo","zh","z","i","y","k","l","m","n","o","p","r","s","t","u","f","h","ts","ch","sh","sch","","y","","e","yu","ya"};
  String s = in, out;
  for (size_t i = 0; i < s.length();) {
    uint8_t c = s[i];
    if (c < 0x80) { out += (char)c; i++; continue; }
    int len = (c >= 0xF0) ? 4 : (c >= 0xE0) ? 3 : 2;
    String ch = s.substring(i, i + len);
    bool upper = false; String r = "?";
    for (int k = 0; k < 33; k++) {
      if (ch == ru[k]) { r = la[k]; break; }
    }
    if (r == "?") {
      // zaglavnye: А..Я = D0 90..D0 AF, Ё = D0 81
      if (len == 2 && (uint8_t)s[i] == 0xD0 && (uint8_t)s[i+1] >= 0x90 && (uint8_t)s[i+1] <= 0xAF) {
        uint8_t idx = (uint8_t)s[i+1] - 0x90;            // 0..31 bez Ё
        static const int map[] = {0,1,2,3,4,5,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31,32};
        r = la[map[idx]]; upper = true;
      } else if (len == 2 && (uint8_t)s[i] == 0xD0 && (uint8_t)s[i+1] == 0x81) { r = "yo"; upper = true; }
    }
    if (upper && r.length()) r[0] = toupper(r[0]);
    if (r != "?") out += r;      // emodzi i prochee propuskaem
    i += len;
  }
  return out;
}

void beep(int ms) { tone(BUZZER_PIN, 2000, ms); }

void readDistance() {
  if (millis() - lastDist < 200) return;
  lastDist = millis();
  digitalWrite(TRIG_PIN, LOW); delayMicroseconds(2);
  digitalWrite(TRIG_PIN, HIGH); delayMicroseconds(10);
  digitalWrite(TRIG_PIN, LOW);
  unsigned long us = pulseIn(ECHO_PIN, HIGH, 25000);
  distCm = us ? us / 58.0 : -1;
  bool near = distCm > 2 && distCm < NEAR_CM;
  if (near && !wasNear && millis() - lastAlert > 10000) {
    lastAlert = millis();
    beep(150);
    faceOn = true;
    faceStart = millis();
    if (guardOn && tgChat.length())
      tgSend(tgChat, "🚶 Кто-то подошёл к станции (" + String((int)distCm) + " см)");
  }
  wasNear = near;
}

void drawImage(const uint8_t *img) {
  MD_MAX72XX *mx = matrix.getGraphicObject();
  mx->control(MD_MAX72XX::UPDATE, MD_MAX72XX::OFF);
  mx->clear();
  for (uint8_t d = 0; d < MX_DEVS; d++)
    for (uint8_t r = 0; r < 8; r++) mx->setRow(d, r, img[r]);
  mx->control(MD_MAX72XX::UPDATE, MD_MAX72XX::ON);
}

// Serdechko bjotsya ~2.4 s, potom smaylik ~2.5 s, potom snova temperatura
bool updateFace() {
  if (!faceOn) return false;
  static int lastFrame = -1;
  unsigned long t = millis() - faceStart;
  int frame;
  if (t < 2400) frame = (t / 300) % 2;      // 0 = bolshoe, 1 = maloe serdce
  else if (t < 4900) frame = 2;             // smaylik
  else {
    faceOn = false; lastFrame = -1;
    matrix.displayClear();
    matrix.displayReset();
    return false;
  }
  if (frame != lastFrame) {
    lastFrame = frame;
    drawImage(frame == 0 ? IMG_HEART : frame == 1 ? IMG_HEART2 : IMG_SMILE);
  }
  return true;
}

void updateMatrix() {
  if (updateFace()) return;
  if (!matrix.displayAnimate()) return;   // eshche krutitsya
  String t;
  if (mxMessage.length() && millis() < mxMsgUntil && !mxShowTemp) t = translit(mxMessage);
  else t = "T " + num(tempC, 1) + "C  H " + num(hum, 0) + "%";
  if (mxMessage.length() && millis() < mxMsgUntil) mxShowTemp = !mxShowTemp; else mxShowTemp = true;
  t.toCharArray(mxBuf, sizeof(mxBuf));
  matrix.displayText(mxBuf, PA_LEFT, 60, 0, PA_SCROLL_LEFT, PA_SCROLL_LEFT);
}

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
    "<script>setInterval(function(){var b=false;document.querySelectorAll('input').forEach(function(i){if(i.value)b=true});if(!b)location.reload()},10000)</script>"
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
    "<p>Расстояние: <b>" + (distCm < 0 ? String("--") : String(distCm, 0)) + " см</b></p>"
    "<p><a href='/'>Обновить</a></p><hr>"
    "<h3>Telegram-бот</h3>"
    "<p>" + String(tgToken.length() ? (tgChat.length() ? "Подключён ✅" : "Токен сохранён, напиши боту /start") : "Не настроен") + "</p>"
    "<form method='POST' action='/tg'>"
    "<input name='token' placeholder='Токен от BotFather' style='width:100%;padding:8px'><br><br>"
    "<button type='submit'>Сохранить токен</button></form><hr>"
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
  pinMode(TRIG_PIN, OUTPUT);
  pinMode(ECHO_PIN, INPUT);
  pinMode(BUZZER_PIN, OUTPUT);
  beep(100);
  matrix.begin();
  matrix.setIntensity(2);   // nizkaya yarkost: pitanie ot 3.3V
  matrix.displayClear();
  matrix.displayText("Hello", PA_LEFT, 60, 0, PA_SCROLL_LEFT, PA_SCROLL_LEFT);
  prefs.begin("station", false);
  tgToken = prefs.getString("token", "");
  tgChat = prefs.getString("chat", "");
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
  server.on("/tg", HTTP_POST, handleTg);
  server.on("/update", HTTP_POST, handleUpdateDone, handleUpdateUpload);
  server.begin();
}

void loop() {
  server.handleClient();
  readDht();
  readPms();
  pollTelegram();
  readDistance();
  updateMatrix();
  static unsigned long lastLog = 0;
  if (millis() - lastLog > 10000) {
    lastLog = millis();
    Serial.printf("T=%s C  H=%s %%  PM1=%d PM2.5=%d PM10=%d\n",
                  num(tempC, 1).c_str(), num(hum, 0).c_str(), pm1, pm25, pm10);
  }
}
