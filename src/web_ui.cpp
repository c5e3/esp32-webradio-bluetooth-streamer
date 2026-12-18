#include "web_ui.h"

#include <WiFi.h>
#include <functional>

#include "app.h"
#include "settings.h"
#include "web_page.h"

namespace {

WebServer* srv         = nullptr;
bool       authEnabled = true;

constexpr const char* PANEL_USER = "admin";

bool authorized() {
    if (!authEnabled || settings.panelPass.isEmpty() ||
        srv->authenticate(PANEL_USER, settings.panelPass.c_str())) {
        return true;
    }
    srv->requestAuthentication(BASIC_AUTH, "Webradio");
    return false;
}

void sendJson(int code, const JsonDocument& doc) {
    String out;
    const size_t len = serializeJson(doc, out);
    srv->sendHeader("Cache-Control", "no-store");
    // Low RAM (e.g. while a speaker connects) can drop JSON members or leave
    // the String empty: report it instead of a "successful" broken reply.
    if (doc.overflowed() || len == 0 || out.length() != len) {
        srv->send(503, "application/json", "{\"error\":\"Radio is busy (low memory) - try again\"}");
        return;
    }
    srv->send(code, "application/json", out);
}

void sendOk() {
    srv->send(200, "application/json", "{\"ok\":true}");
}

void sendError(int code, const String& msg) {
    JsonDocument doc;
    doc["error"] = msg;
    sendJson(code, doc);
}

// Parses the request body; sends a 400 and returns false on failure.
bool readBody(JsonDocument& doc) {
    const DeserializationError e = deserializeJson(doc, srv->arg("plain"));
    if (e) {
        sendError(400, String("Bad JSON: ") + e.c_str());
        return false;
    }
    return true;
}

// Registers a password-protected route.
void route(const char* uri, HTTPMethod method, std::function<void()> fn) {
    srv->on(uri, method, [fn] {
        if (authorized()) fn();
    });
}

// Runs an app action that may fail with a message.
void act(const std::function<bool(String&)>& fn) {
    String err;
    if (fn(err)) sendOk();
    else         sendError(409, err);
}

// -----------------------------------------------------------------------------

void handleScan() {
    if (srv->hasArg("start")) {
        WiFi.scanDelete();
        WiFi.scanNetworks(true);
    }
    JsonDocument doc;
    const int n = WiFi.scanComplete();
    if (n == WIFI_SCAN_RUNNING) {
        doc["running"] = true;
    } else if (n == WIFI_SCAN_FAILED) {
        doc["running"] = false;
        doc["networks"].to<JsonArray>();
    } else {
        doc["running"] = false;
        JsonArray arr = doc["networks"].to<JsonArray>();
        for (int i = 0; i < n; ++i) {
            const String ssid = WiFi.SSID(i);
            if (ssid.isEmpty()) continue;
            bool dup = false;                      // mesh / several APs
            for (int j = 0; j < i && !dup; ++j) dup = (WiFi.SSID(j) == ssid);
            if (dup) continue;
            JsonObject o = arr.add<JsonObject>();
            o["ssid"] = ssid;
            o["rssi"] = WiFi.RSSI(i);
            o["open"] = WiFi.encryptionType(i) == WIFI_AUTH_OPEN;
        }
    }
    sendJson(200, doc);
}

void handleSaveWifi() {
    JsonDocument doc;
    if (!readBody(doc)) return;
    String ssid = doc["ssid"] | "";
    String host = doc["hostname"] | settings.hostname.c_str();
    ssid.trim();
    host.trim();
    host.toLowerCase();
    if (ssid.isEmpty() || ssid.length() > 32) return sendError(400, "Network name must be 1–32 characters");
    if (host.isEmpty() || host.length() > 32) return sendError(400, "Hostname must be 1–32 characters");
    for (const char c : host) {
        if (!isalnum(c) && c != '-') return sendError(400, "Hostname: only letters, digits and '-'");
    }
    // Password: missing = keep the saved one (only for the same network).
    String pass = settings.wifiPass;
    if (doc["pass"].is<const char*>()) {
        pass = doc["pass"].as<const char*>();
    } else if (ssid != settings.wifiSsid) {
        pass = "";
    }
    if (!pass.isEmpty() && (pass.length() < 8 || pass.length() > 64)) {
        return sendError(400, "Password must be empty (open network) or 8–64 characters");
    }
    settings.wifiSsid = ssid;
    settings.wifiPass = pass;
    settings.hostname = host;
    settingsSaveWifi();
    Serial.printf("[WEB] WiFi set to \"%s\" — restarting.\n", ssid.c_str());
    sendOk();
    appScheduleRestart(1500);
}

void handleSaveBluetooth() {
    JsonDocument doc;
    if (!readBody(doc)) return;
    String name = doc["localName"] | settings.btLocalName.c_str();
    name.trim();
    const long rssi = doc["minRssi"] | long(settings.btMinRssi);
    if (name.isEmpty() || name.length() > 32) return sendError(400, "Device name must be 1–32 characters");
    if (rssi < -100 || rssi > -30) return sendError(400, "Minimum signal must be between -100 and -30 dBm");
    settings.btLocalName = name;
    settings.btMinRssi   = int8_t(rssi);
    settings.btAutoPair  = doc["autoPair"] | settings.btAutoPair;
    settingsSaveBluetooth();
    appBtSettingsChanged();
    sendOk();
}

void handleSaveBtBlocked() {
    JsonDocument doc;
    if (!readBody(doc)) return;
    std::vector<String> list;
    String err;
    if (!btBlockedFromJson(doc["blocked"].as<JsonArrayConst>(), list, err)) return sendError(400, err);
    settingsSetBtBlocked(std::move(list));
    appBtBlockedChanged();
    sendOk();
}

void handleSaveStations() {
    JsonDocument doc;
    if (!readBody(doc)) return;
    std::vector<Station> list;
    String err;
    if (!stationsFromJson(doc["list"].as<JsonArrayConst>(), list, err)) return sendError(400, err);
    const long start = doc["startStation"] | 0L;
    if (start < 0 || size_t(start) >= list.size()) return sendError(400, "Start station out of range");
    settings.stations     = std::move(list);
    settings.resumeLast   = doc["resumeLast"] | true;
    settings.startStation = uint8_t(start);
    if (!settingsSaveStations()) return sendError(500, "Saving to flash failed");
    appStationsChanged();
    sendOk();
}

void handleSaveIndicator() {
    JsonDocument doc;
    if (!readBody(doc)) return;
    IndicatorSettings ind;
    String err;
    if (!indicatorFromJson(doc.as<JsonObjectConst>(), ind, err)) return sendError(400, err);
    settings.indicator = ind;
    settingsSaveIndicator();
    sendOk();
}

void handleTestIndicator() {
    JsonDocument doc;
    if (!readBody(doc)) return;
    IndicatorSettings ind;
    String err;
    if (!indicatorFromJson(doc.as<JsonObjectConst>(), ind, err)) return sendError(400, err);
    act([&](String& e) { return appTestIndicator(ind, e); });
}

void handleSaveSystem() {
    JsonDocument doc;
    if (!readBody(doc)) return;
    const String pass = doc["panelPass"] | "";
    if (pass.length() > 64) return sendError(400, "Password too long");
    settings.panelPass = pass;
    settingsSavePanelPass();
    sendOk();
}

void handleNotFound() {
    if (appIsSetupMode()) {
        // Captive portal: OS connectivity checks land here -> show the panel.
        srv->sendHeader("Location", "http://" + WiFi.softAPIP().toString() + "/", true);
        srv->send(302, "text/plain", "");
        return;
    }
    srv->send(404, "text/plain", "Not found");
}

}  // namespace

