#include <WiFi.h>
#include <WebServer.h>
#include <Preferences.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <DHT.h>

// Pin I/O dipertahankan dari firmware EWS sebelumnya.
#define WATER_LEVEL_PIN 32
#define CONFIG_BUTTON_PIN 0  // Tombol BOOT bawaan sebagian besar board ESP32.
#define STATUS_LED_PIN 2     // LED bawaan ESP32 DevKit; ubah jika board memakai pin lain.
#define DHT_PIN 27
#define DHT_TYPE DHT11

// Ubah ke true bila LED board menyala saat pin LOW.
const bool STATUS_LED_ACTIVE_LOW = false;

const char* PORTAL_AP_SSID = "EWS-SETUP";
const char* PORTAL_AP_PASSWORD = "123456789"; // Ganti sebelum perangkat dipasang di lapangan.

const unsigned long SENSOR_INTERVAL = 500;
const unsigned long SEND_INTERVAL = 30000;
const unsigned long RECONNECT_INTERVAL = 10000;
const unsigned long PORTAL_DELAY = 60000;
const unsigned long DHT_INTERVAL = 2000;
const bool FLOOD_ACTIVE_HIGH = true;

struct DeviceConfig {
  String wifiSSID;
  String wifiPassword;
  String apiUrl;
  String deviceId;
  String location;
  String apiToken;
  String caCertificate;
  int floodThreshold;
};

WebServer server(80);
Preferences preferences;
DeviceConfig config;
DHT dht(DHT_PIN, DHT_TYPE);
// Klien dibuat global agar tidak dihancurkan lebih dulu daripada HTTPClient.
// Ini mencegah crash LWIP/pbuf setelah request POST selesai pada sebagian core ESP32.
WiFiClient apiClient;
WiFiClientSecure secureApiClient;

bool portalActive = false;
int waterLevel = 0;
int alarmState = 0;
float temperature = NAN;
float humidity = NAN;
String floodStatus = "AMAN";
unsigned long lastSensorRead = 0;
unsigned long lastDataSend = 0;
unsigned long lastReconnectAttempt = 0;
unsigned long disconnectedSince = 0;
unsigned long lastDhtRead = 0;

enum LedMode { LED_CONNECTING, LED_CONNECTED, LED_PORTAL };
LedMode ledMode = LED_CONNECTING;

String htmlEscape(String value) {
  value.replace("&", "&amp;");
  value.replace("<", "&lt;");
  value.replace(">", "&gt;");
  value.replace("\"", "&quot;");
  value.replace("'", "&#39;");
  return value;
}

String urlEncode(const String& value) {
  const char* hex = "0123456789ABCDEF";
  String encoded;
  for (size_t index = 0; index < value.length(); index++) {
    const char character = value[index];
    if (isalnum(character) || character == '-' || character == '_' || character == '.' || character == '~') {
      encoded += character;
    } else {
      encoded += '%';
      encoded += hex[(character >> 4) & 0x0F];
      encoded += hex[character & 0x0F];
    }
  }
  return encoded;
}

void loadConfig() {
  preferences.begin("ews-new", true);
  config.wifiSSID = preferences.getString("wifi_ssid", "");
  config.wifiPassword = preferences.getString("wifi_pass", "");
  config.apiUrl = preferences.getString("api_url", "");
  config.deviceId = preferences.getString("device_id", "");
  config.location = preferences.getString("location", "");
  config.apiToken = preferences.getString("api_token", "");
  config.caCertificate = preferences.getString("ca_cert", "");
  config.floodThreshold = preferences.getInt("threshold", 1500);
  preferences.end();
}

void saveConfig() {
  preferences.begin("ews-new", false);
  preferences.putString("wifi_ssid", config.wifiSSID);
  preferences.putString("wifi_pass", config.wifiPassword);
  preferences.putString("api_url", config.apiUrl);
  preferences.putString("device_id", config.deviceId);
  preferences.putString("location", config.location);
  preferences.putString("api_token", config.apiToken);
  preferences.putString("ca_cert", config.caCertificate);
  preferences.putInt("threshold", config.floodThreshold);
  preferences.end();
}

bool isConfigured() {
  return config.wifiSSID.length() > 0 && config.apiUrl.length() > 0 &&
    config.deviceId.length() > 0 && config.apiToken.length() >= 16;
}

void writeStatusLed(bool on) {
  digitalWrite(STATUS_LED_PIN, (on ^ STATUS_LED_ACTIVE_LOW) ? HIGH : LOW);
}

