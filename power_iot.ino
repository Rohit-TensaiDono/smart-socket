// AmiSense Power IoT - ESP32 (ESP32-WROOM-32, 30-pin)
// Core: ESP32 3.3.0
// PZEM004T (UART2: RX=16, TX=17), STTS22H via SparkFun lib (I2C: SDA=21, SCL=22)
// Relay: GPIO25
// RGB LED (common cathode to GND): R=15, G=2, B=4
//
// Behavior:
// - Boot: try WiFi creds from Preferences. If fail -> start config AP (captive page).
// - Config AP SSID: AmiSenseSetup-XXXXXX (open). Portal: http://<any> (captive) or http://setup.local
// - Portal asks: Device Name, WiFi SSID, Password -> saves -> reboot.
// - STA mode: starts mDNS as <DeviceName>.local and a TCP server on port 5001.
// - TCP protocol (newline-terminated):
//     "log" -> JSON telemetry {device, ip, voltage, current, power, energy, tempC}
//     "on"  -> relay ON (GPIO25 HIGH), ACK blink
//     "off" -> relay OFF (GPIO25 LOW),  ACK blink
//
// LED states:
// - Red      = connecting/failed WiFi
// - Blue     = AP config portal active
// - Green    = STA connected (ready)
// - Blue blink (short) = command ACK
//
// Required libraries:
// - SparkFun_Temperature_Sensor_-_STTS22H (v1.0.1)
// - PZEM004Tv30 (v1.2.1) by mandulaj

#include <Arduino.h>
#include <WiFi.h>
#include <WebServer.h>
#include <DNSServer.h>
#include <ESPmDNS.h>
#include <Preferences.h>
#include <Wire.h>
#include <PZEM004Tv30.h>
#include <SparkFun_STTS22H.h>

// ---------------- Hardware pins ----------------
#define RELAY_PIN 25
#define LED_R     15
#define LED_G     2
#define LED_B     4
#define LED_ACTIVE_LOW false
#define SDA_PIN   21
#define SCL_PIN   22

// UART2 for PZEM: RX=16, TX=17
PZEM004Tv30 pzem(Serial2, 16, 17);

// ---------------- Globals ----------------
Preferences prefs;
WebServer server(80);
DNSServer dns;
WiFiServer tcpServer(5001);

SparkFun_STTS22H stts;
float lastTempC = NAN;
String deviceName = "AmiSense_Power_IoT";
uint16_t hubPort = 5001;

// ---------------- WiFi creds (PLACE THIS EARLY!) ----------------
struct WifiCreds {
  String ssid;
  String pass;
  String name;
};

// ---------------- LED helpers ----------------
inline uint8_t lvl(uint8_t v) { return LED_ACTIVE_LOW ? !v : v; }
void ledOff()    { digitalWrite(LED_R, lvl(0)); digitalWrite(LED_G, lvl(0)); digitalWrite(LED_B, lvl(0)); }
void ledRed()    { digitalWrite(LED_R, lvl(1)); digitalWrite(LED_G, lvl(0)); digitalWrite(LED_B, lvl(0)); }
void ledGreen()  { digitalWrite(LED_R, lvl(0)); digitalWrite(LED_G, lvl(1)); digitalWrite(LED_B, lvl(0)); }
void ledBlue()   { digitalWrite(LED_R, lvl(0)); digitalWrite(LED_G, lvl(0)); digitalWrite(LED_B, lvl(1)); }
void ledAck()    { ledBlue(); delay(150); ledGreen(); } // short blink ACK

// ---------------- Utils ----------------
String chipSuffix() {
  uint32_t id = (uint32_t)(ESP.getEfuseMac() & 0xFFFFFF);
  char buf[9];
  snprintf(buf, sizeof(buf), "%06X", (unsigned int)id);
  return String(buf);
}

void setRelay(bool on) { digitalWrite(RELAY_PIN, on ? HIGH : LOW); }

// ---------------- Prefs ----------------
WifiCreds loadCreds() {
  WifiCreds c;
  prefs.begin("amisense", true);
  c.ssid = prefs.getString("ssid", "");
  c.pass = prefs.getString("pass", "");
  c.name = prefs.getString("name", String("AmiSense_Power_IoT-") + chipSuffix());
  prefs.end();
  return c;
}

void saveCreds(const WifiCreds &c) {
  prefs.begin("amisense", false);
  prefs.putString("ssid", c.ssid);
  prefs.putString("pass", c.pass);
  prefs.putString("name", c.name);
  prefs.end();
}

