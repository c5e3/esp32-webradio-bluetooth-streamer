#include "settings.h"

#include <LittleFS.h>
#include <Preferences.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>


Settings settings;

namespace {

Preferences prefs;
bool prefsReady = false;
bool fsReady    = false;
SemaphoreHandle_t blockedLock = xSemaphoreCreateMutex();   // settings.btBlocked
SemaphoreHandle_t savedLock   = xSemaphoreCreateMutex();   // settings.btSaved

constexpr const char* STATIONS_FILE = "/stations.json";

const Station DEFAULT_STATIONS[] = {
    {"Technobase FM",       "http://listener1.mp3.tb-group.fm/tb.mp3"},
    {"Hardbase FM",         "http://listener1.mp3.tb-group.fm/hb.mp3"},
    {"Rautemusik Club",          "http://rautemusik.stream38.radiohost.de/club"},
    {"Rautemusik HappyHardcore", "http://rautemusik.stream38.radiohost.de/happyhardcore"},
};

const char* const MODE_NAMES[] = {"off", "beeps", "longshort", "morse", "chime", "scale", "voice", "name"};
const char* const WAVE_NAMES[] = {"sine", "triangle", "square"};
static_assert(sizeof(MODE_NAMES) / sizeof(*MODE_NAMES) == size_t(IndicatorMode::Count), "");
static_assert(sizeof(WAVE_NAMES) / sizeof(*WAVE_NAMES) == size_t(Waveform::Count), "");

template <size_t N>
int lookupName(const char* const (&names)[N], const char* value) {
    if (value == nullptr) return -1;
    for (size_t i = 0; i < N; ++i) {
        if (strcmp(names[i], value) == 0) return int(i);
    }
    return -1;
}

std::vector<String> splitLines(const String& s) {
    std::vector<String> out;
    int start = 0;
    while (start < int(s.length())) {
        int end = s.indexOf('\n', start);
        if (end < 0) end = s.length();
        String line = s.substring(start, end);
        line.trim();
        if (!line.isEmpty()) out.push_back(line);
        start = end + 1;
    }
    return out;
}

void loadDefaultStations() {
    settings.stations.assign(std::begin(DEFAULT_STATIONS), std::end(DEFAULT_STATIONS));
}

void loadStations() {
    if (!fsReady || !LittleFS.exists(STATIONS_FILE)) {
        loadDefaultStations();
        return;
    }
    File f = LittleFS.open(STATIONS_FILE, "r");
    JsonDocument doc;
    const DeserializationError e = deserializeJson(doc, f);
    f.close();
    String err;
    std::vector<Station> list;
    if (e || !stationsFromJson(doc["stations"].as<JsonArrayConst>(), list, err)) {
        Serial.printf("[CFG] %s unreadable (%s) — using defaults.\n", STATIONS_FILE,
                      e ? e.c_str() : err.c_str());
        loadDefaultStations();
        return;
    }
    settings.stations = std::move(list);
    settings.resumeLast   = doc["resumeLast"] | true;
    settings.startStation = doc["startStation"] | 0;
}

// NVS form of the saved speakers: one "aa:bb:cc:dd:ee:ff name" per line, or
// "aa:bb:cc:dd:ee:ff/m name" with a volume mode other than Auto.
void loadBtSaved(const String& stored) {
    std::vector<SavedSpeaker> list;
    for (const String& line : splitLines(stored)) {
        SavedSpeaker x;
        if (list.size() >= MAX_BT_SAVED || !parseBtAddress(line.substring(0, 17), x.bda)) continue;
        size_t at = 18;                 // "aa:..:ff/m name": volume mode digit
        if (line.length() > 18 && line[17] == '/') {
            const int m = line[18] - '0';
            if (m >= 0 && m < int(BtVolumeMode::Count)) x.volMode = BtVolumeMode(m);
            at = 20;
        }
        x.name = line.length() > at ? line.substring(at) : String();
        list.push_back(std::move(x));
    }
    settings.btSaved = std::move(list);
}

void saveBtSaved() {                    // caller holds savedLock
    String joined;
    for (const SavedSpeaker& x : settings.btSaved) {
        joined += btAddressString(x.bda);
        if (x.volMode != BtVolumeMode::Auto) joined += "/" + String(int(x.volMode));
        joined += " " + x.name + "\n";
    }
    if (prefsReady) prefs.putString("bt_saved", joined);
}

}  // namespace