void updateStatusLed() {
  ledMode = portalActive ? LED_PORTAL :
    (WiFi.status() == WL_CONNECTED ? LED_CONNECTED : LED_CONNECTING);
  unsigned long phase = millis();

  if (ledMode == LED_CONNECTED) {
    writeStatusLed(true);                  // Menyala stabil: Wi-Fi terhubung.
  } else if (ledMode == LED_CONNECTING) {
    writeStatusLed((phase % 1000) < 500); // Kedip biasa: mencoba Wi-Fi tersimpan.
  } else {
    unsigned long portalPhase = phase % 2000;
    bool doubleBlink = portalPhase < 120 ||
      (portalPhase >= 260 && portalPhase < 380);
    writeStatusLed(doubleBlink);           // Kedip dua kali: mode setup/pairing.
  }
}

bool isConfigurationRequested() {
  // Jangan tahan BOOT ketika reset: GPIO0 adalah pin bootloader.
  // Tekan setelah ESP menyala, tahan 3 detik dalam 8 detik pertama.
  Serial.println("Tekan BOOT 3 detik dalam 8 detik untuk membuka mode konfigurasi.");
  unsigned long windowStartedAt = millis();
  unsigned long pressedAt = 0;

  while (millis() - windowStartedAt < 8000) {
    if (digitalRead(CONFIG_BUTTON_PIN) == LOW) {
      if (pressedAt == 0) pressedAt = millis();
      if (millis() - pressedAt >= 3000) {
        Serial.println("Mode konfigurasi paksa diaktifkan.");
        return true;
      }
    } else {
      pressedAt = 0;
    }
    delay(20);
  }
  return false;
}

String wifiOptions() {
  String options = "<option value=''>Pilih jaringan Wi-Fi</option>";

  // Hentikan sementara upaya koneksi STA agar radio bebas melakukan scan
  if (WiFi.status() != WL_CONNECTED) {
    WiFi.disconnect(false);
    delay(100);
  }

  WiFi.scanDelete();
  int count = WiFi.scanNetworks(false, true);
  Serial.printf("Hasil scan Wi-Fi: %d\n", count);

  if (count <= 0) {
    options += "<option value=''>Tidak ada jaringan 2,4 GHz terdeteksi</option>";
  } else {
    for (int index = 0; index < count; index++) {
      String ssid = WiFi.SSID(index);
      if (ssid.length() == 0) continue;
      bool duplicate = false;
      for (int previous = 0; previous < index; previous++) {
        if (WiFi.SSID(previous) == ssid) { duplicate = true; break; }
      }
      if (duplicate) continue;
      options += "<option value='" + htmlEscape(ssid) + "'";
      if (ssid == config.wifiSSID) options += " selected";
      options += ">" + htmlEscape(ssid) + " (" + String(WiFi.RSSI(index)) + " dBm)</option>";
    }
  }
  WiFi.scanDelete();
  return options;
}