// ---------------- AP config portal ----------------
void startConfigAP() {
  WiFi.mode(WIFI_AP);
  String apName = "AmiSenseSetup-" + chipSuffix();
  WiFi.softAP(apName.c_str());
  IPAddress apIP = WiFi.softAPIP();

  // DNS: captive wildcard
  dns.start(53, "*", apIP);

  // Minimal portal (root & /save)
  server.on("/", []() {
    String html = F("<!DOCTYPE html><html><head><meta name='viewport' content='width=device-width,initial-scale=1'>"
                    "<title>AmiSense Setup</title></head><body>"
                    "<h2>AmiSense Power IoT - Setup</h2>"
                    "<form method='POST' action='/save'>"
                    "Device Name:<br><input name='name' placeholder='AmiSense_Power_IoT-XXXXXX'><br><br>"
                    "WiFi SSID:<br><input name='ssid'><br><br>"
                    "WiFi Password:<br><input name='pass' type='password'><br><br>"
                    "<input type='submit' value='Save & Reboot'>"
                    "</form>"
                    "<p>After reboot, device will appear as <code>&lt;DeviceName&gt;.local</code> via mDNS.</p>"
                    "</body></html>");
    server.send(200, "text/html", html);
  });

  server.on("/save", []() {
    WifiCreds c;
    c.name = server.arg("name");
    c.ssid = server.arg("ssid");
    c.pass = server.arg("pass");
    if (c.name.length() == 0) c.name = String("AmiSense_Power_IoT-") + chipSuffix();
    saveCreds(c);
    server.send(200, "text/html", "Saved. Rebooting...");
    delay(1000);
    ESP.restart();
  });

  server.begin();
  Serial.println("[AP] Config AP started: " + apName + "  IP: " + apIP.toString());
  ledBlue(); // AP mode indicator
}

// ---------------- WiFi (STA) ----------------
bool connectWiFi(const WifiCreds &c) {
  if (c.ssid.isEmpty()) return false;
  WiFi.mode(WIFI_STA);
  WiFi.begin(c.ssid.c_str(), c.pass.c_str());
  Serial.printf("Connecting to SSID: %s\n", c.ssid.c_str());
  ledRed();
  unsigned long start = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - start < 20000) {
    delay(500);
    Serial.print(".");
  }
  Serial.println();
  if (WiFi.status() == WL_CONNECTED) {
    Serial.println("WiFi OK. IP: " + WiFi.localIP().toString());
    return true;
  }
  Serial.println("WiFi FAILED");
  return false;
}

// ---------------- mDNS ----------------
bool startMDNS(const String &name) {
  if (!MDNS.begin(name.c_str())) {
    Serial.println("mDNS start failed");
    return false;
  }
  MDNS.addService("amisense", "tcp", 5001); // hub can browse this
  MDNS.addService("http", "tcp", 80);
  Serial.println("mDNS: " + name + ".local");
  return true;
}

// ---------------- Sensors ----------------
void initSensors() {
  Wire.begin(SDA_PIN, SCL_PIN);
  if (!stts.begin()) {
    Serial.println("STTS22H not found (will keep trying).");
  } else {
    stts.setDataRate(STTS22H_1Hz);
    stts.enableAutoIncrement(); // needed to read both temp regs
  }
}

void updateTemp() {
  float tC;
  if (stts.dataReady() && stts.getTemperatureC(&tC)) {
    lastTempC = tC;
  }
}

String buildTelemetryJSON() {
  float v = pzem.voltage();
  float i = pzem.current();
  float p = pzem.power();
  float e = pzem.energy();
  updateTemp();

  String j = "{";
  j += "\"device\":\"" + deviceName + "\",";
  j += "\"ip\":\"" + WiFi.localIP().toString() + "\",";
  j += "\"voltage\":" + String(isnan(v)?-1:v,2) + ",";
  j += "\"current\":" + String(isnan(i)?-1:i,3) + ",";
  j += "\"power\":"   + String(isnan(p)?-1:p,2) + ",";
  j += "\"energy\":"  + String(isnan(e)?-1:e,3) + ",";
  j += "\"tempC\":"   + String(isnan(lastTempC)?-999:lastTempC,2);
  j += "}";
  return j;
}

// ---------------- TCP handling ----------------
void handleTCP() {
  WiFiClient client = tcpServer.accept();
  if (!client) return;

  client.setTimeout(2000);
  String cmd = client.readStringUntil('\n');
  cmd.trim();

  if (cmd.equalsIgnoreCase("log")) {
    String j = buildTelemetryJSON();
    client.println(j);
    Serial.println("[TCP TX] " + j);
  } else if (cmd.equalsIgnoreCase("on")) {
    setRelay(true);
    client.println("{\"ok\":true,\"relay\":\"on\"}");
    ledAck();
  } else if (cmd.equalsIgnoreCase("off")) {
    setRelay(false);
    client.println("{\"ok\":true,\"relay\":\"off\"}");
    ledAck();
  } else {
    client.println("{\"ok\":false,\"err\":\"unknown cmd\"}");
  }

  client.stop(); // removed deprecated flush()
}

// ---------------- Setup / Loop ----------------
void setup() {
  Serial.begin(115200);

  pinMode(RELAY_PIN, OUTPUT);
  pinMode(LED_R, OUTPUT);
  pinMode(LED_G, OUTPUT);
  pinMode(LED_B, OUTPUT);
  ledOff();
  setRelay(false);

  initSensors();

  WifiCreds creds = loadCreds();
  deviceName = creds.name;

  if (!connectWiFi(creds)) {
    startConfigAP(); // captive setup
    return;          // loop() will service portal
  }

  // STA mode success
  startMDNS(deviceName);
  tcpServer.begin();     // TCP service for hub
  ledGreen();            // ready
}

void loop() {
  if (WiFi.getMode() == WIFI_AP) {
    dns.processNextRequest();
    server.handleClient();
    delay(10);
    return;
  }

  handleTCP();
  delay(5);
}
