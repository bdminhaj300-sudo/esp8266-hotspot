#include <ESP8266WiFi.h>
#include <ESP8266WebServer.h>
#include <DNSServer.h>
#include <LittleFS.h>
#include <WiFiClientSecure.h>
#include <vector>
#include <algorithm>

// ==================== DATA STRUCTURES ====================
struct Voucher {
  String code;
  unsigned long durationSec;
  int price;
  bool used;
};

struct ActiveSession {
  String ip;
  String mac;
  String code;
  unsigned long expireAt; // millis() / 1000
  bool permanent;         // Admin/Manual whitelist
};

struct Config {
  String brandName = "MY WIFI ZONE";
  String supportPhone = "01700000000";
  String packagesText = "1 Hour - 10 Tk | 1 Day - 30 Tk | 7 Days - 100 Tk";
  String apSSID = "MY_WIFI_ZONE";
  String apPass = "";
  String adminPass = "";
  String staSSID = "";
  String staPass = "";
  String tgToken = "";
  String tgChatId = "";
  int freeTrialMin = 10;
  int totalRevenue = 0;
};

// ==================== GLOBALS ====================
Config cfg;
std::vector<Voucher> vouchers;
std::vector<ActiveSession> sessions;
std::vector<String> trialUsedMACs;

ESP8266WebServer server(80);
DNSServer dnsServer;
const byte DNS_PORT = 53;
const String SESSION_TOKEN = "esp8266_admin_ok=1";

// ==================== HELPERS ====================
unsigned long nowSec() { return millis() / 1000UL; }

String makeRandomCode(int len = 6) {
  const char chars[] = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";
  String out = "";
  for (int i = 0; i < len; i++) {
    out += chars[random(0, sizeof(chars) - 1)];
  }
  return out;
}

String getClientMAC(const String& ipStr) {
  struct station_info* stat_info = wifi_softap_get_station_info();
  while (stat_info != NULL) {
    IPAddress ip(&stat_info->ip);
    if (ip.toString() == ipStr) {
      char macBuf[18];
      snprintf(macBuf, sizeof(macBuf), "%02X:%02X:%02X:%02X:%02X:%02X",
               stat_info->bssid[0], stat_info->bssid[1], stat_info->bssid[2],
               stat_info->bssid[3], stat_info->bssid[4], stat_info->bssid[5]);
      wifi_softap_free_station_info();
      return String(macBuf);
    }
    stat_info = STAILQ_NEXT(stat_info, next);
  }
  wifi_softap_free_station_info();
  return ipStr;
}

bool isAuthed() {
  if (!server.hasHeader("Cookie")) return false;
  return server.header("Cookie").indexOf(SESSION_TOKEN) >= 0;
}

void cleanupExpiredSessions() {
  unsigned long t = nowSec();
  sessions.erase(std::remove_if(sessions.begin(), sessions.end(),
    [t](const ActiveSession& s) {
      return !s.permanent && t >= s.expireAt;
    }), sessions.end());
}

ActiveSession* findSession(const String& ip) {
  cleanupExpiredSessions();
  for (auto& s : sessions) {
    if (s.ip == ip) return &s;
  }
  return nullptr;
}

// ==================== STORAGE (LittleFS) ====================
void saveConfig() {
  File f = LittleFS.open("/cfg.txt", "w");
  if (!f) return;
  f.println(cfg.brandName);
  f.println(cfg.supportPhone);
  f.println(cfg.packagesText);
  f.println(cfg.apSSID);
  f.println(cfg.apPass);
  f.println(cfg.adminPass);
  f.println(cfg.staSSID);
  f.println(cfg.staPass);
  f.println(cfg.tgToken);
  f.println(cfg.tgChatId);
  f.println(cfg.freeTrialMin);
  f.println(cfg.totalRevenue);
  f.close();
}

void loadConfig() {
  if (!LittleFS.exists("/cfg.txt")) return;
  File f = LittleFS.open("/cfg.txt", "r");
  if (!f) return;
  auto rd = [&]() { String s = f.readStringUntil('\n'); s.trim(); return s; };
  cfg.brandName    = rd();
  cfg.supportPhone = rd();
  cfg.packagesText = rd();
  cfg.apSSID       = rd();
  cfg.apPass       = rd();
  cfg.adminPass    = rd();
  cfg.staSSID      = rd();
  cfg.staPass      = rd();
  cfg.tgToken      = rd();
  cfg.tgChatId     = rd();
  int tr           = rd().toInt();
  if (tr > 0) cfg.freeTrialMin = tr;
  cfg.totalRevenue = rd().toInt();
  f.close();
}

