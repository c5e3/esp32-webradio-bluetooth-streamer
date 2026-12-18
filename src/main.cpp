// =============================================================================
//  ESP32-WROVER Webradio -> Bluetooth Speaker Streamer
// -----------------------------------------------------------------------------
//  * Connects to WiFi. If that fails, or the BOOT button is held during
//    reset, it opens the access point "Webradio-Setup" with a captive portal.
//  * The same web panel (http://webradio.local/ or the AP's 192.168.4.1)
//    configures WiFi, the Bluetooth speaker, the station list and the
//    station announcement, and remote-controls playback.
//  * Opens an HTTP(S) MP3 or AAC/HE-AAC stream (ICY titles shown in the
//    panel), decodes it (Helix), converts it to 44.1 kHz stereo and pushes
//    the PCM to a Bluetooth A2DP sink (speaker).
//  * Bluetooth runs forever without restarts:
//      - the ESP32 stays connectable, so a speaker that powers on and
//        reconnects to its last device (us) is simply accepted
//      - while disconnected it alternates between paging the remembered
//        speaker and an inquiry scan. With auto-pair on, a nearby audio
//        sink seen by the inquiry (= in pairing mode) is paired and
//        remembered. "Pair a new speaker" in the panel instead scans and
//        lists what it finds; the user picks which one to pair. Speakers on
//        the blocklist (address or name) are never paired or accepted.
//  * The web stream is only open while the speaker is connected.
//
//  Board:   ESP32-WROVER (8 MB PSRAM)
//  Libs:    pschatzmann/arduino-audio-tools, ESP32-A2DP, arduino-libhelix,
//           bblanchon/ArduinoJson
// =============================================================================

#include <Arduino.h>
#include <atomic>
#include <DNSServer.h>
#include <ESPmDNS.h>
#include <Preferences.h>
#include <WebServer.h>
#include <WiFi.h>
#include <esp_heap_caps.h>
#include <esp_wifi.h>

#include "AudioTools.h"
#include "AudioTools/Communication/HTTP/ICYStream.h"
#include "AudioTools/AudioCodecs/CodecMP3Helix.h"
#include "AudioTools/AudioCodecs/CodecAACHelix.h"
#include "BluetoothA2DPSource.h"
#include "A2DPVolumeControl.h"
#include "esp_avrc_api.h"
#include "esp_gap_bt_api.h"

#include "app.h"
#include "indicator.h"
#include "settings.h"
#include "web_ui.h"

// =============================================================================
//  Fixed configuration (everything user-facing is in the web panel)
// =============================================================================
static constexpr const char* PORTAL_AP_SSID      = "Webradio-Setup";   // open AP
static constexpr uint8_t     CONFIG_BUTTON_PIN   = 0;                  // BOOT button

static constexpr uint32_t WIFI_CONNECT_TIMEOUT_MS   = 20000;
static constexpr uint32_t PORTAL_IDLE_TIMEOUT_MS    = 5 * 60 * 1000;  // then retry saved WiFi
static constexpr uint32_t BT_PAIR_WINDOW_MS         = 90000;
static constexpr uint8_t  BT_INQUIRY_LEN            = 6;      // x1.28 s ≈ 7.7 s per scan
static constexpr uint8_t  BT_CONNECTING_MAX_BEATS   = 3;      // x10 s heartbeat
static constexpr uint32_t BT_FALLBACK_TIMEOUT_MS      = 60000;  // speaker in use unreachable -> any saved one
static constexpr uint32_t BT_WRITE_TIMEOUT_MS       = 3000;   // covers A2DP media start
static constexpr uint32_t STREAM_STALL_TIMEOUT_MS   = 8000;
static constexpr uint32_t STREAM_RETRY_MS           = 15000;  // after every station failed
static constexpr uint32_t AVRCP_TOGGLE_DEBOUNCE_MS  = 1200;
static constexpr uint32_t AVRCP_UNMUTE_DELAY_MS     = 1400;
static constexpr uint32_t DECODER_SKIP_MS           = 100;    // drop start-up glitches
static constexpr uint32_t A2DP_SAMPLE_RATE          = 44100;

// Spoken station names (announcement style "name"): an MP3 of the name is
// fetched from Google Translate's text-to-speech endpoint and decoded like a
// station. If that fails, the station number is spoken instead.
static constexpr const char* TTS_URL_PREFIX = "https://translate.google.com/translate_tts?ie=UTF-8&client=tw-ob";
static constexpr size_t   TTS_MAX_BYTES             = 64 * 1024;
static constexpr uint32_t TTS_TIMEOUT_MS            = 6000;
static constexpr uint32_t TTS_IDLE_TIMEOUT_MS       = 1500;

// =============================================================================
//  Bluetooth speaker link
//  Extends the library's A2DP source so that it
//   * always stays connectable (accepts the speaker's own reconnect),
//   * handles connections initiated by the speaker (the stock state machine
//     ignores them and never starts the audio stream),
//   * keeps searching forever instead of giving up after a few retries,
//   * pairs with speakers found in pairing mode instead of matching a name.
//  All state changes run in the library's BT application task.
// =============================================================================
static constexpr uint16_t BT_HEART_BEAT_EVT = 0xff00;   // from BluetoothA2DPSource.cpp

// Last stage before the SBC encoder: every sample sent to the speaker passes
// here (BT task). It is also the hearing-safety guard:
//  * Volume: the PCM is scaled by the volume while `scaled` (speakers that
//    ignore AVRCP volume, and AVRCP speakers until they have CONFIRMED our
//    level — see SpeakerLink). 127 is unity, lower steps follow a dB curve
//    down to -SOFT_VOLUME_RANGE_DB.
//  * The gain never jumps up: it rises at most 0 -> unity in GAIN_RISE_S
//    (falls are fast). After a (re)connect and after every underrun (dropout,
//    station change) the audio fades in from silence.
//  * Samples are saturated, never wrapped.
class SoftVolume : public A2DPVolumeControl {
public:
    static constexpr float SOFT_VOLUME_RANGE_DB = 50.0f;
    static constexpr float GAIN_RISE_S          = 1.5f;    // 0 -> unity
    static constexpr float GAIN_FALL_S          = 0.02f;   // unity -> 0

    // True while the PCM is scaled by the volume (else unity, the speaker
    // applies the volume itself).
    std::atomic<bool> scaled{true};

    void set_volume(uint8_t volume) override {
        float g = 0.0f;
        if (volume > 0) {
            const float db = (float(std::min<uint8_t>(volume, 0x7F)) - 127.0f) * SOFT_VOLUME_RANGE_DB / 127.0f;
            g = std::min(1.0f, powf(10.0f, db / 20.0f));
        }
        volumeGain.store(g);
    }

    // Next audio starts from silence and fades in (connect, dropout).
    void fadeIn() { restart.store(true); }

    // This block is our own announcement (fixed, known level): it plays at
    // the volume right away instead of fading in — a fade mangles speech.
    void instantLevel() { instant.store(true); }

    void update_audio_data(Frame* data, uint16_t frameCount) override {
        if (data == nullptr) return;
        const float target = scaled ? volumeGain.load() : 1.0f;
        const bool  wasRestart = restart.exchange(false);
        if (instant.exchange(false)) {
            gain = target;
        } else if (wasRestart) {
            gain = 0.0f;
        }
        if (gain == target && target >= 1.0f) return;          // unity, nothing to do
        static constexpr float RISE = 1.0f / (A2DP_RATE * GAIN_RISE_S);
        static constexpr float FALL = 1.0f / (A2DP_RATE * GAIN_FALL_S);
        for (uint16_t i = 0; i < frameCount; ++i) {
            if (gain < target)      gain = std::min(target, gain + RISE);
            else if (gain > target) gain = std::max(target, gain - FALL);
            data[i].channel1 = saturate(float(data[i].channel1) * gain);
            data[i].channel2 = saturate(float(data[i].channel2) * gain);
        }
    }

private:
    static constexpr float A2DP_RATE = 44100.0f;
    std::atomic<float> volumeGain{0.0f};
    std::atomic<bool>  restart{true};
    std::atomic<bool>  instant{false};
    float              gain = 0.0f;                          // BT task only

    static int16_t saturate(float v) {
        return int16_t(v >= 32767.0f ? 32767 : v <= -32767.0f ? -32767 : lroundf(v));
    }
};

class SpeakerLink : public BluetoothA2DPSource {
public:
    SpeakerLink() {
        self = this;
        // Connectable but not discoverable: the speaker finds us via its own
        // pairing list, nobody else needs to see the ESP32.
        discoverability = ESP_BT_NON_DISCOVERABLE;
    }

    void begin(music_data_cb_t dataCallback) {
        set_auto_reconnect(true, 0);        // persist last address in NVS
        set_local_name(settings.btLocalName.c_str());
        set_data_callback(dataCallback);
        set_volume_control(&softVolume);
        // No name list: every audio sink the inquiry finds (only devices in
        // pairing mode answer it) goes through acceptDiscovered().
        set_ssid_callback(acceptDiscovered);
        if (has_last_connection() || get_last_connection()) {
            Serial.printf("[BT] Remembered speaker: %s\n", to_str(last_connection));
        } else {
            Serial.println("[BT] No speaker remembered yet — put one in pairing mode nearby.");
        }
        startLinkWait();
        start();
        started = true;
    }

    bool isStarted() const { return started; }

    // Volume 0..127. Sent to the speaker (AVRCP absolute volume) only when it
    // applies it itself; otherwise the PCM is scaled.
    void set_volume(uint8_t volume) override {
        volume = std::min<uint8_t>(volume, 0x7F);
        if (is_volume_used && volume_value == volume) return;
        volume_value = volume;
        is_volume_used = true;
        softVolume.set_volume(volume);
        if (hwVolume && is_connected()) {
            sendHwVolume();
        }
    }

    // True while the PCM is scaled (the speaker ignores AVRCP volume).
    bool softwareVolume() const { return !hwVolume; }

    // Called by the PCM source when it ran dry: the audio after the gap
    // fades in instead of starting at full level.
    void audioGap() { softVolume.fadeIn(); }

    // Called by the PCM source for blocks holding an announcement: no fade.
    void announcementAudio() { softVolume.instantLevel(); }

    // Re-reads the volume mode of the connected speaker (e.g. after the
    // panel changed it). Safe from any task.
    void refreshVolumeMode() {
        if (started) bt_app_work_dispatch(dispatchVolumeMode, 0, nullptr, 0, nullptr);
    }

    String rememberedAddress() {
        uint8_t bda[ESP_BD_ADDR_LEN];
        return rememberedBda(bda) ? btAddressString(bda) : String();
    }

    // Address of the speaker in use (the one the radio connects to).
    bool rememberedBda(uint8_t out[ESP_BD_ADDR_LEN]) {
        if (!started || !has_last_connection()) return false;
        memcpy(out, last_connection, ESP_BD_ADDR_LEN);
        return true;
    }

    // Disconnects and forgets the speaker in use (bond included).
    void forget() {
        uint8_t bda[ESP_BD_ADDR_LEN];
        if (rememberedBda(bda)) remove(bda);
    }

    // Disconnects a speaker if needed and drops its bond; if it was the one
    // in use, no speaker is in use afterwards.
    void remove(const uint8_t* bda) {
        if (started) bt_app_work_dispatch(dispatchRemove, 0, const_cast<uint8_t*>(bda), ESP_BD_ADDR_LEN, nullptr);
    }

    // Makes a saved speaker the one in use: drops the current link and
    // connects to it as soon as it is reachable.
    void select(const uint8_t* bda) {
        if (started) bt_app_work_dispatch(dispatchSelect, 0, const_cast<uint8_t*>(bda), ESP_BD_ADDR_LEN, nullptr);
    }