bool parseBtAddress(const String& s, uint8_t out[6]) {
    if (s.length() != 17) return false;
    for (int i = 0; i < 6; ++i) {
        if (i < 5 && s[i * 3 + 2] != ':') return false;
        if (!isxdigit(static_cast<unsigned char>(s[i * 3])) ||
            !isxdigit(static_cast<unsigned char>(s[i * 3 + 1]))) return false;
        out[i] = uint8_t(strtoul(s.substring(i * 3, i * 3 + 2).c_str(), nullptr, 16));
    }
    return true;
}

String btAddressString(const uint8_t* bda) {
    char buf[18];
    snprintf(buf, sizeof(buf), "%02x:%02x:%02x:%02x:%02x:%02x",
             bda[0], bda[1], bda[2], bda[3], bda[4], bda[5]);
    return String(buf);
}

const char* indicatorModeName(IndicatorMode mode) {
    return MODE_NAMES[size_t(mode) < size_t(IndicatorMode::Count) ? size_t(mode) : 0];
}

bool settingsBegin() {
    prefsReady = prefs.begin("webradio", false);
    if (!prefsReady) {
        Serial.println("[CFG] NVS unavailable — using defaults, nothing will be saved.");
    }
    // Formats the partition on first use.
    fsReady = LittleFS.begin(true);
    if (!fsReady) {
        Serial.println("[CFG] LittleFS unavailable — station list cannot be saved.");
    }

    Settings& s = settings;
    if (prefsReady) {
        s.wifiSsid    = prefs.getString("wifi_ssid", "");
        s.wifiPass    = prefs.getString("wifi_pass", "");
        s.hostname    = prefs.getString("host", s.hostname);
        s.btLocalName = prefs.getString("bt_name", s.btLocalName);
        s.btAutoPair  = prefs.getBool("bt_auto", s.btAutoPair);
        s.btMinRssi   = prefs.getChar("bt_rssi", s.btMinRssi);
        s.speakerName = prefs.getString("spk_name", "");
        s.btBlocked   = splitLines(prefs.getString("bt_block", ""));
        loadBtSaved(prefs.getString("bt_saved", ""));
        s.panelPass   = prefs.getString("panel_pass", "");

        const uint8_t vol = prefs.getUChar("bt_vol", DEFAULT_VOLUME);
        s.volume      = vol <= 0x7F ? vol : DEFAULT_VOLUME;
        s.lastStation = prefs.getUChar("stream_idx", 0);

        IndicatorSettings& ind = s.indicator;
        const uint8_t mode = prefs.getUChar("ind_mode", uint8_t(ind.mode));
        const uint8_t wave = prefs.getUChar("ind_wave", uint8_t(ind.wave));
        if (mode < uint8_t(IndicatorMode::Count)) ind.mode = IndicatorMode(mode);
        if (wave < uint8_t(Waveform::Count))      ind.wave = Waveform(wave);
        ind.freqHz    = prefs.getUShort("ind_freq", ind.freqHz);
        ind.toneMs    = prefs.getUShort("ind_tone", ind.toneMs);
        ind.gapMs     = prefs.getUShort("ind_gap", ind.gapMs);
        ind.pauseMs   = prefs.getUShort("ind_pause", ind.pauseMs);
        ind.levelPct  = prefs.getUChar("ind_level", ind.levelPct);
        ind.onConnect = prefs.getBool("ind_conn", ind.onConnect);
        ind.sayPrefix = prefs.getBool("ind_vpre", ind.sayPrefix);
        ind.nameLang  = prefs.getString("ind_nlang", ind.nameLang);
    }
    loadStations();

    if (s.lastStation >= s.stations.size())  s.lastStation = 0;
    if (s.startStation >= s.stations.size()) s.startStation = 0;
    Serial.printf("[CFG] %u stations, volume %u, announcement \"%s\"\n",
                  unsigned(s.stations.size()), s.volume, indicatorModeName(s.indicator.mode));
    return prefsReady;
}

void settingsSaveWifi() {
    if (!prefsReady) return;
    prefs.putString("wifi_ssid", settings.wifiSsid);
    prefs.putString("wifi_pass", settings.wifiPass);
    prefs.putString("host", settings.hostname);
}

void settingsSaveBluetooth() {
    if (!prefsReady) return;
    prefs.putString("bt_name", settings.btLocalName);
    prefs.putBool("bt_auto", settings.btAutoPair);
    prefs.putChar("bt_rssi", settings.btMinRssi);
}