void saveVouchers() {
  File f = LittleFS.open("/vouchers.csv", "w");
  if (!f) return;
  for (auto& v : vouchers) {
    f.printf("%s,%lu,%d,%d\n", v.code.c_str(), v.durationSec, v.price, v.used ? 1 : 0);
  }
  f.close();
}

void loadVouchers() {
  if (!LittleFS.exists("/vouchers.csv")) return;
  File f = LittleFS.open("/vouchers.csv", "r");
  if (!f) return;
  vouchers.clear();
  while (f.available()) {
    String line = f.readStringUntil('\n');
    line.trim();
    if (line.length() < 5) continue;
    int c1 = line.indexOf(',');
    int c2 = line.indexOf(',', c1 + 1);
    int c3 = line.indexOf(',', c2 + 1);
    if (c1 < 0 || c2 < 0 || c3 < 0) continue;
    Voucher v;
    v.code = line.substring(0, c1);
    v.durationSec = line.substring(c1 + 1, c2).toInt();
    v.price = line.substring(c2 + 1, c3).toInt();
    v.used = line.substring(c3 + 1).toInt() == 1;
    vouchers.push_back(v);
  }
  f.close();
}

void sendTelegram(const String& msg) {
  if (cfg.tgToken == "" || cfg.tgChatId == "" || WiFi.status() != WL_CONNECTED) return;
  WiFiClientSecure client;
  client.setInsecure();
  client.setTimeout(3000);
  if (!client.connect("api.telegram.org", 443)) return;
  String enc = msg;
  enc.replace(" ", "%20");
  enc.replace("\n", "%0A");
  String req = "GET /bot" + cfg.tgToken + "/sendMessage?chat_id=" + cfg.tgChatId +
               "&text=" + enc + " HTTP/1.1\r\nHost: api.telegram.org\r\nConnection: close\r\n\r\n";
  client.print(req);
  client.stop();
}

// ==================== SHARED CSS ====================
String baseCSS() {
  return "<style>"
         ":root{--p:#0f766e;--d:#0f172a;--bg:#f1f5f9;--card:#fff;--mut:#64748b;--err:#dc2626;--ok:#16a34a}"
         "*{box-sizing:border-box}body{font-family:system-ui,-apple-system,sans-serif;background:var(--bg);color:var(--d);margin:0;padding:16px}"
         ".wrap{max-width:460px;margin:16px auto}.wrap-lg{max-width:860px;margin:10px auto}"
         ".card{background:var(--card);border-radius:14px;padding:20px;box-shadow:0 4px 16px rgba(15,23,42,.07);margin-bottom:14px}"
         ".top{display:flex;justify-content:space-between;align-items:center;gap:8px}"
         "h2,h3{margin:0 0 10px}.mut{color:var(--mut);font-size:13px}"
         "input,select,button{width:100%;padding:11px;margin:6px 0;border-radius:9px;border:1px solid #cbd5e1;font-size:14px}"
         "button,.btn{background:var(--p);color:#fff;border:none;font-weight:600;cursor:pointer;text-decoration:none;display:inline-block;text-align:center}"
         ".btn-sec{background:#334155}.btn-del{background:var(--err);padding:6px 10px;width:auto;font-size:12px;border-radius:6px}"
         ".btn-sm{padding:6px 12px;width:auto;font-size:13px}"
         ".grid{display:grid;grid-template-columns:repeat(auto-fit,minmax(140px,1fr));gap:10px;margin-bottom:12px}"
         ".stat{background:#f8fafc;border:1px solid #e2e8f0;border-radius:10px;padding:12px;text-align:center}"
         ".stat b{font-size:22px;display:block;color:var(--p)}"
         ".msg{padding:10px;border-radius:8px;font-size:13px;margin:8px 0}"
         ".err{background:#fee2e2;color:var(--err)}.ok{background:#dcfce7;color:var(--ok)}"
         "table{width:100%;border-collapse:collapse;font-size:13px}th,td{padding:8px;border-bottom:1px solid #e2e8f0;text-align:left}"
         ".pkg{background:#f0fdfa;border:1px solid #99f6e4;padding:10px;border-radius:8px;font-size:13px;margin:10px 0}"
         "</style>";
}