    // Disconnects the speaker in use (it stays saved) and scans for speakers
    // in pairing mode for `ms`, collecting them for the panel without pairing
    // any; pairWith() then pairs the one picked. If none is picked or the
    // pairing fails, the previous speaker is taken back when the window ends.
    void startPairing(uint32_t ms) {
        if (!started) return;
        portENTER_CRITICAL(&seenMux);
        memset(scan, 0, sizeof(scan));
        portEXIT_CRITICAL(&seenMux);
        pairUntilMs = millis() + ms;
        pairWindowOpen = true;
        bt_app_work_dispatch(dispatchStartPairing, 0, nullptr, 0, nullptr);
    }

    // Pairs with a speaker found by the current scan (pairing window open).
    void pairWith(const uint8_t* bda) {
        if (started) bt_app_work_dispatch(dispatchPairWith, 0, const_cast<uint8_t*>(bda), ESP_BD_ADDR_LEN, nullptr);
    }

    // Ends the pairing window now; the previous speaker is taken back.
    void cancelPairing() {
        if (!started || !pairWindowOpen) return;
        pairUntilMs = millis();
        bt_app_work_dispatch(dispatchCancelPairing, 0, nullptr, 0, nullptr);
    }

    // True if `bda` was found by the current scan.
    bool inScan(const uint8_t* bda) {
        bool found = false;
        portENTER_CRITICAL(&seenMux);
        for (const Seen& x : scan) {
            if (x.atMs != 0 && sameBda(x.bda, bda)) { found = true; break; }
        }
        portEXIT_CRITICAL(&seenMux);
        return found;
    }

    // Speakers found by the current scan (name, address, RSSI, flags).
    void scanToJson(JsonArray out) {
        Seen copy[SCAN_MAX];
        portENTER_CRITICAL(&seenMux);
        memcpy(copy, scan, sizeof(scan));
        portEXIT_CRITICAL(&seenMux);
        for (const Seen& x : copy) {
            if (x.atMs == 0) continue;
            JsonObject o = out.add<JsonObject>();
            o["name"]    = static_cast<const char*>(x.name);   // copied (a char[N] would be stored by address)
            o["address"] = btAddressString(x.bda);
            o["rssi"]    = x.rssi;
            o["blocked"] = btIsBlocked(x.name, x.bda);
            o["saved"]   = btIsSaved(x.bda);
        }
    }

    // Address of the speaker being paired from the scan list, if any.
    String pairingTarget() const {
        return pairAttempt ? btAddressString(pairAttemptBda) : String();
    }

    uint32_t pairingSecondsLeft() const {
        if (!pairWindowOpen) return 0;
        const int32_t left = int32_t(pairUntilMs - millis());
        return left > 0 ? uint32_t(left + 999) / 1000 : 0;
    }

    // True if the remembered speaker is on the blocklist (loop task).
    bool rememberedIsBlocked() {
        return started && has_last_connection() &&
               btIsBlocked(settings.speakerName.c_str(), last_connection);
    }

    // Audio sinks in pairing mode seen by recent inquiries, newest first.
    void seenToJson(JsonArray out) {
        Seen copy[SEEN_MAX];
        portENTER_CRITICAL(&seenMux);
        memcpy(copy, seen, sizeof(seen));
        portEXIT_CRITICAL(&seenMux);
        const uint32_t now = millis();
        for (const Seen& x : copy) {
            if (x.atMs == 0) continue;
            char addr[18];
            snprintf(addr, sizeof(addr), "%02x:%02x:%02x:%02x:%02x:%02x",
                     x.bda[0], x.bda[1], x.bda[2], x.bda[3], x.bda[4], x.bda[5]);
            JsonObject o = out.add<JsonObject>();
            o["name"]    = static_cast<const char*>(x.name);   // copied (a char[N] would be stored by address)
            o["address"] = addr;
            o["rssi"]    = x.rssi;
            o["ago"]     = (now - x.atMs) / 1000;
            o["blocked"] = btIsBlocked(x.name, x.bda);
        }
    }

    void applyLocalName(const char* name) {
        if (started) esp_bt_gap_set_device_name(name);
    }

    // Speaker connected (or whose name was learned) since the last call,
    // from the BT task. The name may be empty.
    bool takeLinkedSpeaker(uint8_t bda[ESP_BD_ADDR_LEN], String& name) {
        if (!newNameReady) return false;
        memcpy(bda, newBda, ESP_BD_ADDR_LEN);
        name = newName;
        newNameReady = false;
        return true;
    }

protected:
    // The library makes the device non-connectable in several places; we
    // always want to accept the speaker's incoming connection.
    void set_scan_mode_connectable(bool) override {
        BluetoothA2DPCommon::set_scan_mode_connectable(true);
    }

    void bt_app_av_sm_hdlr(uint16_t event, void* param) override {
        if (event == ESP_A2D_CONNECTION_STATE_EVT) {
            process_user_state_callbacks(event, param);
            auto* a2d = static_cast<esp_a2d_cb_param_t*>(param);
            if (a2d->conn_stat.state == ESP_A2D_CONNECTION_STATE_CONNECTED) {
                onLinkUp(a2d->conn_stat.remote_bda);
            } else if (a2d->conn_stat.state == ESP_A2D_CONNECTION_STATE_DISCONNECTED) {
                onLinkDown();
            }
            return;
        }
        if (event == BT_HEART_BEAT_EVT && s_a2d_state != APP_AV_STATE_CONNECTED) {
            onIdleHeartBeat();
            return;
        }
        if (event == BT_HEART_BEAT_EVT && hwVolume && !hwConfirmed) {
            // The speaker has not confirmed our volume yet (lost on a flaky
            // link?): the PCM stays scaled, ask again.
            Serial.println("[BT] Speaker volume not confirmed yet — sending it again.");
            sendHwVolume();
        }
        BluetoothA2DPSource::bt_app_av_sm_hdlr(event, param);
    }

    void bt_av_hdl_avrc_ct_evt(uint16_t event, void* p_param) override {
        auto* rc = static_cast<esp_avrc_ct_cb_param_t*>(p_param);
        if (event == ESP_AVRC_CT_REMOTE_FEATURES_EVT) {
            // The speaker applies absolute volume only as an AVRCP target of
            // category 2 (amplifier). Cheap ones acknowledge the command anyway.
            const bool tg   = rc->rmt_feats.feat_mask & ESP_AVRC_FEAT_RCTG;
            const bool cat2 = rc->rmt_feats.tg_feat_flag & ESP_AVRC_FEAT_FLAG_CAT2;
            Serial.printf("[BT] Speaker AVRCP: target %s, volume category %s.\n",
                          tg ? "yes" : "no", cat2 ? "yes" : "no");
            if (tg && cat2) {
                peerAbsVolume = true;
                applyVolumeMode();
            }
        }
        const bool volumeRsp = event == ESP_AVRC_CT_SET_ABSOLUTE_VOLUME_RSP_EVT;
        const bool volumeNtf = event == ESP_AVRC_CT_CHANGE_NOTIFY_EVT &&
                               rc->change_ntf.event_id == ESP_AVRC_RN_VOLUME_CHANGE;
        if (!hwVolume && (volumeRsp || volumeNtf)) {
            // Software volume: the speaker's level is not ours (the library
            // would copy its echo into our volume).
            return;
        }
        if (hwVolume && !hwConfirmed && volumeRsp) {
            // Only a speaker that is now at (or below) our level may get
            // unscaled PCM. One that answers louder keeps the scaling.
            const uint8_t v = rc->set_volume_rsp.volume;
            if (v > hwSentVolume + HW_VOLUME_TOLERANCE) {
                Serial.printf("[BT] Speaker answered volume %u (sent %u) — PCM stays scaled.\n",
                              v, unsigned(hwSentVolume));
                return;
            }
            hwConfirmed = true;
            softVolume.scaled = false;                  // rises slowly to unity
            Serial.printf("[BT] Speaker confirmed volume %u — it applies the volume now.\n", v);
        } else if (hwVolume && !hwConfirmed && volumeNtf) {
            // The speaker announcing its own (stored, maybe maximum) level
            // before it took ours: not adopted. Stay subscribed.
            bt_av_volume_changed();
            return;
        }
        BluetoothA2DPSource::bt_av_hdl_avrc_ct_evt(event, p_param);
    }

    void app_gap_callback(esp_bt_gap_cb_event_t event,
                          esp_bt_gap_cb_param_t* param) override {
        if (event == ESP_BT_GAP_DISC_STATE_CHANGED_EVT &&
            param->disc_st_chg.state == ESP_BT_GAP_DISCOVERY_STARTED) {
            inqSeenCount = 0;
            inqResults   = 0;
        }
        if (event == ESP_BT_GAP_DISC_RES_EVT && !firstInquiryResult(param->disc_res.bda)) {
            return;   // repeat answer from the same device: already handled
        }
        if (event == ESP_BT_GAP_DISC_STATE_CHANGED_EVT &&
            param->disc_st_chg.state == ESP_BT_GAP_DISCOVERY_STOPPED) {
            discovery_active = false;
            // Continue in the app task (this runs in the BT stack task).
            bt_app_work_dispatch(dispatchInquiryDone, 0, nullptr, 0, nullptr);
            return;
        }
        if (event == ESP_BT_GAP_READ_REMOTE_NAME_EVT) {
            const auto& r = param->read_rmt_name;
            if (r.stat == ESP_BT_STATUS_SUCCESS && r.rmt_name[0] &&
                memcmp(r.bda, peer_bd_addr, ESP_BD_ADDR_LEN) == 0) {
                memcpy(newBda, r.bda, ESP_BD_ADDR_LEN);
                strlcpy(newName, reinterpret_cast<const char*>(r.rmt_name), sizeof(newName));
                newNameReady = true;
            }
            return;
        }
        BluetoothA2DPSource::app_gap_callback(event, param);
    }

private:
    static SpeakerLink* self;
    // Max. level a speaker may answer above the one we sent and still count
    // as confirmed (speakers round to their own steps).
    static constexpr uint8_t HW_VOLUME_TOLERANCE = 8;

    SoftVolume softVolume;
    bool       peerAbsVolume = false;   // speaker offers AVRCP absolute volume
    // Hardware volume: the speaker applies AVRCP absolute volume. The PCM is
    // unscaled only once it has confirmed our level (hwConfirmed).
    std::atomic<bool>    hwVolume{false};
    std::atomic<bool>    hwConfirmed{false};
    std::atomic<uint8_t> hwSentVolume{0};

