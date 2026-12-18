// =============================================================================
//  Station announcement ("index indicator")
//  Synthesizes the station number as 16-bit stereo PCM, in one of several
//  styles (beeps, long/short, Morse, chime, rising scale, spoken number).
//  The spoken station name (IndicatorMode::Name) is fetched online by
//  main.cpp; here it falls back to the spoken number.
// =============================================================================
#pragma once

#include "settings.h"

// Receives PCM chunks; return false to abort (e.g. speaker gone).
using PcmSink = bool (*)(const uint8_t* data, size_t bytes);

// Renders the announcement for `number` (1-based) followed by the configured
// pause. Does nothing in IndicatorMode::Off.
void renderIndicator(const IndicatorSettings& s, uint16_t number,
                     uint32_t sampleRate, PcmSink sink);
