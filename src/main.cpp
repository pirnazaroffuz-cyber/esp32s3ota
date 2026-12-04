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

#ifndef FW_VERSION
#define FW_VERSION ""
#endif

WebServer server(80);

String version() {
  String v = FW_VERSION;
  return v.length() ? v : String("dev");
}

void handleRoot() {
  String html =
    "<!DOCTYPE html><html><head><meta charset='utf-8'>"
    "<meta name='viewport' content='width=device-width,initial-scale=1'>"
    "<title>ESP32-S3 OTA</title>"
    "<style>body{font-family:sans-serif;max-width:420px;margin:30px auto;padding:0 12px}"
    "button{padding:10px 18px;font-size:16px}</style></head><body>"
    "<h2>ESP32-S3</h2>"
    "<p>Версия прошивки: <b>" + version() + "</b></p>"
    "<p>IP: " + WiFi.localIP().toString() + "</p>"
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
  server.on("/update", HTTP_POST, handleUpdateDone, handleUpdateUpload);
  server.begin();
}

void loop() {
  server.handleClient();
  // Zdes potom budet vash kod (mashinka, datchiki i t.d.)
}