    void sendHwVolume() {
        hwSentVolume = volume_value;
        esp_avrc_ct_send_set_absolute_volume_cmd(0, volume_value);
    }
    bool     started            = false;
    bool     lastStepWasInquiry = false;
    uint8_t  connectingBeats    = 0;
    volatile bool     pairWindowOpen = false;
    volatile uint32_t pairUntilMs    = 0;
    // Speaker chosen by the last inquiry, to learn its name once connected.
    esp_bd_addr_t candidateBda  = {0};
    char          candidateName[ESP_BT_GAP_MAX_BDNAME_LEN + 1] = {0};
    char          newName[ESP_BT_GAP_MAX_BDNAME_LEN + 1]       = {0};
    esp_bd_addr_t newBda        = {0};
    volatile bool newNameReady  = false;
    // Address of the connect attempt in progress (CONNECTING state).
    esp_bd_addr_t attemptBda    = {0};
    // Speaker in use before the pairing window, restored if nothing pairs.
    esp_bd_addr_t prePairBda    = {0};
    bool          prePairValid  = false;
    // Recently seen speakers, written by the BT stack task.
    struct Seen {
        char     name[MAX_BT_BLOCK_LEN + 1];
        uint8_t  bda[ESP_BD_ADDR_LEN];
        int16_t  rssi;
        uint32_t atMs;                  // 0 = empty slot
    };
    static constexpr size_t SEEN_MAX = 6;
    Seen         seen[SEEN_MAX] = {};
    // Speakers found during the current pairing window (same mutex).
    static constexpr size_t SCAN_MAX = 16;
    Seen         scan[SCAN_MAX] = {};
    portMUX_TYPE seenMux = portMUX_INITIALIZER_UNLOCKED;
    // Speaker picked from the scan list: waiting to be connected, then being
    // connected (pairAttempt stays set until the link is up or the window ends).
    bool          pairPending   = false;
    volatile bool pairAttempt   = false;
    esp_bd_addr_t pairAttemptBda = {0};
    // No speaker connected (boot, speaker gone, other one picked): until the
    // timeout only the speaker in use may connect; afterwards every saved
    // speaker is paged in turn and accepted (linkFallback) until one connects.
    bool          linkWaiting  = false;
    bool          linkFallback = false;
    uint32_t      linkWaitUntilMs  = 0;
    size_t        fallbackIndex  = 0;

    void startLinkWait() {
        linkWaiting     = true;
        linkFallback    = false;
        linkWaitUntilMs = millis() + BT_FALLBACK_TIMEOUT_MS;
    }

    // True once the speaker in use stayed unreachable for the timeout.
    bool linkWaitTimedOut() {
        if (!linkWaiting) return false;
        if (!linkFallback && int32_t(millis() - linkWaitUntilMs) >= 0) {
            linkFallback = true;
            fallbackIndex  = 0;
            Serial.println("[BT] Speaker in use unreachable for 1 min — any saved speaker may connect again.");
        }
        return linkFallback;
    }

    // Next saved, not blocked speaker to page while falling back.
    bool nextFallbackSpeaker(esp_bd_addr_t out) {
        const std::vector<SavedSpeaker> list = btSavedList();
        for (size_t n = 0; n < list.size(); ++n) {
            const SavedSpeaker& x = list[fallbackIndex++ % list.size()];
            if (btIsBlocked(x.name.c_str(), x.bda)) continue;
            memcpy(out, x.bda, ESP_BD_ADDR_LEN);
            return true;
        }
        return false;
    }

    void endLinkWait() {
        linkWaiting  = false;
        linkFallback = false;
    }

    void rememberScan(const char* name, const uint8_t* bda, int rssi) {
        portENTER_CRITICAL(&seenMux);
        size_t i = 0;                   // same speaker again: update in place
        while (i < SCAN_MAX && scan[i].atMs != 0 && !sameBda(scan[i].bda, bda)) ++i;
        if (i < SCAN_MAX) {
            Seen& x = scan[i];
            if (name[0] || x.atMs == 0) strlcpy(x.name, name, sizeof(x.name));
            memcpy(x.bda, bda, ESP_BD_ADDR_LEN);
            x.rssi = int16_t(rssi);
            x.atMs = millis() | 1;
        }
        portEXIT_CRITICAL(&seenMux);
    }

    void scanName(const uint8_t* bda, char* out, size_t len) {
        out[0] = 0;
        portENTER_CRITICAL(&seenMux);
        for (const Seen& x : scan) {
            if (x.atMs != 0 && sameBda(x.bda, bda)) { strlcpy(out, x.name, len); break; }
        }
        portEXIT_CRITICAL(&seenMux);
    }

    void rememberSeen(const char* name, const uint8_t* bda, int rssi) {
        Seen x = {};
        strlcpy(x.name, name, sizeof(x.name));
        memcpy(x.bda, bda, ESP_BD_ADDR_LEN);
        x.rssi = int16_t(rssi);
        x.atMs = millis() | 1;
        portENTER_CRITICAL(&seenMux);
        size_t i = 0;                   // move it to the front
        while (i < SEEN_MAX - 1 && seen[i].atMs != 0 && memcmp(seen[i].bda, bda, ESP_BD_ADDR_LEN) != 0) ++i;
        memmove(&seen[1], &seen[0], i * sizeof(Seen));
        seen[0] = x;
        portEXIT_CRITICAL(&seenMux);
    }

    // Devices already reported in the current inquiry (BT stack task only).
    // Some speakers (e.g. "WZ-BT5.0") answer an inquiry many times a second;
    // passing every answer to the library (6 log lines each) starves the
    // idle task on CPU 0 and trips the task watchdog.
    static constexpr size_t   INQ_SEEN_MAX    = 24;
    static constexpr uint16_t INQ_RESULTS_MAX = 300;   // flood: end the scan
    uint8_t  inqSeen[INQ_SEEN_MAX][ESP_BD_ADDR_LEN] = {};
    size_t   inqSeenCount = 0;
    uint16_t inqResults   = 0;

    bool firstInquiryResult(const uint8_t* bda) {
        if (++inqResults == INQ_RESULTS_MAX && discovery_active) {
            Serial.println("[BT] Inquiry flooded with results — ending this scan early.");
            esp_bt_gap_cancel_discovery();   // onInquiryDone() -> searchStep()
        }
        for (size_t i = 0; i < inqSeenCount; ++i) {
            if (sameBda(inqSeen[i], bda)) return false;
        }
        if (inqSeenCount < INQ_SEEN_MAX) {
            memcpy(inqSeen[inqSeenCount++], bda, ESP_BD_ADDR_LEN);
        }
        return true;
    }

    static void dispatchVolumeMode(uint16_t, void*)  { self->applyVolumeMode(); }

    // Picks hardware (AVRCP) or software volume for the connected speaker.
    void applyVolumeMode() {
        const BtVolumeMode mode = is_connected() ? btSavedVolumeMode(peer_bd_addr) : BtVolumeMode::Auto;
        const bool soft = mode == BtVolumeMode::Software ||
                          (mode == BtVolumeMode::Auto && !peerAbsVolume);
        const bool changed = soft == hwVolume;
        if (soft || !is_connected()) {
            hwVolume = false;
            hwConfirmed = false;
            softVolume.scaled = true;
        } else if (!hwVolume) {
            // Switch to the speaker's volume: keep scaling the PCM until it
            // confirms our level (it may come back at its own maximum).
            hwConfirmed = false;
            softVolume.scaled = true;
            hwVolume = true;
        }
        if (!is_connected()) return;
        if (!soft) {
            sendHwVolume();
        } else if (mode == BtVolumeMode::Software) {
            esp_avrc_ct_send_set_absolute_volume_cmd(0, 0x7F);   // speaker fully open
        }
        if (changed) {
            Serial.printf("[BT] Volume control: %s (mode %s).\n",
                          soft ? "software (PCM scaled)" : "speaker (AVRCP)", btVolumeModeName(mode));
        }
    }

    static void dispatchInquiryDone(uint16_t, void*) { self->onInquiryDone(); }
    static void dispatchRemove(uint16_t, void* p)       { self->doRemove(static_cast<uint8_t*>(p)); }
    static void dispatchSelect(uint16_t, void* p)       { self->doSelect(static_cast<uint8_t*>(p)); }
    static void dispatchStartPairing(uint16_t, void*)   { self->doStartPairing(); }
    static void dispatchPairWith(uint16_t, void* p)     { self->doPairWith(static_cast<uint8_t*>(p)); }
    static void dispatchCancelPairing(uint16_t, void*)  { self->doCancelPairing(); }

    static bool sameBda(const uint8_t* a, const uint8_t* b) {
        return memcmp(a, b, ESP_BD_ADDR_LEN) == 0;
    }

    void connectTo(esp_bd_addr_t bda) {
        memcpy(attemptBda, bda, ESP_BD_ADDR_LEN);
        connectingBeats = 0;
        esp_a2d_connect(bda);
    }

    // Drops the current link or connect attempt; the disconnect event (or
    // the watchdog) continues the search.
    void dropLink() {
        if (s_a2d_state == APP_AV_STATE_CONNECTED) {
            esp_a2d_disconnect(peer_bd_addr);
        } else if (s_a2d_state == APP_AV_STATE_CONNECTING) {
            esp_a2d_disconnect(attemptBda);
        }
    }

    // Starts searching right away if idle (otherwise a pending event will).
    void kickSearch() {
        if (s_a2d_state == APP_AV_STATE_UNCONNECTED || s_a2d_state == APP_AV_STATE_IDLE) {
            searchStep();
        }
    }

    // Runs in the BT stack task for each audio sink seen by the inquiry.
    // Returning true makes it the target (and the remembered speaker).
    // A new speaker is only taken with auto-pair on or during the pairing
    // window, and only when close (RSSI), so a neighbour's speaker that
    // happens to be in pairing mode is ignored. The remembered one is
    // always accepted, unless it is on the blocklist.
    static bool acceptDiscovered(const char* name, esp_bd_addr_t bda, int rssi) {
        self->rememberSeen(name, bda, rssi);
        if (self->pairWindowOpen) {
            // Pairing window: only list it — the user picks one in the panel.
            self->rememberScan(name, bda, rssi);
            Serial.printf("[BT] Scan found \"%s\" (%s, RSSI %d)\n", name, self->to_str(bda), rssi);
            return false;
        }
        if (btIsBlocked(name, bda)) {
            Serial.printf("[BT] Ignoring \"%s\" (%s) — on the blocklist\n", name, self->to_str(bda));
            return false;
        }
        const bool known = self->has_last_connection() &&
                           memcmp(bda, self->last_connection, ESP_BD_ADDR_LEN) == 0;
        if (!known && !settings.btAutoPair && self->pairingSecondsLeft() == 0) {
            return false;
        }
        const bool rssiKnown = rssi > -129;
        if (!known && rssiKnown && rssi < settings.btMinRssi) {
            Serial.printf("[BT] Ignoring \"%s\" in pairing mode — too far (RSSI %d < %d)\n",
                          name, rssi, settings.btMinRssi);
            return false;
        }
        Serial.printf("[BT] Found %s speaker \"%s\" in pairing mode (RSSI %d)\n",
                      known ? "remembered" : "new", name, rssi);
        memcpy(self->candidateBda, bda, ESP_BD_ADDR_LEN);
        strlcpy(self->candidateName, name, sizeof(self->candidateName));
        return true;
    }

