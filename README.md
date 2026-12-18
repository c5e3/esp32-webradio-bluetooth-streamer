# ESP32-WROVER Webradio → Bluetooth Speaker

A PlatformIO project that streams an MP3 or AAC webradio channel over
Wi-Fi/HTTP and retransmits the decoded audio to a Bluetooth speaker (A2DP
source).

## Hardware
- **ESP32-WROVER** module (must have PSRAM — 8 MB variant recommended)
- Any A2DP-capable Bluetooth speaker/headphones

## Configuration — web panel
Everything is configured in a web panel; nothing is hard-coded. The panel is
the same in both modes:

- **Normal mode:** `http://webradio.local/` (or the IP printed on the serial
  monitor).
- **Setup mode:** if no WiFi is saved or the saved one can't be joined, the
  radio opens the open access point **`Webradio-Setup`**. Join it and the panel
  pops up as a captive portal (or browse to `http://192.168.4.1/`). With a
  saved network, setup mode gives up after 5 idle minutes and retries it.
  Bluetooth is off in setup mode.
- **Hold BOOT while pressing reset** to force setup mode. This also skips the
  panel password, in case you forgot it.

| Section | What you can set |
|---|---|
| Player | current station + ICY title, prev/next, mute, volume, jump to any station |
| Stations | up to 40 MP3 or AAC/HE-AAC streams (http/https): add, rename, reorder, delete; start with the last-played or a fixed station |
| Announcement | how the station number is played before the music: beeps, long & short (long = 5), Morse digits, chime, rising scale, a spoken number (English voice, optionally "Station twelve"), or the spoken station name (online text-to-speech, any language); pitch, lengths, pause, level, waveform; preview on the speaker before saving |
| Bluetooth | saved speakers (up to 8): *Use*, *Delete*, volume mode per speaker; *Pair a new speaker* (scan and pick, 90 s), auto-pair on/off, minimum signal, the name the speaker shows, a blocklist of speakers never to pair with (by address or name; recently seen speakers can be blocked with one click) |
| WiFi | scan, network + password, hostname (mDNS); saving restarts |
| System | optional panel password (user `admin`), memory stats, restart, factory reset |

Small settings live in NVS; the station list is stored as `/stations.json` on
LittleFS (the `spiffs` partition, formatted automatically on first boot).

**Speaker pairing:** put the speaker into pairing mode close to the radio. With
auto-pair on, the radio pairs with it by itself whenever no speaker is
connected. *Pair a new speaker* instead scans for 90 s and lists the speakers it
finds; you pick which one to pair. Paired speakers are saved (up to 8) and
reconnect by themselves. *Use* picks which saved speaker the radio plays on —
the other saved speakers are turned away even if they try to connect — and
*Delete* removes a pairing. Speakers on the blocklist are ignored; blocking a
saved speaker forgets it, and a blocked speaker that connects by itself is
disconnected right away.

**Volume mode** (per saved speaker): *Auto* uses the speaker's own volume if it
supports Bluetooth (AVRCP) absolute volume, otherwise the radio scales the
audio; *Speaker* always sends the volume to the speaker; *Radio* always scales
the audio (for speakers whose volume can't be set over Bluetooth).

**Speaker buttons:** next/previous switch stations; play/pause and stop mute
and unmute (the stream keeps running).

## Build & flash
```powershell
pio run -t upload
pio device monitor
```

## Behaviour notes
- Uses `huge_app.csv` partition (~3 MB) — BT-Classic + Wi-Fi + MP3/AAC
  decoders + voice clips are too large for the default partition layout.
- Codec: taken from the stream's `Content-Type` (`audio/mpeg` → MP3,
  `audio/aac`, `audio/aacp`, … → AAC); without a usable one, the first bytes
  are checked for AAC (ADTS) frames, otherwise MP3 is assumed. AAC must be
  ADTS (what Icecast/Shoutcast send); MP4/M4A containers and HLS (`.m3u8`)
  are not supported. Streams that aren't 44.1 kHz stereo (e.g. 48 kHz AAC,
  mono) are converted for the speaker; the panel shows codec and rate.
- The web stream is only open while a speaker is connected.
- If the HTTP stream stalls for >8 s, the next station is tried automatically.
- If every station fails, the radio reconnects WiFi and tries once more; if
  still no station is reachable it retries every 15 s (no restart loop), so a
  bad URL can be fixed in the panel. If WiFi can't be rejoined it restarts,
  which falls back to setup mode if the network stays away.
- Wi-Fi runs in minimum modem power-save (`WIFI_PS_MIN_MODEM`), which the
  ESP32 requires while Bluetooth is active.

## Spoken station numbers
The recorded numbers (0–40 plus "Station") are in `src/voice_clips.cpp`,
generated on Windows from an installed speech voice:

```powershell
python tools/make_voice_clips.py
```

The script calls `tools/tts_to_wav.ps1` (Windows PowerShell) to speak the
clips. It needs `ffmpeg` on the PATH and the voice named in `LANGUAGE` at the top of
the script (default *Microsoft Zira*; any OneCore voice from *Settings → Time &
Language → Speech* or desktop SAPI voice works — change `prefix` too when
switching language). Clips are stored as 16 kHz 4-bit IMA ADPCM, about 200 KB.
Numbers above 40 are spoken digit by digit.

## Spoken station names
The *Spoken name* announcement style reads the station's name from the list.
Names are edited at runtime, so they can't be pre-recorded: before opening the
station the radio fetches an MP3 of the name from Google Translate's
text-to-speech endpoint (`translate.google.com/translate_tts`, language set in
the panel, e.g. `en`, `de`, `fr`) and plays it through the normal MP3 decoder.
This sends the station names to Google and relies on an unofficial endpoint;
if the request fails, the station number is spoken instead. The preview
button briefly stops the current station to fetch the name, then reopens it.

## HTTPS
Stations can be `http://` or `https://` URLs; for HTTPS the radio negotiates
TLS itself. TLS adds ~40 KB heap and some CPU load; the WROVER's PSRAM handles
this fine.

## Third-party libraries
Fetched by PlatformIO at build time (see `platformio.ini`); each keeps its own
license:

- [arduino-audio-tools](https://github.com/pschatzmann/arduino-audio-tools) (GPL-3.0)
- [ESP32-A2DP](https://github.com/pschatzmann/ESP32-A2DP) (Apache-2.0)
- [arduino-libhelix](https://github.com/pschatzmann/arduino-libhelix) (RPSL/RCSL, Helix MP3/AAC decoder)
- [ArduinoJson](https://github.com/bblanchon/ArduinoJson) (MIT)
