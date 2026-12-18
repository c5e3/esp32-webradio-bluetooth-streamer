// =============================================================================
//  Persistent settings
//  Small values live in NVS (Preferences), the station list in LittleFS
//  (the "spiffs" partition of huge_app.csv) because it can outgrow NVS.
// =============================================================================
#pragma once

#include <Arduino.h>
#include <ArduinoJson.h>
#include <vector>

constexpr size_t  MAX_STATIONS        = 40;
constexpr size_t  MAX_LABEL_LEN       = 48;
constexpr size_t  MAX_URL_LEN         = 256;
constexpr uint8_t DEFAULT_VOLUME      = 24;     // AVRCP 0..127
constexpr size_t  MAX_BT_BLOCKED      = 20;
constexpr size_t  MAX_BT_BLOCK_LEN    = 64;
constexpr size_t  MAX_BT_SAVED        = 8;      // paired speakers kept

// A paired speaker the radio remembers. The one in use is the A2DP library's
// remembered address; the others are skipped until chosen in the panel.
// How the volume reaches a speaker. Auto: AVRCP absolute volume if the
// speaker offers it, else the PCM is scaled. New modes go before Count.
enum class BtVolumeMode : uint8_t { Auto, Speaker, Software, Count };

struct SavedSpeaker {
    uint8_t      bda[6];
    String       name;                  // may be empty (not learned yet)
    BtVolumeMode volMode = BtVolumeMode::Auto;
};

struct Station {
    String label;
    String url;
};

// New modes go before Count: NVS stores the position.
enum class IndicatorMode : uint8_t { Off, Beeps, LongShort, Morse, Chime, Scale, Voice, Name, Count };
enum class Waveform      : uint8_t { Sine, Triangle, Square, Count };

struct IndicatorSettings {
    IndicatorMode mode      = IndicatorMode::Beeps;
    Waveform      wave      = Waveform::Sine;
    uint16_t      freqHz    = 500;
    uint16_t      toneMs    = 50;
    uint16_t      gapMs     = 100;
    uint16_t      pauseMs   = 500;
    uint8_t       levelPct  = 27;
    bool          onConnect = true;     // also announce when the speaker connects
    // Voice mode
    bool          sayPrefix = true;     // "Station twelve" instead of "twelve"
    // Name mode: language of the online text-to-speech voice (e.g. "en", "de")
    String        nameLang  = "en";
};

struct Settings {
    // WiFi
    String   wifiSsid;
    String   wifiPass;
    String   hostname     = "webradio";
    // Bluetooth
    String   btLocalName  = "ESP32 Webradio";
    bool     btAutoPair   = true;       // adopt any close speaker in pairing mode
    int8_t   btMinRssi    = -70;
    String   speakerName;               // display only; address is kept by the A2DP lib
    // Speakers never to pair with: "aa:bb:cc:dd:ee:ff" or a name (case-insensitive).
    // Read from the BT task: change only via settingsSetBtBlocked().
    std::vector<String> btBlocked;
    // Paired speakers, most recently used first. Read from the BT task:
    // change only via settingsBtSaved*().
    std::vector<SavedSpeaker> btSaved;
    // Stations / playback
    std::vector<Station> stations;
    bool     resumeLast   = true;
    uint8_t  startStation = 0;
    uint8_t  lastStation  = 0;
    uint8_t  volume       = DEFAULT_VOLUME;
    // Announcement
    IndicatorSettings indicator;
    // Web panel
    String   panelPass;
};

extern Settings settings;

bool settingsBegin();                       // mount storage and load everything
void settingsSaveWifi();
void settingsSaveBluetooth();
void settingsSaveSpeakerName();
void settingsSetBtBlocked(std::vector<String> list);   // stores and saves
// True if the speaker matches a blocklist entry (by address, or by name when
// `name` is given). Safe to call from any task.
bool btIsBlocked(const char* name, const uint8_t* bda);

// Saved (paired) speakers. The readers are safe to call from any task.
std::vector<SavedSpeaker> btSavedList();
bool   btIsSaved(const uint8_t* bda);
String btSavedName(const uint8_t* bda);    // "" if unknown
// Adds the speaker or moves it to the front (an empty name keeps the old one).
// Returns true with its address in `dropped` if the oldest one had to go.
bool   settingsBtSavedTouch(const uint8_t* bda, const String& name, uint8_t dropped[6]);
bool   settingsBtSavedRemove(const uint8_t* bda);   // false if not saved
BtVolumeMode btSavedVolumeMode(const uint8_t* bda); // Auto if not saved
bool   settingsBtSavedSetVolumeMode(const uint8_t* bda, BtVolumeMode mode);  // false if not saved
const char* btVolumeModeName(BtVolumeMode mode);    // "auto", "speaker", "software"
bool   parseBtVolumeMode(const String& s, BtVolumeMode& out);

// "aa:bb:cc:dd:ee:ff" <-> 6 bytes.
bool   parseBtAddress(const String& s, uint8_t out[6]);
String btAddressString(const uint8_t* bda);
bool settingsSaveStations();
void settingsSaveIndicator();
void settingsSavePanelPass();
void settingsSaveVolume(uint8_t volume);
void settingsSaveLastStation(uint8_t index);
void settingsFactoryReset();

// JSON helpers used by the web API. *FromJson validate and return false with a
// message in `err` on bad input, leaving the target untouched.
void configToJson(JsonObject out);          // everything except secrets
void indicatorToJson(const IndicatorSettings& in, JsonObject out);
bool indicatorFromJson(JsonObjectConst in, IndicatorSettings& out, String& err);
bool stationsFromJson(JsonArrayConst in, std::vector<Station>& out, String& err);
bool btBlockedFromJson(JsonArrayConst in, std::vector<String>& out, String& err);

const char* indicatorModeName(IndicatorMode mode);