void settingsSaveSpeakerName() {
    if (!prefsReady) return;
    prefs.putString("spk_name", settings.speakerName);
}

void settingsSetBtBlocked(std::vector<String> list) {
    xSemaphoreTake(blockedLock, portMAX_DELAY);
    settings.btBlocked = std::move(list);
    String joined;
    for (const String& e : settings.btBlocked) joined += e + "\n";
    xSemaphoreGive(blockedLock);
    if (prefsReady) prefs.putString("bt_block", joined);
}

bool btIsBlocked(const char* name, const uint8_t* bda) {
    bool blocked = false;
    xSemaphoreTake(blockedLock, portMAX_DELAY);
    for (const String& e : settings.btBlocked) {
        uint8_t addr[6];
        if (parseBtAddress(e, addr)) {
            blocked = bda != nullptr && memcmp(addr, bda, 6) == 0;
        } else {
            blocked = name != nullptr && name[0] && e.equalsIgnoreCase(name);
        }
        if (blocked) break;
    }
    xSemaphoreGive(blockedLock);
    return blocked;
}

std::vector<SavedSpeaker> btSavedList() {
    xSemaphoreTake(savedLock, portMAX_DELAY);
    std::vector<SavedSpeaker> copy = settings.btSaved;
    xSemaphoreGive(savedLock);
    return copy;
}

bool btIsSaved(const uint8_t* bda) {
    bool found = false;
    xSemaphoreTake(savedLock, portMAX_DELAY);
    for (const SavedSpeaker& x : settings.btSaved) found = found || memcmp(x.bda, bda, 6) == 0;
    xSemaphoreGive(savedLock);
    return found;
}

String btSavedName(const uint8_t* bda) {
    String name;
    xSemaphoreTake(savedLock, portMAX_DELAY);
    for (const SavedSpeaker& x : settings.btSaved) {
        if (memcmp(x.bda, bda, 6) == 0) { name = x.name; break; }
    }
    xSemaphoreGive(savedLock);
    return name;
}

bool settingsBtSavedTouch(const uint8_t* bda, const String& name, uint8_t dropped[6]) {
    SavedSpeaker x;
    memcpy(x.bda, bda, 6);
    x.name = name.substring(0, MAX_BT_BLOCK_LEN);
    x.name.replace("\n", " ");
    bool didDrop = false;
    xSemaphoreTake(savedLock, portMAX_DELAY);
    auto& list = settings.btSaved;
    for (auto it = list.begin(); it != list.end(); ++it) {
        if (memcmp(it->bda, bda, 6) == 0) {
            if (x.name.isEmpty()) x.name = it->name;
            x.volMode = it->volMode;
            list.erase(it);
            break;
        }
    }
    list.insert(list.begin(), std::move(x));
    if (list.size() > MAX_BT_SAVED) {
        memcpy(dropped, list.back().bda, 6);
        list.pop_back();
        didDrop = true;
    }
    saveBtSaved();
    xSemaphoreGive(savedLock);
    return didDrop;
}

BtVolumeMode btSavedVolumeMode(const uint8_t* bda) {
    BtVolumeMode mode = BtVolumeMode::Auto;
    xSemaphoreTake(savedLock, portMAX_DELAY);
    for (const SavedSpeaker& x : settings.btSaved) {
        if (memcmp(x.bda, bda, 6) == 0) { mode = x.volMode; break; }
    }
    xSemaphoreGive(savedLock);
    return mode;
}

bool settingsBtSavedSetVolumeMode(const uint8_t* bda, BtVolumeMode mode) {
    bool found = false;
    xSemaphoreTake(savedLock, portMAX_DELAY);
    for (SavedSpeaker& x : settings.btSaved) {
        if (memcmp(x.bda, bda, 6) == 0) { x.volMode = mode; found = true; break; }
    }
    if (found) saveBtSaved();
    xSemaphoreGive(savedLock);
    return found;
}

const char* btVolumeModeName(BtVolumeMode mode) {
    switch (mode) {
        case BtVolumeMode::Speaker:  return "speaker";
        case BtVolumeMode::Software: return "software";
        default:                     return "auto";
    }
}

bool parseBtVolumeMode(const String& s, BtVolumeMode& out) {
    for (int m = 0; m < int(BtVolumeMode::Count); ++m) {
        if (s == btVolumeModeName(BtVolumeMode(m))) { out = BtVolumeMode(m); return true; }
    }
    return false;
}