// ==================== USER PORTAL ====================
String renderPortal(const String& errMsg = "") {
  String h = "<!doctype html><html><head><meta charset='utf-8'><meta name='viewport' content='width=device-width,initial-scale=1'>"
             "<title>" + cfg.brandName + "</title>" + baseCSS() + "</head><body><div class='wrap'><div class='card'>";
  h += "<div class='top'><h2 id='title'>" + cfg.brandName + "</h2>"
       "<button class='btn-sm btn-sec' type='button' onclick='toggleLang()'>EN / বাং</button></div>";
  h += "<div class='pkg' id='pkgs'>" + cfg.packagesText + "</div>";
  if (errMsg != "") h += "<div class='msg err'>" + errMsg + "</div>";
  h += "<form method='POST' action='/redeem'>"
       "<label class='mut' id='lbl'>Voucher Code</label>"
       "<input name='code' id='inp' placeholder='Enter voucher code' required autocomplete='off'>"
       "<button type='submit' id='btnConnect'>Connect Now</button></form>";
  h += "<form method='POST' action='/trial'>"
       "<button type='submit' class='btn-sec' id='btnTrial'>Free Trial (" + String(cfg.freeTrialMin) + " Min)</button></form>";
  h += "<p class='mut' id='sup' style='text-align:center;margin-top:12px'>Support: " + cfg.supportPhone + "</p>";
  h += "<div style='text-align:center;margin-top:8px'><a href='/admin' class='mut'>Admin Panel</a></div>";
  h += "</div></div><script>"
       "let bn=false;"
       "function toggleLang(){bn=!bn;"
       "document.getElementById('lbl').innerText=bn?'ভাউচার কোড':'Voucher Code';"
       "document.getElementById('inp').placeholder=bn?'আপনার ভাউচার কোড লিখুন':'Enter voucher code';"
       "document.getElementById('btnConnect').innerText=bn?'সংযোগ করুন':'Connect Now';"
       "document.getElementById('btnTrial').innerText=bn?'ফ্রি ট্রায়াল (" + String(cfg.freeTrialMin) + " মিনিট)':'Free Trial (" + String(cfg.freeTrialMin) + " Min)';"
       "document.getElementById('sup').innerText=(bn?'সাপোর্ট নম্বর: ':'Support: ')+'" + cfg.supportPhone + "';}"
       "</script></body></html>";
  return h;
}

void handleRoot() {
  String ip = server.client().remoteIP().toString();
  ActiveSession* s = findSession(ip);
  if (s) {
    String rem = s->permanent ? "Unlimited (Whitelisted)" : String((s->expireAt - nowSec()) / 60) + " min remaining";
    String h = "<!doctype html><html><head><meta charset='utf-8'><meta name='viewport' content='width=device-width,initial-scale=1'>"
               "<title>Connected</title>" + baseCSS() + "</head><body><div class='wrap'><div class='card'>"
               "<div class='msg ok'><b>Connected!</b> You have active session access.</div>"
               "<p><b>IP:</b> " + s->ip + "<br><b>Code:</b> " + s->code + "<br><b>Time:</b> " + rem + "</p>"
               "<a class='btn btn-sec' href='/admin'>Admin Panel</a></div></div></body></html>";
    server.send(200, "text/html", h);
    return;
  }
  server.send(200, "text/html", renderPortal());
}

void handleTrial() {
  String ip = server.client().remoteIP().toString();
  String mac = getClientMAC(ip);
  if (std::find(trialUsedMACs.begin(), trialUsedMACs.end(), mac) != trialUsedMACs.end()) {
    server.send(200, "text/html", renderPortal("Free trial already used on this device."));
    return;
  }
  trialUsedMACs.push_back(mac);
  sessions.push_back({ip, mac, "FREE-TRIAL", nowSec() + (unsigned long)cfg.freeTrialMin * 60UL, false});
  sendTelegram("Free Trial: " + ip + " (" + mac + ") for " + String(cfg.freeTrialMin) + "m");
  server.sendHeader("Location", "/");
  server.send(302, "text/plain", "");
}

