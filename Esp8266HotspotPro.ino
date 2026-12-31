#include <ESP8266WiFi.h>
#include <ESP8266WebServer.h>
#include <DNSServer.h>

const char* AP_SSID = "MY_WIFI_ZONE";
const char* AP_PASS = "12345678";

DNSServer dnsServer;
ESP8266WebServer server(80);

struct Voucher {
  const char* code;
  unsigned long durationSec;
  bool used;
};

Voucher vouchers[5] = {
  {"TEST5M", 300,    false},
  {"WIFI1H", 3600,   false},
  {"WIFI3H", 10800,  false},
  {"WIFI1D", 86400,  false},
  {"VIP1W",  604800, false}
};

unsigned long sessionExpire = 0;
String activeCode = "";

String htmlPage(const String& msg = "") {
  unsigned long nowSec = millis() / 1000;
  long rem = (sessionExpire > nowSec) ? (long)(sessionExpire - nowSec) : 0;

  String h;
  h.reserve(1400);
  h += "<!doctype html><html><head><meta name='viewport' content='width=device-width,initial-scale=1'>";
  h += "<title>WiFi Voucher Portal</title>";
  h += "<style>body{font-family:sans-serif;background:#0f172a;color:#e2e8f0;padding:20px}";
  h += ".card{max-width:420px;margin:auto;background:#1e293b;padding:20px;border-radius:12px}";
  h += "input,button{width:100%;padding:12px;margin-top:10px;border-radius:8px;border:0;box-sizing:border-box}";
  h += "button{background:#22c55e;color:#052e16;font-weight:700}";
  h += ".msg{background:#334155;padding:10px;border-radius:8px;margin-bottom:12px}</style></head>";
  h += "<body><div class='card'><h2>";
  h += AP_SSID;
  h += "</h2>";
  if (msg.length() > 0) {
    h += "<div class='msg'>" + msg + "</div>";
  }
  h += "<p>Status: <b>";
  if (rem > 0) {
    h += "Active (" + String(rem) + "s left)";
  } else {
    h += "Locked";
  }
  h += "</b></p>";
  h += "<form action='/login' method='POST'>";
  h += "<input name='code' placeholder='Enter Voucher (e.g. TEST5M)' required>";
  h += "<button type='submit'>Activate Voucher</button></form>";
  h += "<p style='font-size:12px;opacity:.75'>Demo codes: TEST5M, WIFI1H, WIFI3H, WIFI1D, VIP1W</p>";
  h += "</div></body></html>";
  return h;
}

void handleRoot() {
  server.send(200, "text/html", htmlPage());
}

void handleLogin() {
  String code = server.arg("code");
  code.trim();
  code.toUpperCase();

  for (int i = 0; i < 5; i++) {
    if (code == vouchers[i].code) {
      if (vouchers[i].used && activeCode != code) {
        server.send(200, "text/html", htmlPage("Voucher already used."));
        return;
      }
      vouchers[i].used = true;
      activeCode = code;
      sessionExpire = (millis() / 1000) + vouchers[i].durationSec;
      server.send(200, "text/html", htmlPage("Connected with " + code));
      return;
    }
  }
  server.send(200, "text/html", htmlPage("Invalid voucher code."));
}

void setup() {
  Serial.begin(115200);
  WiFi.mode(WIFI_AP);
  WiFi.softAP(AP_SSID, AP_PASS);

  dnsServer.start(53, "*", WiFi.softAPIP());

  server.on("/", handleRoot);
  server.on("/login", HTTP_POST, handleLogin);
  server.onNotFound([]() {
    server.sendHeader("Location", String("http://") + WiFi.softAPIP().toString() + "/", true);
    server.send(302, "text/plain", "");
  });
  server.begin();
}

void loop() {
  dnsServer.processNextRequest();
  server.handleClient();
}