bool settingsBtSavedRemove(const uint8_t* bda) {
    bool removed = false;
    xSemaphoreTake(savedLock, portMAX_DELAY);
    auto& list = settings.btSaved;
    for (auto it = list.begin(); it != list.end(); ++it) {
        if (memcmp(it->bda, bda, 6) == 0) {
            list.erase(it);
            removed = true;
            break;
        }
    }
    if (removed) saveBtSaved();
    xSemaphoreGive(savedLock);
    return removed;
}

bool settingsSaveStations() {
    if (!fsReady) return false;
    JsonDocument doc;
    JsonArray arr = doc["stations"].to<JsonArray>();
    for (const Station& st : settings.stations) {
        JsonObject o = arr.add<JsonObject>();
        o["label"] = st.label;
        o["url"]   = st.url;
    }
    doc["resumeLast"]   = settings.resumeLast;
    doc["startStation"] = settings.startStation;

    // Write to a temp file first so a power cut never leaves a broken list.
    const char* tmp = "/stations.tmp";
    File f = LittleFS.open(tmp, "w");
    if (!f) return false;
    const bool ok = serializeJson(doc, f) > 0;
    f.close();
    if (!ok) return false;
    LittleFS.remove(STATIONS_FILE);
    return LittleFS.rename(tmp, STATIONS_FILE);
}

void settingsSaveIndicator() {
    if (!prefsReady) return;
    const IndicatorSettings& ind = settings.indicator;
    prefs.putUChar("ind_mode", uint8_t(ind.mode));
    prefs.putUChar("ind_wave", uint8_t(ind.wave));
    prefs.putUShort("ind_freq", ind.freqHz);
    prefs.putUShort("ind_tone", ind.toneMs);
    prefs.putUShort("ind_gap", ind.gapMs);
    prefs.putUShort("ind_pause", ind.pauseMs);
    prefs.putUChar("ind_level", ind.levelPct);
    prefs.putBool("ind_conn", ind.onConnect);
    prefs.putBool("ind_vpre", ind.sayPrefix);
    prefs.putString("ind_nlang", ind.nameLang);
}

void settingsSavePanelPass() {
    if (!prefsReady) return;
    prefs.putString("panel_pass", settings.panelPass);
}

void settingsSaveVolume(uint8_t volume) {
    if (!prefsReady || volume > 0x7F || volume == settings.volume) return;
    settings.volume = volume;
    prefs.putUChar("bt_vol", volume);
}

void settingsSaveLastStation(uint8_t index) {
    if (!prefsReady || index == settings.lastStation) return;
    settings.lastStation = index;
    prefs.putUChar("stream_idx", index);
}

void settingsFactoryReset() {
    if (prefsReady) prefs.clear();
    if (fsReady)    LittleFS.remove(STATIONS_FILE);
}

// -----------------------------------------------------------------------------
//  JSON
// -----------------------------------------------------------------------------
void indicatorToJson(const IndicatorSettings& in, JsonObject out) {
    out["mode"]      = MODE_NAMES[size_t(in.mode)];
    out["wave"]      = WAVE_NAMES[size_t(in.wave)];
    out["freq"]      = in.freqHz;
    out["tone"]      = in.toneMs;
    out["gap"]       = in.gapMs;
    out["pause"]     = in.pauseMs;
    out["level"]     = in.levelPct;
    out["onConnect"] = in.onConnect;
    out["sayPrefix"] = in.sayPrefix;
    out["nameLang"]  = in.nameLang;
}

// Language tag for the online TTS: letters, digits and '-', e.g. "de" or "en-GB".
static bool validLangTag(const String& s) {
    if (s.isEmpty() || s.length() > 10) return false;
    for (char c : s) {
        if (!isalnum(static_cast<unsigned char>(c)) && c != '-') return false;
    }
    return true;
}