void handleRedeem() {
  String code = server.arg("code");
  code.trim();
  code.toUpperCase();
  for (auto& v : vouchers) {
    String vc = v.code;
    vc.toUpperCase();
    if (vc == code && !v.used) {
      v.used = true;
      cfg.totalRevenue += v.price;
      saveVouchers();
      saveConfig();
      String ip = server.client().remoteIP().toString();
      String mac = getClientMAC(ip);
      sessions.push_back({ip, mac, v.code, nowSec() + v.durationSec, false});
      sendTelegram("Voucher Used: " + v.code + "\nUser: " + ip + "\nPrice: " + String(v.price) + "\nTotal Rev: " + String(cfg.totalRevenue));
      server.sendHeader("Location", "/");
      server.send(302, "text/plain", "");
      return;
    }
  }
  server.send(200, "text/html", renderPortal("Invalid or already used voucher code."));
}

// ==================== ADMIN PANEL ====================
void handleAdmin() {
  if (cfg.adminPass == "") {
    String h = "<!doctype html><html><head><meta charset='utf-8'><meta name='viewport' content='width=device-width,initial-scale=1'>"
               "<title>Setup</title>" + baseCSS() + "</head><body><div class='wrap'><div class='card'>"
               "<h2>Initial Admin Setup</h2><p class='mut'>Set a password to secure your dashboard.</p>"
               "<form method='POST' action='/admin/setup'>"
               "<input type='password' name='p1' placeholder='New password (min 4 chars)' required>"
               "<input type='password' name='p2' placeholder='Confirm password' required>"
               "<button type='submit'>Save & Open Dashboard</button></form></div></div></body></html>";
    server.send(200, "text/html", h);
    return;
  }

  if (!isAuthed()) {
    String h = "<!doctype html><html><head><meta charset='utf-8'><meta name='viewport' content='width=device-width,initial-scale=1'>"
               "<title>Admin Login</title>" + baseCSS() + "</head><body><div class='wrap'><div class='card'>"
               "<h2>Admin Login</h2><form method='POST' action='/admin/login'>"
               "<input type='password' name='pass' placeholder='Admin password' required>"
               "<button type='submit'>Login</button></form>"
               "<div style='text-align:center;margin-top:8px'><a href='/' class='mut'>Back to Portal</a></div>"
               "</div></div></body></html>";
    server.send(200, "text/html", h);
    return;
  }

  cleanupExpiredSessions();
  int unusedCount = 0;
  for (auto& v : vouchers) if (!v.used) unusedCount++;

  String h = "<!doctype html><html><head><meta charset='utf-8'><meta name='viewport' content='width=device-width,initial-scale=1'>"
             "<title>Admin Dashboard</title>" + baseCSS() + "</head><body><div class='wrap-lg'>";
  h += "<div class='top'><h2>" + cfg.brandName + " — Admin</h2>"
       "<div><a class='btn btn-sm btn-sec' href='/'>Portal</a> "
       "<a class='btn btn-sm' href='/admin/print' target='_blank'>Print Vouchers</a> "
       "<a class='btn btn-sm btn-del' href='/admin/logout'>Logout</a></div></div><br>";

  // Stats
  h += "<div class='grid'>"
       "<div class='stat'><b>" + String(cfg.totalRevenue) + " Tk</b>Total Revenue</div>"
       "<div class='stat'><b>" + String(sessions.size()) + "</b>Active Users</div>"
       "<div class='stat'><b>" + String(unusedCount) + "</b>Available Vouchers</div>"
       "<div class='stat'><b>" + String(vouchers.size()) + "</b>Total Vouchers</div></div>";

  // Voucher Generator
  h += "<div class='card'><h3>Generate Vouchers (Single / Bulk)</h3>"
       "<form method='POST' action='/admin/voucher' class='grid'>"
       "<div><label class='mut'>Qty (1-50)</label><input name='qty' type='number' value='5' min='1' max='50' required></div>"
       "<div><label class='mut'>Duration (Min)</label><input name='mins' type='number' value='60' min='1' required></div>"
       "<div><label class='mut'>Price (Tk)</label><input name='price' type='number' value='10' min='0' required></div>"
       "<div><label class='mut'>Custom Code (optional)</label><input name='custom' placeholder='Leave blank for random'></div>"
       "<div style='align-self:end'><button type='submit'>Generate</button></div></form></div>";

  // Active Users & Whitelist
  h += "<div class='card'><h3>Active Users / Whitelist</h3>"
       "<form method='POST' action='/admin/wl' style='display:flex;gap:8px;margin-bottom:10px'>"
       "<input name='ip' placeholder='IP to whitelist (e.g. 192.168.4.2)' required style='margin:0'>"
       "<button type='submit' class='btn-sm'>Whitelist</button></form>"
       "<table><tr><th>IP</th><th>Code</th><th>Remaining</th><th>Action</th></tr>";
  for (auto& s : sessions) {
    String rem = s.permanent ? "Unlimited" : String((s.expireAt - nowSec()) / 60) + " min";
    h += "<tr><td>" + s.ip + "</td><td>" + s.code + "</td><td>" + rem +
         "</td><td><a class='btn btn-del' href='/admin/kick?ip=" + s.ip + "'>Kick</a></td></tr>";
  }
  h += "</table></div>";

  // Settings
  h += "<div class='card'><h3>Portal, Wi-Fi Bridge & Telegram Settings</h3>"
       "<form method='POST' action='/admin/settings'>"
       "<div class='grid'>"
       "<div><label class='mut'>Brand Name</label><input name='brand' value='" + cfg.brandName + "'></div>"
       "<div><label class='mut'>Support Phone</label><input name='phone' value='" + cfg.supportPhone + "'></div>"
       "<div><label class='mut'>Hotspot SSID</label><input name='ap' value='" + cfg.apSSID + "'></div>"
       "<div><label class='mut'>Trial Minutes</label><input name='trial' type='number' value='" + String(cfg.freeTrialMin) + "'></div>"
       "</div>"
       "<label class='mut'>Packages Text (shown on portal)</label><input name='pkgs' value='" + cfg.packagesText + "'>"
       "<div class='grid'>"
       "<div><label class='mut'>Upstream Router SSID</label><input name='sta' value='" + cfg.staSSID + "'></div>"
       "<div><label class='mut'>Upstream Password</label><input name='stapass' type='password' placeholder='Leave blank to keep'></div>"
       "<div><label class='mut'>Telegram Bot Token</label><input name='tgt' value='" + cfg.tgToken + "'></div>"
       "<div><label class='mut'>Telegram Chat ID</label><input name='tgc' value='" + cfg.tgChatId + "'></div>"
       "</div>"
       "<button type='submit'>Save All Settings</button></form>"
       "<p class='mut'>Upstream Wi-Fi Status: <b>" + String(WiFi.status() == WL_CONNECTED ? "Connected (" + WiFi.localIP().toString() + ")" : "Disconnected") + "</b></p>"
       "</div></div></body></html>";

  server.send(200, "text/html", h);
}