void webUiBegin(WebServer& server, bool requireAuth) {
    srv = &server;
    authEnabled = requireAuth;

    route("/", HTTP_GET, [] {
        srv->sendHeader("Cache-Control", "no-store");
        srv->send_P(200, "text/html", WEB_PAGE, strlen_P(WEB_PAGE));
    });

    route("/api/status", HTTP_GET, [] {
        JsonDocument doc;
        appStatus(doc.to<JsonObject>());
        sendJson(200, doc);
    });
    route("/api/config", HTTP_GET, [] {
        JsonDocument doc;
        configToJson(doc.to<JsonObject>());
        sendJson(200, doc);
    });

    route("/api/play", HTTP_POST, [] {
        JsonDocument doc;
        if (!readBody(doc)) return;
        if (doc["delta"].is<int>()) act([&](String& e) { return appStepStation(doc["delta"], e); });
        else                        act([&](String& e) { return appPlayStation(doc["index"] | -1, e); });
    });
    route("/api/volume", HTTP_POST, [] {
        JsonDocument doc;
        if (!readBody(doc)) return;
        act([&](String& e) { return appSetVolume(doc["volume"] | -1, e); });
    });
    route("/api/mute", HTTP_POST, [] {
        JsonDocument doc;
        if (!readBody(doc)) return;
        act([&](String& e) { return appSetMuted(doc["muted"] | false, e); });
    });

    route("/api/stations",      HTTP_POST, handleSaveStations);
    route("/api/indicator",     HTTP_POST, handleSaveIndicator);
    route("/api/indicator/test", HTTP_POST, handleTestIndicator);
    route("/api/bt",            HTTP_POST, handleSaveBluetooth);
    route("/api/bt/blocked",    HTTP_POST, handleSaveBtBlocked);
    route("/api/bt/forget",     HTTP_POST, [] { act(appBtForget); });
    route("/api/bt/pair",       HTTP_POST, [] { act(appBtPair); });
    route("/api/bt/pair/with",  HTTP_POST, [] {
        JsonDocument doc;
        if (!readBody(doc)) return;
        const String addr = doc["address"] | "";
        act([&](String& e) { return appBtPairWith(addr, e); });
    });
    route("/api/bt/pair/cancel", HTTP_POST, [] { act(appBtPairCancel); });
    route("/api/bt/use",        HTTP_POST, [] {
        JsonDocument doc;
        if (!readBody(doc)) return;
        const String addr = doc["address"] | "";
        act([&](String& e) { return appBtUse(addr, e); });
    });
    route("/api/bt/delete",     HTTP_POST, [] {
        JsonDocument doc;
        if (!readBody(doc)) return;
        const String addr = doc["address"] | "";
        act([&](String& e) { return appBtDelete(addr, e); });
    });
    route("/api/bt/volmode",    HTTP_POST, [] {
        JsonDocument doc;
        if (!readBody(doc)) return;
        const String addr = doc["address"] | "";
        const String mode = doc["mode"] | "";
        act([&](String& e) { return appBtVolumeMode(addr, mode, e); });
    });
    route("/api/wifi",          HTTP_POST, handleSaveWifi);
    route("/api/wifi/scan",     HTTP_GET,  handleScan);
    route("/api/system",        HTTP_POST, handleSaveSystem);
    route("/api/restart",       HTTP_POST, [] { sendOk(); appScheduleRestart(1000); });
    route("/api/factory-reset", HTTP_POST, [] { sendOk(); appFactoryReset(); });

    server.onNotFound(handleNotFound);
    server.begin();
}