    void onLinkUp(const uint8_t* bda) {
        if (discovery_active) {
            esp_bt_gap_cancel_discovery();
        }
        const bool isCandidate = candidateName[0] && memcmp(bda, candidateBda, ESP_BD_ADDR_LEN) == 0;
        // A saved speaker other than the one in use (e.g. reconnecting by
        // itself) is turned away, but keeps its pairing.
        const bool otherSaved = !isCandidate && btIsSaved(bda) &&
            (pairingSecondsLeft() > 0 ||
             (has_last_connection() && !sameBda(bda, last_connection) && !linkWaitTimedOut()));
        if (otherSaved) {
            esp_bd_addr_t addr;
            memcpy(addr, bda, ESP_BD_ADDR_LEN);
            Serial.printf("[BT] %s is saved but not selected — disconnecting.\n", to_str(addr));
            esp_a2d_disconnect(addr);
            candidateName[0] = 0;
            s_a2d_state = APP_AV_STATE_UNCONNECTED;
            return;                     // the disconnect event resumes the search
        }
        if (btIsBlocked(isCandidate ? candidateName : nullptr, bda)) {
            // E.g. a blocked speaker reconnecting to us by itself.
            esp_bd_addr_t addr;
            memcpy(addr, bda, ESP_BD_ADDR_LEN);
            Serial.printf("[BT] %s is on the blocklist — disconnecting.\n", to_str(addr));
            esp_a2d_disconnect(addr);
            esp_bt_gap_remove_bond_device(addr);
            if (has_last_connection() && memcmp(addr, last_connection, ESP_BD_ADDR_LEN) == 0) {
                clean_last_connection();
            }
            candidateName[0] = 0;
            s_a2d_state = APP_AV_STATE_UNCONNECTED;
            return;                     // the disconnect event resumes the search
        }
        memcpy(peer_bd_addr, bda, ESP_BD_ADDR_LEN);
        set_last_connection(peer_bd_addr);
        s_a2d_state = APP_AV_STATE_CONNECTED;
        s_media_state = 0;                                  // MEDIA_IDLE
        connectingBeats = 0;
        pairWindowOpen = false;
        prePairValid = false;
        pairPending = false;
        pairAttempt = false;
        endLinkWait();
        memcpy(newBda, bda, ESP_BD_ADDR_LEN);
        if (isCandidate) {
            strlcpy(newName, candidateName, sizeof(newName));
        } else {
            // Speaker reconnected by itself or was paged: report it now (the
            // saved name is kept) and ask for its current name.
            newName[0] = 0;
            esp_bt_gap_read_remote_name(peer_bd_addr);
        }
        newNameReady = true;
        candidateName[0] = 0;
        Serial.printf("[BT] Connected to %s\n", to_str(peer_bd_addr));
        hwVolume = false;
        hwConfirmed = false;
        softVolume.scaled = true;
        softVolume.fadeIn();
        applyVolumeMode();   // software until the speaker shows AVRCP volume
        // Start audio right away instead of waiting for the next heartbeat.
        esp_a2d_media_ctrl(ESP_A2D_MEDIA_CTRL_CHECK_SRC_RDY);
    }

    void onLinkDown() {
        const bool wasConnected = (s_a2d_state == APP_AV_STATE_CONNECTED);
        peerAbsVolume = false;
        hwVolume = false;
        hwConfirmed = false;
        softVolume.scaled = true;
        softVolume.fadeIn();
        s_a2d_state = APP_AV_STATE_UNCONNECTED;
        s_media_state = 0;
        if (wasConnected) {
            Serial.println("[BT] Speaker disconnected.");
            startLinkWait();
            lastStepWasInquiry = true;   // page the known speaker first
        } else if (pairAttempt && !pairPending) {
            Serial.println("[BT] Pairing with the picked speaker failed — scanning on.");
            pairAttempt = false;
        }
        searchStep();
    }

    void onInquiryDone() {
        if (s_a2d_state == APP_AV_STATE_DISCOVERED) {
            // The inquiry only sees a speaker when it is discoverable, i.e.
            // in pairing mode. Drop any stale bond so pairing starts fresh.
            Serial.printf("[BT] Pairing with %s ...\n", to_str(peer_bd_addr));
            esp_bt_gap_remove_bond_device(peer_bd_addr);
            connectTo(peer_bd_addr);
        } else if (s_a2d_state == APP_AV_STATE_DISCOVERING) {
            s_a2d_state = APP_AV_STATE_UNCONNECTED;
            searchStep();
        }
    }

    void doRemove(uint8_t* p) {
        esp_bd_addr_t bda;
        memcpy(bda, p, ESP_BD_ADDR_LEN);
        Serial.printf("[BT] Forgetting speaker %s\n", to_str(bda));
        if ((s_a2d_state == APP_AV_STATE_CONNECTED && sameBda(peer_bd_addr, bda)) ||
            (s_a2d_state == APP_AV_STATE_CONNECTING && sameBda(attemptBda, bda))) {
            esp_a2d_disconnect(bda);
        }
        esp_bt_gap_remove_bond_device(bda);
        if (has_last_connection() && sameBda(last_connection, bda)) {
            clean_last_connection();
            lastStepWasInquiry = false;  // next search step: inquiry
            startLinkWait();             // later: page the other saved ones
        }
        if (prePairValid && sameBda(prePairBda, bda)) {
            prePairValid = false;
        }
    }

    void doSelect(uint8_t* p) {
        esp_bd_addr_t bda;
        memcpy(bda, p, ESP_BD_ADDR_LEN);
        pairWindowOpen = false;
        prePairValid = false;
        pairPending = false;
        pairAttempt = false;
        const bool linked = s_a2d_state == APP_AV_STATE_CONNECTED && sameBda(peer_bd_addr, bda);
        set_last_connection(bda);
        if (linked) return;              // already playing on it
        startLinkWait();                 // others are turned away for a while
        if (s_a2d_state == APP_AV_STATE_CONNECTING && sameBda(attemptBda, bda)) return;
        Serial.printf("[BT] Switching to speaker %s\n", to_str(bda));
        dropLink();
        lastStepWasInquiry = true;       // next search step: page it
        kickSearch();
    }

    void doStartPairing() {
        if (has_last_connection()) {
            memcpy(prePairBda, last_connection, ESP_BD_ADDR_LEN);
            prePairValid = true;
        }
        pairPending = false;
        pairAttempt = false;
        endLinkWait();
        dropLink();
        clean_last_connection();         // stays saved; only scanning now
        lastStepWasInquiry = false;
        kickSearch();
    }

    // The picked speaker is connected (= paired) by the next search step:
    // stop the inquiry or attempt in progress so that comes right away.
    void doPairWith(uint8_t* p) {
        if (!pairWindowOpen) return;
        memcpy(pairAttemptBda, p, ESP_BD_ADDR_LEN);
        pairPending = true;
        pairAttempt = true;
        Serial.printf("[BT] Pairing with picked speaker %s\n", to_str(pairAttemptBda));
        if (discovery_active) {
            esp_bt_gap_cancel_discovery();   // onInquiryDone() -> searchStep()
        } else if (s_a2d_state == APP_AV_STATE_CONNECTING) {
            dropLink();                      // disconnect event -> searchStep()
        } else {
            kickSearch();
        }
    }

    void doCancelPairing() {
        pairPending = false;
        pairAttempt = false;
        Serial.println("[BT] Pairing cancelled.");
        if (discovery_active) {
            esp_bt_gap_cancel_discovery();   // onInquiryDone() -> searchStep()
        } else if (s_a2d_state == APP_AV_STATE_CONNECTING) {
            dropLink();
        } else {
            kickSearch();
        }
    }

    // Watchdog in case an event got lost (10 s library heartbeat).
    void onIdleHeartBeat() {
        if (s_a2d_state == APP_AV_STATE_CONNECTING) {
            if (++connectingBeats < BT_CONNECTING_MAX_BEATS) {
                return;
            }
            Serial.println("[BT] Connect attempt hung — resuming search.");
            s_a2d_state = APP_AV_STATE_UNCONNECTED;
            if (!pairPending) pairAttempt = false;
        }
        if (s_a2d_state == APP_AV_STATE_UNCONNECTED ||
            s_a2d_state == APP_AV_STATE_IDLE) {
            searchStep();
        }
    }

    // Alternate: page the known speaker <-> inquiry scan for pairing mode.
    // Meanwhile the ESP32 stays connectable for the speaker's own reconnect.
    void searchStep() {
        if (is_connected() || discovery_active) {
            return;
        }
        if (pairWindowOpen && pairingSecondsLeft() == 0) {
            pairWindowOpen = false;
            if (prePairValid && !has_last_connection()) {
                Serial.println("[BT] No new speaker paired — back to the previous one.");
                set_last_connection(prePairBda);
                lastStepWasInquiry = true;
                startLinkWait();
            }
            prePairValid = false;
            pairPending = false;
            pairAttempt = false;
        }
        connectingBeats = 0;
        if (pairPending && pairWindowOpen) {
            // Speaker picked from the scan list. It answered the inquiry, so
            // it is in pairing mode: drop any stale bond so pairing starts fresh.
            pairPending = false;
            memcpy(candidateBda, pairAttemptBda, ESP_BD_ADDR_LEN);
            scanName(pairAttemptBda, candidateName, sizeof(candidateName));
            if (!candidateName[0]) strlcpy(candidateName, "?", sizeof(candidateName));
            esp_bt_gap_remove_bond_device(candidateBda);
            connectTo(candidateBda);
            s_a2d_state = APP_AV_STATE_CONNECTING;   // watchdog covers a hang
            return;
        }
        esp_bd_addr_t fallbackBda;
        if (lastStepWasInquiry && linkWaitTimedOut() && nextFallbackSpeaker(fallbackBda)) {
            // Speaker in use out of reach: try every saved one in turn.
            lastStepWasInquiry = false;
            Serial.printf("[BT] Paging saved speaker %s ...\n", to_str(fallbackBda));
            connectTo(fallbackBda);
        } else if (lastStepWasInquiry && has_last_connection()) {
            lastStepWasInquiry = false;
            connectTo(last_connection);
        } else {
            lastStepWasInquiry = true;
            s_a2d_state = APP_AV_STATE_DISCOVERING;
            esp_bt_gap_start_discovery(ESP_BT_INQ_MODE_GENERAL_INQUIRY,
                                       BT_INQUIRY_LEN, 0);
        }
    }
};
SpeakerLink* SpeakerLink::self = nullptr;

// =============================================================================
//  Audio pipeline objects
//   URL (ICY) -> MP3/AAC decode (Helix) -> 44.1 kHz stereo -> PCM buffer -> A2DP
// =============================================================================
SpeakerLink speaker;

// PCM FIFO between decoder (loop task, the only writer) and A2DP (BT task,
// the only reader), in PSRAM. Big enough that the station announcement +
// pause are queued instantly and the new station buffers up behind them.
// Zero wait on both ends: neither side ever blocks.
//
// It stores whole stereo frames (L+R, 4 bytes), never bytes: a byte FIFO
// that hands out a partial frame on an underrun shifts every later sample
// by a byte — turning the music into full-scale noise. Here a partial frame
// stays with the writer until it is complete. flush() only sets a mark the
// reader skips to, so no task ever resets indices under the other's feet.
class PcmFifo {
public:
    static constexpr uint32_t FRAMES = 1u << 17;    // ≈ 2.97 s at 44.1 kHz