void handleAdminSetup() {
  String p1 = server.arg("p1"), p2 = server.arg("p2");
  if (p1.length() < 4 || p1 != p2) {
    server.send(200, "text/html", "Password mismatch or too short. <a href='/admin'>Back</a>");
    return;
  }
  cfg.adminPass = p1;
  saveConfig();
  server.sendHeader("Set-Cookie", SESSION_TOKEN + "; Path=/");
  server.sendHeader("Location", "/admin");
  server.send(302, "text/plain", "");
}

void handleAdminLogin() {
  if (server.arg("pass") == cfg.adminPass) {
    server.sendHeader("Set-Cookie", SESSION_TOKEN + "; Path=/");
    server.sendHeader("Location", "/admin");
    server.send(302, "text/plain", "");
    return;
  }
  server.send(200, "text/html", "Wrong password. <a href='/admin'>Back</a>");
}

void handleAdminLogout() {
  server.sendHeader("Set-Cookie", "esp8266_admin_ok=0; Path=/; Max-Age=0");
  server.sendHeader("Location", "/admin");
  server.send(302, "text/plain", "");
}

void handleVoucherCreate() {
  if (!isAuthed()) { server.send(403, "text/plain", "Forbidden"); return; }
  int qty = constrain(server.arg("qty").toInt(), 1, 50);
  unsigned long dur = (unsigned long)max(1, (int)server.arg("mins").toInt()) * 60UL;
  int price = max(0, (int)server.arg("price").toInt());
  String custom = server.arg("custom");
  custom.trim();
  custom.toUpperCase();

  if (custom.length() > 0) {
    vouchers.push_back({custom, dur, price, false});
  } else {
    for (int i = 0; i < qty; i++) {
      vouchers.push_back({makeRandomCode(6), dur, price, false});
    }
  }
  saveVouchers();
  server.sendHeader("Location", "/admin");
  server.send(302, "text/plain", "");
}