bool indicatorFromJson(JsonObjectConst in, IndicatorSettings& out, String& err) {
    const int mode = lookupName(MODE_NAMES, in["mode"].as<const char*>());
    const int wave = lookupName(WAVE_NAMES, in["wave"].as<const char*>());
    const long freq  = in["freq"]  | -1L;
    const long tone  = in["tone"]  | -1L;
    const long gap   = in["gap"]   | -1L;
    const long pause = in["pause"] | -1L;
    const long level = in["level"] | -1L;
    if (mode < 0)                      { err = "Unknown announcement mode"; return false; }
    if (wave < 0)                      { err = "Unknown waveform"; return false; }
    if (freq < 100 || freq > 4000)     { err = "Tone frequency must be 100–4000 Hz"; return false; }
    if (tone < 10 || tone > 2000)      { err = "Tone length must be 10–2000 ms"; return false; }
    if (gap < 0 || gap > 2000)         { err = "Gap must be 0–2000 ms"; return false; }
    if (pause < 0 || pause > 5000)     { err = "Pause must be 0–5000 ms"; return false; }
    if (level < 1 || level > 100)      { err = "Level must be 1–100 %"; return false; }
    String nameLang = in["nameLang"] | "en";   // optional: older clients don't send it
    nameLang.trim();
    if (!validLangTag(nameLang))       { err = "Name language must be a code like en, de or en-GB"; return false; }
    out.mode      = IndicatorMode(mode);
    out.wave      = Waveform(wave);
    out.freqHz    = uint16_t(freq);
    out.toneMs    = uint16_t(tone);
    out.gapMs     = uint16_t(gap);
    out.pauseMs   = uint16_t(pause);
    out.levelPct  = uint8_t(level);
    out.onConnect = in["onConnect"] | true;
    out.sayPrefix = in["sayPrefix"] | true;
    out.nameLang  = nameLang;
    return true;
}

bool stationsFromJson(JsonArrayConst in, std::vector<Station>& out, String& err) {
    if (in.isNull() || in.size() == 0) { err = "At least one station is required"; return false; }
    if (in.size() > MAX_STATIONS) { err = "At most " + String(MAX_STATIONS) + " stations"; return false; }
    std::vector<Station> list;
    list.reserve(in.size());
    for (JsonObjectConst o : in) {
        Station st{o["label"] | "", o["url"] | ""};
        st.label.trim();
        st.url.trim();
        const String n = "Station " + String(list.size() + 1) + ": ";
        if (st.url.isEmpty()) { err = n + "URL is empty"; return false; }
        if (!st.url.startsWith("http://") && !st.url.startsWith("https://")) {
            err = n + "URL must start with http:// or https://"; return false;
        }
        if (st.url.length() > MAX_URL_LEN)     { err = n + "URL too long"; return false; }
        if (st.label.length() > MAX_LABEL_LEN) { err = n + "name too long"; return false; }
        if (st.label.isEmpty()) st.label = "Station " + String(list.size() + 1);
        list.push_back(std::move(st));
    }
    out = std::move(list);
    return true;
}

bool btBlockedFromJson(JsonArrayConst in, std::vector<String>& out, String& err) {
    if (in.size() > MAX_BT_BLOCKED) { err = "At most " + String(MAX_BT_BLOCKED) + " blocked speakers"; return false; }
    std::vector<String> list;
    for (JsonVariantConst v : in) {
        String e = v | "";
        e.trim();
        if (e.isEmpty()) continue;
        if (e.length() > MAX_BT_BLOCK_LEN) { err = "Blocked entry too long: " + e; return false; }
        uint8_t addr[6];
        if (parseBtAddress(e, addr)) e.toLowerCase();       // same form as the panel shows
        bool dup = false;
        for (const String& x : list) dup = dup || x.equalsIgnoreCase(e);
        if (!dup) list.push_back(e);
    }
    out = std::move(list);
    return true;
}

void configToJson(JsonObject out) {
    const Settings& s = settings;
    JsonObject wifi = out["wifi"].to<JsonObject>();
    wifi["ssid"]     = s.wifiSsid;
    wifi["hasPass"]  = !s.wifiPass.isEmpty();
    wifi["hostname"] = s.hostname;

    JsonObject bt = out["bt"].to<JsonObject>();
    bt["localName"] = s.btLocalName;
    bt["autoPair"]  = s.btAutoPair;
    bt["minRssi"]   = s.btMinRssi;
    JsonArray blocked = bt["blocked"].to<JsonArray>();
    xSemaphoreTake(blockedLock, portMAX_DELAY);
    for (const String& e : s.btBlocked) blocked.add(e);
    xSemaphoreGive(blockedLock);

    JsonObject st = out["stations"].to<JsonObject>();
    JsonArray list = st["list"].to<JsonArray>();
    for (const Station& x : s.stations) {
        JsonObject o = list.add<JsonObject>();
        o["label"] = x.label;
        o["url"]   = x.url;
    }
    st["resumeLast"]   = s.resumeLast;
    st["startStation"] = s.startStation;

    indicatorToJson(s.indicator, out["indicator"].to<JsonObject>());

    out["system"]["hasPanelPass"] = !s.panelPass.isEmpty();
}