String configurationPage(const String& message = "") {
  String status = WiFi.status() == WL_CONNECTED
    ? "Terhubung ke <b>" + htmlEscape(WiFi.SSID()) + "</b><br>IP perangkat: <b>" + WiFi.localIP().toString() + "</b>"
    : "Mode konfigurasi aktif. Hubungkan ponsel ke <b>" + String(PORTAL_AP_SSID) + "</b>.";
  String messageBox = message.length() ? "<p class='message'>" + htmlEscape(message) + "</p>" : "";
  String page = R"html(<!doctype html><html lang='id'><head><meta charset='utf-8'><meta name='viewport' content='width=device-width,initial-scale=1'><title>Setup EWS</title><style>
*{box-sizing:border-box}body{margin:0;background:#eef5fc;font-family:Arial;color:#19314b}.card{max-width:500px;margin:20px auto;background:#fff;border-radius:16px;padding:24px;box-shadow:0 8px 28px #14345618}h1{font-size:23px;margin:0}p{line-height:1.5}.status,.message{padding:12px;border-radius:9px;font-size:13px}.status{background:#e9f3ff}.message{background:#fff4d9;color:#805600}label{display:block;font-size:13px;font-weight:bold;margin:17px 0 6px}input,select,textarea{width:100%;padding:12px;border:1px solid #cbd8e6;border-radius:8px;font-size:15px}textarea{min-height:100px;font-family:monospace;font-size:11px}button{width:100%;border:0;border-radius:8px;background:#1267d6;color:#fff;padding:13px;font-weight:bold;margin-top:22px}.secondary{margin-top:8px;background:#fff;color:#1267d6;border:1px solid #1267d6}.note{font-size:12px;color:#63758a}</style></head><body><main class='card'><h1>EWS Device Setup</h1><p>Atur koneksi dan identitas perangkat secara mandiri.</p><div class='status'>{{STATUS}}</div>{{MESSAGE}}<form method='post' action='/save'><label>Jaringan Wi-Fi terdeteksi</label><select name='wifi_ssid'>{{WIFI_OPTIONS}}</select><button class='secondary' type='button' onclick='location.reload()'>Scan ulang jaringan</button><label>Atau isi SSID manual</label><input name='manual_ssid' maxlength='32' placeholder='Untuk SSID tersembunyi / hasil scan kosong'><label>Password Wi-Fi</label><input name='wifi_password' type='password' placeholder='Kosongkan untuk jaringan terbuka'><label>URL API</label><input name='api_url' type='url' required placeholder='http://alamat-server/ews-new/api/ingest.php' value='{{API_URL}}'><label>Device ID</label><input name='device_id' required maxlength='50' value='{{DEVICE_ID}}'><label>Lokasi</label><input name='location' maxlength='100' value='{{LOCATION}}'><label>Token API</label><input name='api_token' type='password' required minlength='16' placeholder='Minimal 16 karakter'><label>Root CA HTTPS (hanya jika URL HTTPS)</label><textarea name='ca_cert' placeholder='-----BEGIN CERTIFICATE-----&#10;...&#10;-----END CERTIFICATE-----'>{{CA_CERT}}</textarea><label>Ambang Banjir (0–4095)</label><input name='threshold' type='number' min='0' max='4095' required value='{{THRESHOLD}}'><button type='submit'>Simpan dan Hubungkan</button></form><p class='note'>ESP32 hanya mendukung Wi-Fi 2,4 GHz. Token tidak ditampilkan kembali demi keamanan.</p></main></body></html>)html";
  page.replace("{{STATUS}}", status);
  page.replace("{{MESSAGE}}", messageBox);
  page.replace("{{WIFI_OPTIONS}}", wifiOptions());
  page.replace("{{API_URL}}", htmlEscape(config.apiUrl));
  page.replace("{{DEVICE_ID}}", htmlEscape(config.deviceId));
  page.replace("{{LOCATION}}", htmlEscape(config.location));
  page.replace("{{CA_CERT}}", htmlEscape(config.caCertificate));
  page.replace("{{THRESHOLD}}", String(config.floodThreshold));
  return page;
}

void startPortal() {
  if (portalActive) return;
  WiFi.mode(WIFI_AP_STA);
  if (WiFi.softAP(PORTAL_AP_SSID, PORTAL_AP_PASSWORD)) {
    portalActive = true;
    server.begin();
    Serial.printf("Portal setup: %s | http://%s\n", PORTAL_AP_SSID, WiFi.softAPIP().toString().c_str());
  }
}

void connectWiFi() {
  if (config.wifiSSID.length() == 0) return;
  WiFi.mode(portalActive ? WIFI_AP_STA : WIFI_STA);
  WiFi.begin(config.wifiSSID.c_str(), config.wifiPassword.c_str());
  Serial.printf("Menghubungkan Wi-Fi: %s\n", config.wifiSSID.c_str());
}

void setupRoutes() {
  server.on("/", HTTP_GET, []() { server.send(200, "text/html", configurationPage()); });
  server.on("/save", HTTP_POST, []() {
    String wifiSSID = server.arg("manual_ssid");
    wifiSSID.trim();
    if (wifiSSID.length() == 0) {
      wifiSSID = server.arg("wifi_ssid");
      wifiSSID.trim();
    }
    String token = server.arg("api_token");
    String caCertificate = server.arg("ca_cert");
    int threshold = server.arg("threshold").toInt();
    if (wifiSSID.length() == 0 || server.arg("api_url").length() == 0 ||
        server.arg("device_id").length() == 0 || token.length() < 16 || threshold < 0 || threshold > 4095) {
      server.send(422, "text/html", configurationPage("Konfigurasi belum lengkap atau tidak valid."));
      return;
    }
    config.wifiSSID = wifiSSID;
    config.wifiPassword = server.arg("wifi_password");
    config.apiUrl = server.arg("api_url"); config.apiUrl.trim();
    config.deviceId = server.arg("device_id"); config.deviceId.trim();
    config.location = server.arg("location"); config.location.trim();
    config.apiToken = token;
    config.caCertificate = caCertificate;
    config.floodThreshold = threshold;
    saveConfig();
    server.send(200, "text/html", "<html><body style='font-family:Arial;text-align:center;padding:40px'><h2>Konfigurasi tersimpan.</h2><p>ESP32 akan restart dan mencoba terhubung.</p></body></html>");
    delay(1500);
    ESP.restart();
  });
  server.onNotFound([]() { server.sendHeader("Location", "http://192.168.4.1", true); server.send(302, "text/plain", ""); });
}

void readSensor() {
  int rawState = digitalRead(WATER_LEVEL_PIN);
  bool floodDetected = FLOOD_ACTIVE_HIGH ? rawState == HIGH : rawState == LOW;
  waterLevel = floodDetected ? 1 : 0;
  floodStatus = floodDetected ? "BANJIR" : "AMAN";
  alarmState = floodStatus == "BANJIR" ? 1 : 0;
  Serial.printf("Sensor banjir=%d | %s | alarm=%d\n", waterLevel, floodStatus.c_str(), alarmState);
}

void readDht() {
  float newHumidity = dht.readHumidity();
  float newTemperature = dht.readTemperature();
  if (isnan(newHumidity) || isnan(newTemperature)) {
    Serial.println("DHT11 belum terbaca.");
    return;
  }
  humidity = newHumidity;
  temperature = newTemperature;
  Serial.printf("DHT11: %.1f %%RH | %.1f C\n", humidity, temperature);
}

bool postReading(HTTPClient& http) {
  String body = "device_id=" + urlEncode(config.deviceId) +
    "&sensor_state=" + String(waterLevel);
  if (!isnan(temperature) && !isnan(humidity)) {
    body += "&temperature=" + String(temperature, 1) + "&humidity=" + String(humidity, 1);
  }
  http.addHeader("Content-Type", "application/x-www-form-urlencoded");
  http.addHeader("X-API-Token", config.apiToken);
  int code = http.POST(body);
  Serial.printf("API response: %d\n", code);
  return code >= 200 && code < 300;
}

void sendReading() {
  if (WiFi.status() != WL_CONNECTED || !isConfigured()) return;
  HTTPClient http;
  bool started = false;
  http.setReuse(false);
  http.setConnectTimeout(5000);
  http.setTimeout(8000);
  if (config.apiUrl.startsWith("https://")) {
    if (config.caCertificate.length() == 0) {
      Serial.println("HTTPS membutuhkan root CA pada konfigurasi perangkat.");
      return;
    }
    secureApiClient.stop();
    secureApiClient.setCACert(config.caCertificate.c_str());
    started = http.begin(secureApiClient, config.apiUrl);
  } else if (config.apiUrl.startsWith("http://")) {
    apiClient.stop();
    started = http.begin(apiClient, config.apiUrl);
  } else {
    Serial.println("URL API harus diawali http:// atau https://");
    return;
  }
  if (!started) {
    Serial.println("Gagal membuka koneksi API.");
    return;
  }
  postReading(http);
  // HTTPClient harus dibersihkan saat klien masih hidup; baru kemudian socket ditutup.
  http.end();
  apiClient.stop();
  secureApiClient.stop();
}

void manageWiFi() {
  if (WiFi.status() == WL_CONNECTED) {
    disconnectedSince = 0;
    return;
  }

  // Jangan paksa reconnect saat portal konfigurasi sedang aktif
  if (portalActive) return;

  unsigned long now = millis();
  if (disconnectedSince == 0) disconnectedSince = now;
  if (isConfigured() && now - lastReconnectAttempt >= RECONNECT_INTERVAL) {
    lastReconnectAttempt = now;
    WiFi.reconnect();
  }
  if (!isConfigured() || now - disconnectedSince >= PORTAL_DELAY) {
    startPortal();
  }
}

void setup() {
  Serial.begin(115200);
  pinMode(WATER_LEVEL_PIN, INPUT);
  pinMode(CONFIG_BUTTON_PIN, INPUT_PULLUP);
  pinMode(STATUS_LED_PIN, OUTPUT);
  writeStatusLed(false);
  dht.begin();
  loadConfig();
  setupRoutes();
  if (isConfigurationRequested() || !isConfigured()) {
    startPortal();
  } else {
    connectWiFi();
  }
  Serial.println("EWS New siap.");
}

void loop() {
  if (portalActive) server.handleClient();
  manageWiFi();
  updateStatusLed();
  unsigned long now = millis();
  if (now - lastSensorRead >= SENSOR_INTERVAL) { lastSensorRead = now; readSensor(); }
  if (now - lastDhtRead >= DHT_INTERVAL) { lastDhtRead = now; readDht(); }
  if (now - lastDataSend >= SEND_INTERVAL) { lastDataSend = now; sendReading(); }
}