void handlePrintVouchers() {
  if (!isAuthed()) { server.send(403, "text/plain", "Forbidden"); return; }
  String h = "<!doctype html><html><head><meta charset='utf-8'><title>Print Vouchers</title>"
             "<style>body{font-family:sans-serif}.grid{display:grid;grid-template-columns:repeat(3,1fr);gap:10px}"
             ".v{border:1px dashed #333;padding:12px;text-align:center;border-radius:6px}.code{font-size:20px;font-weight:bold;letter-spacing:2px}</style>"
             "</head><body><button onclick='window.print()' style='margin-bottom:12px'>Print Sheet</button><div class='grid'>";
  for (auto& v : vouchers) {
    if (!v.used) {
      h += "<div class='v'><div><b>" + cfg.brandName + "</b></div>"
           "<div class='code'>" + v.code + "</div>"
           "<div>" + String(v.durationSec / 60) + " min | " + String(v.price) + " Tk</div></div>";
    }
  }
  h += "</div></body></html>";
  server.send(200, "text/html", h);
}

void handleAddWL() {
  if (!isAuthed()) { server.send(403, "text/plain", "Forbidden"); return; }
  String ip = server.arg("ip");
  ip.trim();
  if (ip.length() >= 7) {
    sessions.push_back({ip, "ADMIN-WL", "WHITELIST", 0, true});
  }
  server.sendHeader("Location", "/admin");
  server.send(302, "text/plain", "");
}

void handleKick() {
  if (!isAuthed()) { server.send(403, "text/plain", "Forbidden"); return; }
  String ip = server.arg("ip");
  sessions.erase(std::remove_if(sessions.begin(), sessions.end(),
    [ip](const ActiveSession& s) { return s.ip == ip; }), sessions.end());
  server.sendHeader("Location", "/admin");
  server.send(302, "text/plain", "");
}

void handleSettings() {
  if (!isAuthed()) { server.send(403, "text/plain", "Forbidden"); return; }
  cfg.brandName    = server.arg("brand");
  cfg.supportPhone = server.arg("phone");
  cfg.packagesText = server.arg("pkgs");
  cfg.apSSID       = server.arg("ap");
  cfg.freeTrialMin = max(1, (int)server.arg("trial").toInt());
  cfg.staSSID      = server.arg("sta");
  if (server.arg("stapass").length() > 0) cfg.staPass = server.arg("stapass");
  cfg.tgToken      = server.arg("tgt");
  cfg.tgChatId     = server.arg("tgc");
  saveConfig();

  if (cfg.staSSID.length() > 0) {
    WiFi.begin(cfg.staSSID.c_str(), cfg.staPass.c_str());
  }
  server.sendHeader("Location", "/admin");
  server.send(302, "text/plain", "");
}

// ==================== SETUP & LOOP ====================
void setup() {
  Serial.begin(115200);
  randomSeed(micros());
  LittleFS.begin();
  loadConfig();
  loadVouchers();

  WiFi.mode(WIFI_AP_STA);
  IPAddress apIP(192, 168, 4, 1);
  WiFi.softAPConfig(apIP, apIP, IPAddress(255, 255, 255, 0));
  if (cfg.apPass.length() >= 8) WiFi.softAP(cfg.apSSID.c_str(), cfg.apPass.c_str());
  else WiFi.softAP(cfg.apSSID.c_str());

  if (cfg.staSSID.length() > 0) {
    WiFi.begin(cfg.staSSID.c_str(), cfg.staPass.c_str());
  }

  dnsServer.start(DNS_PORT, "*", apIP);

  const char* headerKeys[] = {"Cookie"};
  server.collectHeaders(headerKeys, 1);

  server.on("/", handleRoot);
  server.on("/trial", HTTP_POST, handleTrial);
  server.on("/redeem", HTTP_POST, handleRedeem);
  server.on("/admin", handleAdmin);
  server.on("/admin/setup", HTTP_POST, handleAdminSetup);
  server.on("/admin/login", HTTP_POST, handleAdminLogin);
  server.on("/admin/logout", handleAdminLogout);
  server.on("/admin/voucher", HTTP_POST, handleVoucherCreate);
  server.on("/admin/print", handlePrintVouchers);
  server.on("/admin/wl", HTTP_POST, handleAddWL);
  server.on("/admin/kick", handleKick);
  server.on("/admin/settings", HTTP_POST, handleSettings);
  server.onNotFound(handleRoot);
  server.begin();
  Serial.println("ESP8266 Hotspot Pro Ready! IP: 192.168.4.1");
}

void loop() {
  dnsServer.processNextRequest();
  server.handleClient();
}
