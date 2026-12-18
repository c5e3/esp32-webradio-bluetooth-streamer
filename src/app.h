// =============================================================================
//  Actions and status the web panel needs from the main program (main.cpp).
//  All of these are called from the loop task (WebServer::handleClient).
//  Functions returning bool put a user-facing message into `err` on failure.
// =============================================================================
#pragma once

#include <ArduinoJson.h>
#include "settings.h"

bool appIsSetupMode();                       // access-point / captive-portal mode
void appStatus(JsonObject out);

bool appPlayStation(int index, String& err); // 0-based
bool appStepStation(int delta, String& err);
bool appSetVolume(int volume, String& err);  // 0..127
bool appSetMuted(bool muted, String& err);
bool appTestIndicator(const IndicatorSettings& s, String& err);
void appStationsChanged();

bool appBtForget(String& err);               // deletes the speaker in use
bool appBtPair(String& err);                 // scan for speakers in pairing mode (current one stays saved)
bool appBtPairWith(const String& address, String& err); // pair one found by the scan
bool appBtPairCancel(String& err);           // end the scan, back to the previous speaker
bool appBtUse(const String& address, String& err);     // switch to a saved speaker
bool appBtDelete(const String& address, String& err);  // unpair a saved speaker
bool appBtVolumeMode(const String& address, const String& mode, String& err);  // auto/speaker/software
void appBtSettingsChanged();
void appBtBlockedChanged();                  // deletes saved speakers that are now blocked

void appScheduleRestart(uint32_t delayMs);
void appFactoryReset();