    bool begin() {
        if (frames == nullptr) {
            frames = static_cast<uint32_t*>(heap_caps_malloc(FRAMES * 4, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        }
        return frames != nullptr;
    }

    // Writer: takes up to `len` bytes, returns how many it took (a trailing
    // partial frame is taken and held until the rest arrives).
    size_t write(const uint8_t* data, size_t len) {
        if (frames == nullptr) return 0;
        size_t taken = 0;
        if (carryLen > 0) {                          // complete the held frame
            if (freeFrames() == 0) return 0;
            while (carryLen < 4 && taken < len) carry[carryLen++] = data[taken++];
            if (carryLen < 4) return taken;
            uint32_t f;
            memcpy(&f, carry, 4);
            put(&f, 1);
            carryLen = 0;
        }
        const size_t whole = std::min<size_t>((len - taken) / 4, freeFrames());
        put(data + taken, whole);
        taken += whole * 4;
        if (taken < len && len - taken < 4 && freeFrames() > 0) {
            while (taken < len) carry[carryLen++] = data[taken++];
        }
        return taken;
    }

    // Writer: drops everything queued (the reader skips to here).
    void flush() {
        carryLen = 0;
        const uint32_t h = head.load(std::memory_order_relaxed);
        annEnd.store(h, std::memory_order_release);   // never leave one open
        flushMark.store(h, std::memory_order_release);
    }

    // Writer: what is written between these two calls is an announcement
    // (read() reports it, so it is not faded in).
    void beginAnnouncement() {
        const uint32_t h = head.load(std::memory_order_relaxed);
        annStart.store(h, std::memory_order_relaxed);
        annEnd.store(h + 2 * FRAMES, std::memory_order_release);   // open-ended
    }
    void endAnnouncement() {
        annEnd.store(head.load(std::memory_order_relaxed), std::memory_order_release);
    }

    enum class Span : uint8_t { Other, Announcement, AfterAnnouncement };

    // Reader: copies up to `len / 4` frames, returns bytes copied. `span`
    // tells whether the block overlaps an announcement or is the first one
    // after it.
    size_t read(uint8_t* out, size_t len, Span& span) {
        span = Span::Other;
        if (frames == nullptr) return 0;
        uint32_t t = tail.load(std::memory_order_relaxed);
        const uint32_t mark = flushMark.load(std::memory_order_acquire);
        if (int32_t(mark - t) > 0) t = mark;
        const uint32_t h = head.load(std::memory_order_acquire);
        const uint32_t n = std::min<uint32_t>(h - t, len / 4);
        const uint32_t at = t & (FRAMES - 1);
        const uint32_t first = std::min(n, FRAMES - at);
        memcpy(out, frames + at, first * 4);
        memcpy(out + first * 4, frames, (n - first) * 4);
        tail.store(t + n, std::memory_order_release);

        const uint32_t e = annEnd.load(std::memory_order_acquire);
        const uint32_t s = annStart.load(std::memory_order_relaxed);
        if (n > 0 && int32_t(t + n - s) > 0 && int32_t(e - t) > 0) {
            span = Span::Announcement;
            inAnnouncement = true;
        } else if (inAnnouncement && n > 0) {
            span = Span::AfterAnnouncement;
            inAnnouncement = false;
        }
        return n * 4;
    }

private:
    uint32_t* frames = nullptr;
    std::atomic<uint32_t> head{0};        // frames written (writer)
    std::atomic<uint32_t> tail{0};        // frames read (reader)
    std::atomic<uint32_t> flushMark{0};   // reader skips up to here
    std::atomic<uint32_t> annStart{0};    // announcement frames [start, end)
    std::atomic<uint32_t> annEnd{0};
    bool     inAnnouncement = false;      // reader only
    uint8_t  carry[4];
    size_t   carryLen = 0;

    uint32_t freeFrames() const {
        uint32_t t = tail.load(std::memory_order_acquire);
        const uint32_t mark = flushMark.load(std::memory_order_relaxed);
        if (int32_t(mark - t) > 0) t = mark;
        return FRAMES - (head.load(std::memory_order_relaxed) - t);
    }

    void put(const void* src, size_t n) {
        const uint32_t h = head.load(std::memory_order_relaxed);
        const uint32_t at = h & (FRAMES - 1);
        const uint32_t first = std::min<uint32_t>(n, FRAMES - at);
        memcpy(frames + at, src, first * 4);
        memcpy(frames, static_cast<const uint8_t*>(src) + first * 4, (n - first) * 4);
        head.store(h + n, std::memory_order_release);
    }
};
PcmFifo audioBuffer;

// A2DP pulls PCM from here. Underruns are padded with silence and the audio
// after the gap fades in (SoftVolume), so it never restarts at full level.
// Announcements (our own, fixed level) are not faded; the station audio
// after them is.
static int32_t provideSpeakerAudio(uint8_t* data, int32_t len) {
    if (data == nullptr || len <= 0) return 0;
    PcmFifo::Span span;
    const size_t got = audioBuffer.read(data, size_t(len), span);
    if (got < size_t(len)) {
        memset(data + got, 0, size_t(len) - got);
        speaker.audioGap();
    }
    if (span == PcmFifo::Span::Announcement) {
        speaker.announcementAudio();
    } else if (span == PcmFifo::Span::AfterAnnouncement) {
        speaker.audioGap();
    }
    return len;
}

// Bytes of decoded audio to drop after a decoder restart: the first frames
// after joining a stream mid-way can contain glitches / noise.
size_t decodedSkipBytes = 0;

// Decoder output. Converts whatever the station sends (AAC is often 48 kHz,
// HE-AAC 22.05/24 kHz is upsampled by SBR, some streams are mono) to the
// 44.1 kHz 16-bit stereo A2DP needs: channels are duplicated / dropped, the
// rate is changed by linear interpolation.
// Data is discarded while no speaker is connected, so the main loop can
// never hang on a full buffer.
class SpeakerOutput : public AudioOutput {
public:
    // The decoder reports its format here before its first output.
    void setAudioInfo(AudioInfo info) override {
        if (info.sample_rate == 0 || info.channels == 0) {
            return;
        }
        if (info.bits_per_sample != 16) {
            Serial.printf("[AUDIO] Unexpected %d-bit output — ignored.\n", info.bits_per_sample);
            return;
        }
        if (int(info.sample_rate) != srcRate || info.channels != srcChannels) {
            srcRate     = info.sample_rate;
            srcChannels = info.channels;
            Serial.printf("[AUDIO] Stream format: %d Hz, %d channel(s)%s\n", srcRate, srcChannels,
                          needsConversion() ? " -> converting to 44.1 kHz stereo" : "");
        }
        resetConverter();
    }

    int sampleRate() const { return srcRate; }
    int channels() const { return srcChannels; }

    // Volume factor for everything written from now on (1 = unchanged).
    void setGain(float gain) { gainQ12 = int32_t(gain * 4096.0f); }

    size_t write(const uint8_t* data, size_t len) override {
        if (!needsConversion()) {
            push(data, len);
            return len;
        }
        const size_t frameBytes = 2 * srcChannels;
        const int16_t* in = reinterpret_cast<const int16_t*>(data);
        const size_t frames = len / frameBytes;     // the decoders write whole frames
        const uint32_t step = (uint32_t(srcRate) << 16) / A2DP_SAMPLE_RATE;   // 16.16
        for (size_t i = 0; i < frames; ++i) {
            const int16_t* f = in + i * srcChannels;
            prevL = curL;
            prevR = curR;
            curL = f[0];
            curR = srcChannels > 1 ? f[1] : f[0];
            // Output frames that fall between the previous and this input frame.
            for (; phase < 0x10000; phase += step) {
                const int32_t t = int32_t(phase >> 1);                  // 0..32767
                out[outFrames * 2]     = int16_t(prevL + ((curL - prevL) * t >> 15));
                out[outFrames * 2 + 1] = int16_t(prevR + ((curR - prevR) * t >> 15));
                if (++outFrames == OUT_FRAMES) {
                    push(reinterpret_cast<const uint8_t*>(out), sizeof(out));
                    outFrames = 0;
                }
            }
            phase -= 0x10000;
        }
        if (outFrames > 0) {
            push(reinterpret_cast<const uint8_t*>(out), outFrames * 4);
            outFrames = 0;
        }
        return len;
    }

private:
    static constexpr size_t OUT_FRAMES = 256;
    int      srcRate     = A2DP_SAMPLE_RATE;
    int      srcChannels = 2;
    int32_t  prevL = 0, prevR = 0, curL = 0, curR = 0;
    uint32_t phase = 0;
    size_t   outFrames = 0;
    int16_t  out[OUT_FRAMES * 2];
    int16_t  scaled[OUT_FRAMES * 2];
    int32_t  gainQ12 = 4096;

    bool needsConversion() const {
        return srcRate != int(A2DP_SAMPLE_RATE) || srcChannels != 2;
    }

    void resetConverter() {
        prevL = prevR = curL = curR = 0;
        phase = 0;
        outFrames = 0;
    }

    // 44.1 kHz stereo PCM -> A2DP buffer.
    void push(const uint8_t* data, size_t len) {
        if (decodedSkipBytes > 0) {
            const size_t skip = min(decodedSkipBytes, len);
            decodedSkipBytes -= skip;
            data += skip;
            len -= skip;
        }
        if (gainQ12 == 4096) {
            pushRaw(data, len);
            return;
        }
        while (len > 0) {
            const size_t n = min(len, sizeof(scaled));
            const int16_t* in = reinterpret_cast<const int16_t*>(data);
            for (size_t i = 0; i < n / 2; ++i) {
                scaled[i] = int16_t(constrain((int32_t(in[i]) * gainQ12) >> 12, -32767, 32767));
            }
            pushRaw(reinterpret_cast<const uint8_t*>(scaled), n);
            data += n;
            len -= n;
        }
    }

    void pushRaw(const uint8_t* data, size_t len) {
        size_t done = 0;
        const uint32_t start = millis();
        while (done < len && speaker.is_connected()) {
            done += audioBuffer.write(data + done, len - done);
            if (done < len) {
                if (millis() - start > BT_WRITE_TIMEOUT_MS) {
                    break;
                }
                delay(2);
            }
        }
    }
};

// Picks the Helix MP3 or AAC decoder for each station: from the HTTP
// Content-Type when it names one, otherwise by looking at the first bytes
// (ADTS frame headers = AAC, anything else is treated as MP3).
class StreamDecoder : public AudioDecoder {
public:
    enum class Codec : uint8_t { Unknown, Mp3, Aac };

    static Codec codecFromContentType(const char* contentType) {
        if (contentType == nullptr) return Codec::Unknown;
        String ct(contentType);
        ct.toLowerCase();
        if (ct.indexOf("aac") >= 0 || ct.indexOf("mp4a") >= 0) return Codec::Aac;
        if (ct.indexOf("mpegurl") >= 0)                        return Codec::Unknown;  // playlist
        if (ct.indexOf("mpeg") >= 0 || ct.indexOf("mp3") >= 0) return Codec::Mp3;
        return Codec::Unknown;
    }

    static const char* codecName(Codec c) {
        return c == Codec::Aac ? "AAC" : c == Codec::Mp3 ? "MP3" : "";
    }

    // Takes effect at the next begin().
    void setHint(Codec c) { hint = c; }
    Codec activeCodec() const { return active; }

    void setOutput(Print& out) override {
        AudioDecoder::setOutput(out);
        mp3.setOutput(out);
        aac.setOutput(out);
    }

    // The actual decoders report the stream format, not this wrapper.
    void addNotifyAudioChange(AudioInfoSupport& bi) override {
        mp3.addNotifyAudioChange(bi);
        aac.addNotifyAudioChange(bi);
    }

    bool begin() override {
        end();
        probeLen = 0;
        if (hint != Codec::Unknown) start(hint);
        return true;
    }

    void end() override {
        if (active == Codec::Mp3) mp3.end();
        if (active == Codec::Aac) aac.end();
        active = Codec::Unknown;
    }

    size_t write(const uint8_t* data, size_t len) override {
        if (active != Codec::Unknown) {
            return current().write(data, len);
        }
        // Collect enough to see two consecutive frame headers.
        const size_t n = min(len, sizeof(probe) - probeLen);
        memcpy(probe + probeLen, data, n);
        probeLen += n;
        if (probeLen < sizeof(probe)) {
            return len;
        }
        start(looksLikeAdts(probe, probeLen) ? Codec::Aac : Codec::Mp3);
        Serial.printf("[AUDIO] No usable Content-Type — detected %s.\n", codecName(active));
        current().write(probe, probeLen);
        if (n < len) current().write(data + n, len - n);
        return len;
    }

    operator bool() override { return true; }

private:
    MP3DecoderHelix mp3;
    AACDecoderHelix aac;
    Codec   hint   = Codec::Unknown;
    Codec   active = Codec::Unknown;
    uint8_t probe[3072];
    size_t  probeLen = 0;

    AudioDecoder& current() {
        return active == Codec::Aac ? static_cast<AudioDecoder&>(aac) : mp3;
    }

    void start(Codec c) {
        active = c;
        current().begin();
    }

    // ADTS: 12-bit sync + layer 00, then the frame length; confirmed by the
    // next frame header. MP3 frame headers have a non-zero layer.
    static bool isAdtsHeader(const uint8_t* p) {
        return p[0] == 0xFF && (p[1] & 0xF6) == 0xF0;
    }
    static bool looksLikeAdts(const uint8_t* buf, size_t len) {
        for (size_t i = 0; i + 7 <= len; ++i) {
            if (!isAdtsHeader(buf + i)) continue;
            const size_t frameLen = ((buf[i + 3] & 0x03) << 11) | (buf[i + 4] << 3) | (buf[i + 5] >> 5);
            if (frameLen < 7 || i + frameLen + 2 > len) continue;
            if (isAdtsHeader(buf + i + frameLen)) return true;
        }
        return false;
    }
};

// Created in setup(), NOT as globals: their constructors allocate memory, and
// audio-tools' allocator logs through a per-file logger object that may not
// be initialized yet during static construction (-> boot loop crash).
SpeakerOutput*      speakerOut    = nullptr;
ICYStream*          urlStream     = nullptr;
StreamDecoder*      streamDecoder = nullptr;
EncodedAudioStream* decodedStream = nullptr;   // decode -> speaker
StreamCopy*         copier        = nullptr;   // URL -> decoder

// =============================================================================
//  State
// =============================================================================
WebServer server(80);
DNSServer dns;

bool     setupMode          = false;
bool     portalIdleTimeout  = false;
uint32_t lastPortalClientMs = 0;
bool     restartPending     = false;
uint32_t restartAtMs        = 0;

size_t      currentEndpoint = 0;
uint32_t    lastDataMs      = 0;
bool        reopenRequested = false;
bool        announceNext    = false;
bool        streamIsOpen    = false;
bool        speakerWasUp    = false;
bool        streamFailed    = false;
uint32_t    streamRetryAtMs = 0;
String      openUrl;
String      nowTitle;

bool              testPending = false;
IndicatorSettings testIndicator;

bool     mediaMuted          = false;
uint8_t  preMuteVolume       = DEFAULT_VOLUME;
uint32_t lastAvrcToggleMs    = 0;
bool     pendingUnmute       = false;
uint8_t  pendingUnmuteVolume = DEFAULT_VOLUME;
uint32_t pendingUnmuteAtMs   = 0;

// =============================================================================
//  Helpers
// =============================================================================
static size_t stationCount() { return settings.stations.size(); }

static void requestStreamReopen(bool announce) {
    reopenRequested = true;
    announceNext = announceNext || announce;
}

static void onMetadata(MetaDataType type, const char* str, int len) {
    if (type == Title) {
        nowTitle = String(str).substring(0, min(len, 160));
        Serial.printf("[ICY] %s\n", nowTitle.c_str());
    }
}

static void createAudioPipeline() {
    speakerOut    = new SpeakerOutput();
    urlStream     = new ICYStream();   // WiFi is managed by connectWiFi()
    streamDecoder = new StreamDecoder();
    decodedStream = new EncodedAudioStream(speakerOut, streamDecoder);
    copier        = new StreamCopy(*decodedStream, *urlStream);
    urlStream->setMetadataCallback(onMetadata);
}

static void closeStream() {
    if (!streamIsOpen) {
        return;
    }
    urlStream->end();
    streamIsOpen = false;
    openUrl = "";
    nowTitle = "";
}

static void muteNow() {
    const int currentVolume = speaker.get_volume();
    if (currentVolume > 0 && currentVolume <= 0x7F) {
        preMuteVolume = static_cast<uint8_t>(currentVolume);
    }
    mediaMuted = true;
    pendingUnmute = false;
    speaker.set_volume(0);
}

static uint8_t restoreVolume() {
    return (preMuteVolume > 0) ? preMuteVolume :
           ((settings.volume > 0) ? settings.volume : DEFAULT_VOLUME);
}

static void handleAvrcPassthru(uint8_t keyCode, bool isReleased) {
    if (!isReleased || stationCount() == 0) {
        return;
    }

    if (keyCode == ESP_AVRC_PT_CMD_FORWARD) {
        currentEndpoint = (currentEndpoint + 1) % stationCount();
        Serial.printf("[AVRC] Next stream -> %s\n", settings.stations[currentEndpoint].label.c_str());
        requestStreamReopen(true);
    } else if (keyCode == ESP_AVRC_PT_CMD_BACKWARD) {
        currentEndpoint = (currentEndpoint + stationCount() - 1) % stationCount();
        Serial.printf("[AVRC] Previous stream -> %s\n", settings.stations[currentEndpoint].label.c_str());
        requestStreamReopen(true);
    } else if (keyCode == ESP_AVRC_PT_CMD_PAUSE || keyCode == ESP_AVRC_PT_CMD_PLAY) {
        const uint32_t now = millis();
        if (now - lastAvrcToggleMs < AVRCP_TOGGLE_DEBOUNCE_MS) {
            Serial.println("[AVRC] Play/Pause toggle ignored (debounce).");
            return;
        }
        lastAvrcToggleMs = now;

        const int currentVolume = speaker.get_volume();
        if (currentVolume > 0 && currentVolume <= 0x7F) {
            muteNow();
            Serial.println("[AVRC] Play/Pause -> muted (stream keeps running).");
        } else {
            mediaMuted = true;
            pendingUnmute = true;
            pendingUnmuteVolume = restoreVolume();
            pendingUnmuteAtMs = now + AVRCP_UNMUTE_DELAY_MS;
            Serial.printf("[AVRC] Play/Pause -> unmute scheduled to %u in %lu ms.\n",
                          pendingUnmuteVolume, static_cast<unsigned long>(AVRCP_UNMUTE_DELAY_MS));
        }
    } else if (keyCode == ESP_AVRC_PT_CMD_STOP) {
        muteNow();
        Serial.println("[AVRC] Stop -> muted (stream keeps running).");
    }
}

static bool connectWiFi() {
    if (settings.wifiSsid.isEmpty()) {
        Serial.println("[WiFi] No network configured.");
        return false;
    }
    Serial.printf("[WiFi] Connecting to \"%s\" ...\n", settings.wifiSsid.c_str());
    WiFi.setHostname(settings.hostname.c_str());
    WiFi.mode(WIFI_STA);
    WiFi.setSleep(true);                        // required when BT is active
    WiFi.begin(settings.wifiSsid.c_str(), settings.wifiPass.c_str());

    const uint32_t start = millis();
    while (WiFi.status() != WL_CONNECTED &&
           millis() - start < WIFI_CONNECT_TIMEOUT_MS) {
        delay(250);
        Serial.print('.');
    }
    Serial.println();

    if (WiFi.status() != WL_CONNECTED) {
        Serial.println("[WiFi] FAILED to connect.");
        return false;
    }

    esp_wifi_set_ps(WIFI_PS_MIN_MODEM);
    Serial.printf("[WiFi] OK  IP=%s  RSSI=%d dBm\n",
                  WiFi.localIP().toString().c_str(), WiFi.RSSI());
    return true;
}

// Adds a connected speaker to the saved list (or refreshes its name / order).
static void rememberSpeaker(const uint8_t* bda, const String& name) {
    const bool isNew = !btIsSaved(bda);
    uint8_t dropped[ESP_BD_ADDR_LEN];
    if (settingsBtSavedTouch(bda, name, dropped)) {
        Serial.printf("[BT] Saved list full — dropping %s\n", btAddressString(dropped).c_str());
        speaker.remove(dropped);
    }
    uint8_t active[ESP_BD_ADDR_LEN];
    if (!name.isEmpty() && name != settings.speakerName &&
        speaker.rememberedBda(active) && memcmp(active, bda, ESP_BD_ADDR_LEN) == 0) {
        settings.speakerName = name;
        settingsSaveSpeakerName();
    }
    if (isNew) {
        Serial.printf("[BT] Saved speaker \"%s\" (%s)\n", name.c_str(), btAddressString(bda).c_str());
    }
}

// Starts the A2DP source exactly once. Connecting / reconnecting / pairing is
// handled continuously in the background by SpeakerLink — never blocks.
static void startBluetooth() {
    Serial.println("[BT] Starting.");

    if (!audioBuffer.begin()) {
        Serial.println("[FATAL] Audio buffer allocation failed — restarting.");
        delay(5000);
        ESP.restart();
    }

    speaker.set_avrc_passthru_command_callback(handleAvrcPassthru);
    // Volume: SpeakerLink installs its own controller (AVRCP absolute volume,
    // or PCM scaling for speakers that ignore it).
    // Classic BT only, and hand the unused BLE controller memory (~30 KB of
    // internal DRAM) back to the heap — WiFi/lwIP need it.
    speaker.set_default_bt_mode(ESP_BT_MODE_CLASSIC_BT);
    speaker.set_reset_ble(true);
    speaker.set_volume(settings.volume);
    speaker.begin(provideSpeakerAudio);

    // The speaker in use before saved speakers existed joins the list.
    uint8_t bda[ESP_BD_ADDR_LEN];
    if (speaker.rememberedBda(bda) && !btIsSaved(bda)) {
        rememberSpeaker(bda, settings.speakerName);
    }
}

// Called once whenever the speaker link comes up / goes down.
static void onSpeakerLinkChanged(bool up) {
    if (up) {
        Serial.println("[BT] Speaker ready — starting stream.");
        mediaMuted = false;
        pendingUnmute = false;
        speaker.set_volume(settings.volume);
        audioBuffer.flush();
        streamFailed = false;
        requestStreamReopen(settings.indicator.onConnect);
    } else {
        Serial.println("[BT] Speaker gone — closing stream until it is back.");
        reopenRequested = false;
        announceNext = false;
        pendingUnmute = false;
        testPending = false;
        closeStream();
    }
}

// Pushes PCM straight into the A2DP buffer, waiting for space. Gives up if
// the speaker stops consuming (disconnect) so the loop never hangs.
static bool pushPcm(const uint8_t* data, size_t len) {
    size_t done = 0;
    uint32_t lastProgressMs = millis();
    while (done < len) {
        if (!speaker.is_connected()) {
            return false;
        }
        const int n = audioBuffer.write(data + done, len - done);
        if (n > 0) {
            done += n;
            lastProgressMs = millis();
        } else if (millis() - lastProgressMs > BT_WRITE_TIMEOUT_MS) {
            return false;
        } else {
            delay(2);
        }
    }
    return true;
}

// Drops queued audio and queues the announcement for `number`. Returns as
// soon as it is queued; the station's audio queues up right behind it.
static void playIndicator(const IndicatorSettings& s, uint16_t number) {
    if (s.mode == IndicatorMode::Off) {
        return;
    }
    audioBuffer.flush();
    audioBuffer.beginAnnouncement();
    renderIndicator(s, number, A2DP_SAMPLE_RATE, pushPcm);
    audioBuffer.endAnnouncement();
}

static String urlEncode(const String& s) {
    static const char HEX_DIGITS[] = "0123456789ABCDEF";
    String out;
    out.reserve(s.length() * 3);
    for (size_t i = 0; i < s.length(); ++i) {
        const uint8_t c = uint8_t(s[i]);
        if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
            out += char(c);
        } else {
            out += '%';
            out += HEX_DIGITS[c >> 4];
            out += HEX_DIGITS[c & 0x0F];
        }
    }
    return out;
}

// Downloads the spoken `text` as MP3 via the (closed) station URL stream.
static bool fetchSpeech(const IndicatorSettings& s, const String& text, std::vector<uint8_t>& mp3) {
    const String url = String(TTS_URL_PREFIX) + "&tl=" + s.nameLang + "&q=" + urlEncode(text);
    if (!urlStream->begin(url.c_str(), "audio/mpeg")) {
        urlStream->end();
        return false;
    }
    const int status = urlStream->httpRequest().reply().statusCode();
    const int length = urlStream->contentLength();
    if (status != 200) {
        Serial.printf("[TTS] HTTP %d\n", status);
        urlStream->end();
        return false;
    }
    mp3.reserve(length > 0 ? min<size_t>(length, TTS_MAX_BYTES) : 16 * 1024);
    uint8_t chunk[512];
    const uint32_t start = millis();
    uint32_t lastData = start;
    while (mp3.size() < TTS_MAX_BYTES && millis() - start < TTS_TIMEOUT_MS) {
        if (length > 0 && mp3.size() >= size_t(length)) break;
        const int avail = urlStream->available();
        if (avail > 0) {
            const size_t n = urlStream->readBytes(chunk, min<size_t>(avail, sizeof(chunk)));
            mp3.insert(mp3.end(), chunk, chunk + n);
            lastData = millis();
        } else if (millis() - lastData > TTS_IDLE_TIMEOUT_MS) {
            break;
        } else {
            delay(5);
        }
    }
    urlStream->end();
    return mp3.size() >= 256;
}

// Queues the station's name, spoken by the online TTS, plus the announcement
// pause. Uses the station's URL stream and decoder, so it must run while no
// station is open. Falls back to the spoken number if the name can't be had.
static void announceName(const IndicatorSettings& s, size_t index) {
    const String& label = settings.stations[index].label;
    std::vector<uint8_t> mp3;
    if (!fetchSpeech(s, label, mp3)) {
        Serial.printf("[TTS] Could not fetch \"%s\" — saying the number.\n", label.c_str());
        playIndicator(s, index + 1);
        return;
    }
    Serial.printf("[TTS] \"%s\" (%u bytes MP3)\n", label.c_str(), unsigned(mp3.size()));
    audioBuffer.flush();
    audioBuffer.beginAnnouncement();
    decodedSkipBytes = 0;
    // Same loudness rule as the recorded voice clips (indicator.cpp).
    speakerOut->setGain(min(2.2f * s.levelPct / 100.0f, 3.0f));
    streamDecoder->setHint(StreamDecoder::Codec::Mp3);
    decodedStream->end();
    decodedStream->begin();
    for (size_t i = 0; i < mp3.size() && speaker.is_connected(); i += 1024) {
        decodedStream->write(mp3.data() + i, min<size_t>(1024, mp3.size() - i));
    }
    speakerOut->setGain(1.0f);
    static const uint8_t SILENCE[1024] = {};
    for (uint32_t left = A2DP_SAMPLE_RATE * 4 * s.pauseMs / 1000; left > 0;) {
        const size_t n = min<size_t>(left, sizeof(SILENCE));
        if (!pushPcm(SILENCE, n)) break;
        left -= n;
    }
    audioBuffer.endAnnouncement();
}

// Opens the currently-selected station. Rotates through the list on failure.
static bool openStream(bool announce) {
    if (streamIsOpen) {
        return true;
    }

    for (size_t tries = 0; tries < stationCount(); ++tries) {
        const Station& st = settings.stations[currentEndpoint];
        Serial.printf("[HTTP] Opening #%u %s (%s)\n", unsigned(currentEndpoint + 1),
                      st.label.c_str(), st.url.c_str());
        nowTitle = "";

        // The spoken name needs the URL stream, so it goes before the station.
        const bool sayName = announce && settings.indicator.mode == IndicatorMode::Name;
        if (sayName) {
            announceName(settings.indicator, currentEndpoint);
        }

        // begin(url, accept) — prefer MP3 where a server offers both.
        if (urlStream->begin(st.url.c_str(), "audio/mpeg, audio/aacp;q=0.9, audio/aac;q=0.9, */*;q=0.5")) {
            const char* contentType = urlStream->getReplyHeader(CONTENT_TYPE);
            const auto codec = StreamDecoder::codecFromContentType(contentType);
            Serial.printf("[HTTP] Stream open (%s%s).\n", contentType ? contentType : "no Content-Type",
                          codec == StreamDecoder::Codec::Unknown ? " — will detect the codec" : "");
            streamDecoder->setHint(codec);
            streamIsOpen = true;
            openUrl = st.url;
            settingsSaveLastStation(static_cast<uint8_t>(currentEndpoint));

            // Restart the decoder so no state from the previous station leaks
            // into the new one, and drop its first (possibly noisy) output.
            decodedStream->end();
            decodedStream->begin();
            decodedSkipBytes = A2DP_SAMPLE_RATE * 4 * DECODER_SKIP_MS / 1000;

            // Announcement + pause go into the FIFO first; the station queues behind.
            if (announce && !sayName) {
                playIndicator(settings.indicator, currentEndpoint + 1);
            }
            lastDataMs = millis();
            return true;
        }
        Serial.println("[HTTP] Failed — trying next station.");
        urlStream->end();
        currentEndpoint = (currentEndpoint + 1) % stationCount();
        server.handleClient();          // keep the panel responsive
        delay(500);
    }
    return false;
}

// Opens the current station, falling back through the list. If everything
// fails it reconnects WiFi once; if WiFi itself is gone it restarts (which
// ends in the setup portal if the network stays unreachable). Otherwise it
// waits STREAM_RETRY_MS and tries again — no restart loop on bad URLs, so
// the panel stays usable to fix them.
static void startStream() {
    const bool announce = announceNext;
    announceNext = false;
    closeStream();
    streamFailed = false;
    if (stationCount() == 0) {
        streamFailed = true;
        return;
    }
    if (currentEndpoint >= stationCount()) {
        currentEndpoint = 0;
    }
    if (openStream(announce)) {
        return;
    }
    Serial.println("[HTTP] All stations failed — reconnecting WiFi.");
    WiFi.disconnect(false, false);
    delay(200);
    if (!connectWiFi()) {
        Serial.println("[WiFi] Reconnect failed — restarting in 3 s.");
        delay(3000);
        ESP.restart();
    }
    if (openStream(announce)) {
        return;
    }
    Serial.printf("[HTTP] No station reachable — retrying in %lu s.\n",
                  static_cast<unsigned long>(STREAM_RETRY_MS / 1000));
    streamFailed = true;
    streamRetryAtMs = millis() + STREAM_RETRY_MS;
}

static void startSetupMode(bool requireAuth, bool idleTimeout) {
    setupMode = true;
    portalIdleTimeout = idleTimeout;
    Serial.printf("[SETUP] Join the WiFi \"%s\" to configure.\n", PORTAL_AP_SSID);
    WiFi.disconnect(true);
    WiFi.mode(WIFI_AP_STA);                 // STA part is needed for scanning
    WiFi.softAP(PORTAL_AP_SSID);
    delay(200);
    const IPAddress apIp = WiFi.softAPIP();
    Serial.printf("[SETUP] Panel: http://%s/\n", apIp.toString().c_str());

    dns.setErrorReplyCode(DNSReplyCode::NoError);
    dns.start(53, "*", apIp);               // every name resolves to us
    webUiBegin(server, requireAuth);
    lastPortalClientMs = millis();
}

// =============================================================================
//  Web panel hooks (app.h) — all called from the loop task
// =============================================================================
bool appIsSetupMode() { return setupMode; }

void appStatus(JsonObject o) {
    o["mode"]   = setupMode ? "setup" : "client";
    o["uptime"] = millis() / 1000;

    JsonObject w = o["wifi"].to<JsonObject>();
    w["ssid"]     = settings.wifiSsid;
    w["hostname"] = settings.hostname;
    w["apSsid"]   = PORTAL_AP_SSID;
    if (setupMode) {
        w["ip"] = WiFi.softAPIP().toString();
    } else {
        w["ip"]   = WiFi.localIP().toString();
        w["rssi"] = WiFi.RSSI();
    }

    const bool connected = speaker.isStarted() && speaker.is_connected();
    JsonObject b = o["bt"].to<JsonObject>();
    b["running"]   = speaker.isStarted();
    b["connected"] = connected;
    uint8_t active[ESP_BD_ADDR_LEN];
    const bool hasActive = speaker.rememberedBda(active);
    String activeName = hasActive ? btSavedName(active) : String();
    b["speaker"]   = activeName.isEmpty() ? settings.speakerName : activeName;
    b["address"]   = hasActive ? btAddressString(active) : String();
    JsonArray saved = b["saved"].to<JsonArray>();
    for (const SavedSpeaker& x : btSavedList()) {
        JsonObject e = saved.add<JsonObject>();
        e["name"]    = x.name;
        e["address"] = btAddressString(x.bda);
        e["active"]  = hasActive && memcmp(x.bda, active, ESP_BD_ADDR_LEN) == 0;
        e["volMode"] = btVolumeModeName(x.volMode);
    }
    b["pairing"]   = speaker.pairingSecondsLeft();
    b["volumeControl"] = !connected ? "" : speaker.softwareVolume() ? "software" : "speaker";
    b["pairingWith"] = speaker.pairingTarget();
    speaker.scanToJson(b["scan"].to<JsonArray>());
    speaker.seenToJson(b["seen"].to<JsonArray>());

    JsonObject s = o["stream"].to<JsonObject>();
    const bool valid = currentEndpoint < stationCount();
    s["index"]  = valid ? int(currentEndpoint) : -1;
    s["label"]  = valid ? settings.stations[currentEndpoint].label : String();
    s["title"]  = nowTitle;
    s["state"]  = setupMode     ? "off"
                : !connected    ? "waiting"
                : streamIsOpen  ? "playing"
                : streamFailed  ? "error"
                                : "connecting";
    const auto codec = streamIsOpen ? streamDecoder->activeCodec() : StreamDecoder::Codec::Unknown;
    s["codec"]  = StreamDecoder::codecName(codec);
    if (codec != StreamDecoder::Codec::Unknown) {
        s["rate"]     = speakerOut->sampleRate();
        s["channels"] = speakerOut->channels();
    }
    s["muted"]  = mediaMuted;
    const int vol = connected ? speaker.get_volume() : settings.volume;
    s["volume"] = mediaMuted ? int(preMuteVolume) : vol;

    JsonObject h = o["heap"].to<JsonObject>();
    h["internalFree"] = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    h["internalMin"]  = heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    h["largestBlock"] = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    h["psramFree"]    = ESP.getFreePsram();
}

static bool requireSpeaker(String& err) {
    if (setupMode) {
        err = "Not available in setup mode";
        return false;
    }
    if (!speaker.is_connected()) {
        err = "No speaker connected";
        return false;
    }
    return true;
}

bool appPlayStation(int index, String& err) {
    if (setupMode) { err = "Not available in setup mode"; return false; }
    if (index < 0 || size_t(index) >= stationCount()) { err = "No such station"; return false; }
    currentEndpoint = size_t(index);
    if (speaker.is_connected()) {
        streamFailed = false;
        requestStreamReopen(true);
    } else {
        settingsSaveLastStation(uint8_t(index));   // plays once a speaker connects
    }
    return true;
}

bool appStepStation(int delta, String& err) {
    if (stationCount() == 0) { err = "No stations"; return false; }
    const int n = int(stationCount());
    return appPlayStation(((int(currentEndpoint) + delta) % n + n) % n, err);
}

bool appSetVolume(int volume, String& err) {
    if (!requireSpeaker(err)) return false;
    if (volume < 0 || volume > 0x7F) { err = "Volume must be 0–127"; return false; }
    pendingUnmute = false;
    mediaMuted = false;
    speaker.set_volume(uint8_t(volume));
    return true;
}

bool appSetMuted(bool muted, String& err) {
    if (!requireSpeaker(err)) return false;
    if (muted) {
        muteNow();
    } else {
        pendingUnmute = false;
        mediaMuted = false;
        speaker.set_volume(restoreVolume());
    }
    return true;
}

bool appTestIndicator(const IndicatorSettings& s, String& err) {
    if (!requireSpeaker(err)) return false;
    if (s.mode == IndicatorMode::Off) { err = "Style is Off — nothing to play"; return false; }
    testIndicator = s;
    testPending = true;                 // played from loop() after the reply
    return true;
}

void appStationsChanged() {
    if (currentEndpoint >= stationCount()) {
        currentEndpoint = 0;
        settingsSaveLastStation(0);
    }
    // Reopen only if what's playing changed.
    if (streamIsOpen && openUrl != settings.stations[currentEndpoint].url) {
        requestStreamReopen(true);
    }
    streamFailed = false;
}

// Removes a speaker's pairing and its entry in the saved list.
static void deleteSpeaker(const uint8_t* bda) {
    uint8_t active[ESP_BD_ADDR_LEN];
    if (speaker.rememberedBda(active) && memcmp(active, bda, ESP_BD_ADDR_LEN) == 0) {
        settings.speakerName = "";
        settingsSaveSpeakerName();
    }
    settingsBtSavedRemove(bda);
    speaker.remove(bda);
}

static bool savedSpeakerArg(const String& address, uint8_t bda[ESP_BD_ADDR_LEN], String& err) {
    if (!speaker.isStarted())            { err = "Bluetooth is off in setup mode"; return false; }
    if (!parseBtAddress(address, bda))   { err = "Bad speaker address"; return false; }
    if (!btIsSaved(bda))                 { err = "Not a saved speaker"; return false; }
    return true;
}

bool appBtForget(String& err) {
    if (!speaker.isStarted()) { err = "Bluetooth is off in setup mode"; return false; }
    uint8_t bda[ESP_BD_ADDR_LEN];
    if (speaker.rememberedBda(bda)) deleteSpeaker(bda);
    return true;
}

bool appBtUse(const String& address, String& err) {
    uint8_t bda[ESP_BD_ADDR_LEN];
    if (!savedSpeakerArg(address, bda, err)) return false;
    const String name = btSavedName(bda);
    if (btIsBlocked(name.c_str(), bda)) { err = "This speaker is blocked"; return false; }
    speaker.select(bda);
    settings.speakerName = name;
    settingsSaveSpeakerName();
    return true;
}

bool appBtDelete(const String& address, String& err) {
    uint8_t bda[ESP_BD_ADDR_LEN];
    if (!savedSpeakerArg(address, bda, err)) return false;
    deleteSpeaker(bda);
    return true;
}

bool appBtVolumeMode(const String& address, const String& mode, String& err) {
    uint8_t bda[ESP_BD_ADDR_LEN];
    if (!savedSpeakerArg(address, bda, err)) return false;
    BtVolumeMode m;
    if (!parseBtVolumeMode(mode, m)) { err = "Volume mode must be auto, speaker or software"; return false; }
    settingsBtSavedSetVolumeMode(bda, m);
    speaker.refreshVolumeMode();
    return true;
}

bool appBtPair(String& err) {
    if (!speaker.isStarted()) { err = "Bluetooth is off in setup mode"; return false; }
    speaker.startPairing(BT_PAIR_WINDOW_MS);
    Serial.println("[BT] Scanning for speakers in pairing mode — pick one in the panel.");
    return true;
}

bool appBtPairWith(const String& address, String& err) {
    if (!speaker.isStarted())             { err = "Bluetooth is off in setup mode"; return false; }
    if (speaker.pairingSecondsLeft() == 0) { err = "The scan has ended — scan again"; return false; }
    uint8_t bda[ESP_BD_ADDR_LEN];
    if (!parseBtAddress(address, bda))    { err = "Bad speaker address"; return false; }
    if (!speaker.inScan(bda))             { err = "Speaker not found by this scan"; return false; }
    if (btIsBlocked(nullptr, bda))        { err = "This speaker is blocked"; return false; }
    speaker.pairWith(bda);
    return true;
}

bool appBtPairCancel(String& err) {
    if (!speaker.isStarted()) { err = "Bluetooth is off in setup mode"; return false; }
    speaker.cancelPairing();
    return true;
}

void appBtBlockedChanged() {
    String err;
    if (speaker.rememberedIsBlocked()) {
        Serial.println("[BT] Remembered speaker is now blocked.");
        appBtForget(err);
    }
    if (!speaker.isStarted()) return;
    for (const SavedSpeaker& x : btSavedList()) {
        if (btIsBlocked(x.name.c_str(), x.bda)) {
            Serial.printf("[BT] Saved speaker \"%s\" is now blocked.\n", x.name.c_str());
            deleteSpeaker(x.bda);
        }
    }
}

void appBtSettingsChanged() {
    speaker.applyLocalName(settings.btLocalName.c_str());
}

void appScheduleRestart(uint32_t delayMs) {
    restartPending = true;
    restartAtMs = millis() + delayMs;
}

void appFactoryReset() {
    Serial.println("[CFG] Factory reset.");
    for (const SavedSpeaker& x : btSavedList()) {
        speaker.remove(x.bda);          // drop every pairing
    }
    speaker.forget();
    settingsFactoryReset();
    Preferences bt;                     // A2DP library's remembered address
    if (bt.begin("connected_bda", false)) {
        bt.clear();
        bt.end();
    }
    appScheduleRestart(1500);
}

// =============================================================================
//  Arduino entry points
// =============================================================================
void setup() {
    // Internal RAM is scarce with WiFi + BT Classic running: send every
    // ordinary malloc/new of 256+ bytes (Bluedroid, decoder, Strings, JSON,
    // stream buffers) to PSRAM. WiFi, lwIP and task stacks explicitly ask
    // for internal RAM and keep what this frees — without it the TCP stack
    // starves and web requests stall for seconds (and the audio with them).
    heap_caps_malloc_extmem_enable(256);

    Serial.begin(115200);
    delay(300);
    Serial.println();
    Serial.println("=== ESP32-WROVER Webradio -> Bluetooth Speaker ===");

    // Verbose logging from the audio pipeline (Warning is a good default).
    AudioLogger::instance().begin(Serial, AudioLogger::Warning);
    createAudioPipeline();

    settingsBegin();
    currentEndpoint = settings.resumeLast ? settings.lastStation : settings.startStation;

    // WiFi before Bluetooth: in setup mode the access point gets the radio to
    // itself and Bluetooth stays off.
    pinMode(CONFIG_BUTTON_PIN, INPUT_PULLUP);
    if (digitalRead(CONFIG_BUTTON_PIN) == LOW) {
        Serial.println("[SETUP] BOOT button held — setup mode without panel password.");
        startSetupMode(false, false);
        return;
    }
    if (!connectWiFi()) {
        // With a saved network, time out and retry it later; without one,
        // wait for the user indefinitely.
        startSetupMode(true, !settings.wifiSsid.isEmpty());
        return;
    }

    if (MDNS.begin(settings.hostname.c_str())) {
        MDNS.addService("http", "tcp", 80);
        Serial.printf("[WEB] Panel: http://%s.local/  http://%s/\n",
                      settings.hostname.c_str(), WiFi.localIP().toString().c_str());
    }
    webUiBegin(server, true);

    startBluetooth();

    urlStream->setPowerSave(true);
    copier->setRetry(5000);
    copier->setRetryDelay(5);

    // Start the decoder pipeline before we copy URL bytes into it.
    if (!decodedStream->begin()) {
        Serial.println("[FATAL] Audio decoder stream failed to start.");
        delay(5000);
        ESP.restart();
    }

    // The web stream is opened in loop() once the speaker is connected.
}

void loop() {
    server.handleClient();

    if (restartPending && static_cast<int32_t>(millis() - restartAtMs) >= 0) {
        ESP.restart();
    }

    if (setupMode) {
        dns.processNextRequest();
        if (WiFi.softAPgetStationNum() > 0) {
            lastPortalClientMs = millis();
        } else if (portalIdleTimeout && millis() - lastPortalClientMs > PORTAL_IDLE_TIMEOUT_MS) {
            // Nobody came to configure: the saved network may just have been
            // down for a moment — restart and try it again.
            Serial.println("[SETUP] Idle timeout — restarting to retry saved WiFi.");
            ESP.restart();
        }
        delay(2);
        return;
    }

    uint8_t linkedBda[ESP_BD_ADDR_LEN];
    String linkedName;
    if (speaker.takeLinkedSpeaker(linkedBda, linkedName)) {
        rememberSpeaker(linkedBda, linkedName);
    }

    const bool speakerUp = speaker.is_connected();
    if (speakerUp != speakerWasUp) {
        speakerWasUp = speakerUp;
        onSpeakerLinkChanged(speakerUp);
    }

    if (!speakerUp) {
        // Idle: Bluetooth searches / accepts the speaker in the background.
        delay(10);
        return;
    }

    if (testPending) {
        testPending = false;
        if (testIndicator.mode == IndicatorMode::Name && currentEndpoint < stationCount()) {
            // Fetching the name needs the URL stream: pause the station meanwhile.
            closeStream();
            announceName(testIndicator, currentEndpoint);
            requestStreamReopen(false);
        } else {
            playIndicator(testIndicator, currentEndpoint + 1);
        }
    }

    if (reopenRequested) {
        reopenRequested = false;
        startStream();
    } else if (!streamIsOpen && streamFailed &&
               static_cast<int32_t>(millis() - streamRetryAtMs) >= 0) {
        startStream();
    }

    if (streamIsOpen) {
        // Pump bytes: HTTP -> MP3/AAC decoder -> A2DP.
        const size_t moved = copier->copy();

        if (moved > 0) {
            lastDataMs = millis();
        } else if (millis() - lastDataMs > STREAM_STALL_TIMEOUT_MS) {
            // Stream stalled — rotate to the next station and reopen.
            Serial.println("[HTTP] Stream stalled — rotating station.");
            currentEndpoint = (currentEndpoint + 1) % stationCount();
            announceNext = true;
            startStream();
        }
    } else {
        delay(10);
    }

    if (pendingUnmute && static_cast<int32_t>(millis() - pendingUnmuteAtMs) >= 0) {
        pendingUnmute = false;
        mediaMuted = false;
        speaker.set_volume(pendingUnmuteVolume);
        Serial.printf("[AVRC] Delayed unmute applied: %u.\n", pendingUnmuteVolume);
    }

    // Track remote AVRCP volume updates and persist the latest level.
    const int currentVolume = speaker.get_volume();
    if (mediaMuted && currentVolume > 0 && currentVolume <= 0x7F) {
        // Speaker-side volume change effectively unmuted playback.
        mediaMuted = false;
        preMuteVolume = static_cast<uint8_t>(currentVolume);
        pendingUnmute = false;
        Serial.printf("[AVRC] Volume key unmuted to %u.\n", preMuteVolume);
    }

    // 0 is not persisted: the radio would boot silent.
    if (!mediaMuted && currentVolume > 0 && currentVolume <= 0x7F) {
        settingsSaveVolume(static_cast<uint8_t>(currentVolume));
    }
}
