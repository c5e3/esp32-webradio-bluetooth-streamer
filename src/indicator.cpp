#include "indicator.h"

#include <math.h>

#include "voice.h"

namespace {

class Synth {
public:
    Synth(const IndicatorSettings& s, uint32_t rate, PcmSink sink)
        : wave(s.wave), rate(rate), sink(sink),
          amplitude(32767.0f * s.levelPct / 100.0f) {}

    // Plain tone with 5 ms fade in/out (no clicks).
    void tone(float freq, uint32_t ms) { render(freq, ms, false); }

    // Bell: fast attack, exponential decay, plus an inharmonic partial.
    void bell(float freq, uint32_t ms) { render(freq, ms, true); }

    // Recorded clip (IMA ADPCM), resampled to the output rate by linear
    // interpolation. Clips are normalized to -1 dBFS, which sounds quieter
    // than a tone of the same peak, hence the extra gain at the same level.
    void speak(const VoiceClip& clip, uint32_t clipRate) {
        static constexpr float VOICE_GAIN = 2.2f;
        const float gain = min(VOICE_GAIN * amplitude / 32767.0f, 3.0f);
        const uint32_t step = uint32_t((uint64_t(clipRate) << 16) / rate);   // 16.16
        AdpcmState st;
        int32_t prev = 0, cur = 0;
        uint32_t frac = 0;
        for (uint32_t i = 0; i < clip.samples && alive; ++i) {
            const uint8_t byte = clip.adpcm[i >> 1];
            prev = cur;
            cur = st.decode((i & 1) ? (byte >> 4) : (byte & 0x0F));
            for (; frac < 0x10000 && alive; frac += step) {
                const float v = prev + float(cur - prev) * frac / 65536.0f;
                put(int16_t(constrain(v * gain, -32767.0f, 32767.0f)));
            }
            frac -= 0x10000;
        }
    }

    void silence(uint32_t ms) {
        const uint32_t frames = rate * ms / 1000;
        for (uint32_t i = 0; i < frames && alive; ++i) put(0);
    }

    void finish() { flush(); }

private:
    struct AdpcmState {
        int32_t pred  = 0;
        int     index = 0;
        int32_t decode(uint8_t code) {
            static const int16_t STEPS[89] = {
                7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45,
                50, 55, 60, 66, 73, 80, 88, 97, 107, 118, 130, 143, 157, 173, 190, 209, 230,
                253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796, 876, 963,
                1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327,
                3660, 4026, 4428, 4871, 5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442,
                11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794,
                32767};
            static const int8_t ADJUST[8] = {-1, -1, -1, -1, 2, 4, 6, 8};
            const int32_t step = STEPS[index];
            int32_t delta = step >> 3;
            if (code & 4) delta += step;
            if (code & 2) delta += step >> 1;
            if (code & 1) delta += step >> 2;
            pred = constrain((code & 8) ? pred - delta : pred + delta, -32768, 32767);
            index = constrain(index + ADJUST[code & 7], 0, 88);
            return pred;
        }
    };

    static constexpr size_t CHUNK_FRAMES = 256;

    Waveform wave;
    uint32_t rate;
    PcmSink  sink;
    float    amplitude;
    int16_t  buf[CHUNK_FRAMES * 2];
    size_t   used  = 0;
    bool     alive = true;

    float osc(float phase) const {           // phase in [0, 1)
        switch (wave) {
            case Waveform::Triangle: return 4.0f * fabsf(phase - 0.5f) - 1.0f;
            case Waveform::Square:   return (phase < 0.5f ? 1.0f : -1.0f) * 0.6f;  // equal loudness-ish
            default:                 return sinf(2.0f * PI * phase);
        }
    }

    void render(float freq, uint32_t ms, bool isBell) {
        const uint32_t frames = rate * ms / 1000;
        const uint32_t ramp   = rate * 5 / 1000;
        const float    step   = freq / rate;
        const float    step2  = freq * 2.76f / rate;   // bell partial
        float phase = 0.0f, phase2 = 0.0f;
        for (uint32_t i = 0; i < frames && alive; ++i) {
            float env;
            float v = osc(phase);
            if (isBell) {
                const float t = float(i) / frames;
                const float attack = (i < rate / 500) ? float(i) / (rate / 500) : 1.0f;  // 2 ms
                env = attack * expf(-5.0f * t) * (1.0f - t);   // reaches 0 at the end
                v = 0.75f * v + 0.25f * sinf(2.0f * PI * phase2) * expf(-4.0f * t);
            } else {
                env = 1.0f;
                if (i < ramp)               env = float(i) / ramp;
                else if (frames - i < ramp) env = float(frames - i) / ramp;
            }
            put(int16_t(amplitude * env * v));
            phase += step;   if (phase >= 1.0f) phase -= 1.0f;
            phase2 += step2; if (phase2 >= 1.0f) phase2 -= 1.0f;
        }
    }

    void put(int16_t v) {
        buf[2 * used] = buf[2 * used + 1] = v;
        if (++used == CHUNK_FRAMES) flush();
    }

    void flush() {
        if (used > 0 && alive) {
            alive = sink(reinterpret_cast<const uint8_t*>(buf), used * 4);
        }
        used = 0;
    }
};

// Morse patterns for digits 0..9.
const char* const MORSE_DIGITS[] = {"-----", ".----", "..---", "...--", "....-",
                                    ".....", "-....", "--...", "---..", "----."};

// "Station 12", or digit by digit beyond the recorded numbers.
void speakNumber(Synth& syn, const IndicatorSettings& s, uint16_t number) {
    const VoiceBank& bank = VOICE;
    if (s.sayPrefix) {
        syn.speak(bank.prefix, bank.sampleRate);
        syn.silence(70);
    }
    if (number < bank.numberCount) {
        syn.speak(bank.numbers[number], bank.sampleRate);
        return;
    }
    const String digits(number);
    for (size_t d = 0; d < digits.length(); ++d) {
        if (d) syn.silence(40);
        syn.speak(bank.numbers[digits[d] - '0'], bank.sampleRate);
    }
}

// Major scale steps in semitones.
const uint8_t MAJOR_SCALE[] = {0, 2, 4, 5, 7, 9, 11};

}  // namespace

void renderIndicator(const IndicatorSettings& s, uint16_t number,
                     uint32_t sampleRate, PcmSink sink) {
    if (s.mode == IndicatorMode::Off || number == 0) {
        return;
    }
    number = min<uint16_t>(number, 99);
    Synth syn(s, sampleRate, sink);
    const float f = s.freqHz;

    switch (s.mode) {
        case IndicatorMode::Beeps:
            for (uint16_t i = 0; i < number; ++i) {
                if (i) syn.silence(s.gapMs);
                syn.tone(f, s.toneMs);
            }
            break;

        case IndicatorMode::LongShort: {
            // Long, lower beep = 5, short beep = 1  (7 = long + short + short).
            const uint16_t fives = number / 5, ones = number % 5;
            for (uint16_t i = 0; i < fives; ++i) {
                if (i) syn.silence(s.gapMs);
                syn.tone(f * 0.75f, s.toneMs * 4);
            }
            if (fives && ones) syn.silence(s.gapMs * 3);
            for (uint16_t i = 0; i < ones; ++i) {
                if (i) syn.silence(s.gapMs);
                syn.tone(f, s.toneMs);
            }
            break;
        }

        case IndicatorMode::Morse: {
            // tone length = one Morse unit (dot).
            const String digits(number);
            for (size_t d = 0; d < digits.length(); ++d) {
                if (d) syn.silence(s.toneMs * 3);             // between characters
                const char* code = MORSE_DIGITS[digits[d] - '0'];
                for (size_t k = 0; code[k]; ++k) {
                    if (k) syn.silence(s.toneMs);             // within a character
                    syn.tone(f, code[k] == '-' ? s.toneMs * 3 : s.toneMs);
                }
            }
            break;
        }

        case IndicatorMode::Chime:
            for (uint16_t i = 0; i < number; ++i) {
                if (i) syn.silence(s.gapMs);
                syn.bell(f, s.toneMs);
            }
            break;

        case IndicatorMode::Scale:
            // Each step one note higher: the pitch you end on tells the number.
            for (uint16_t i = 0; i < number; ++i) {
                if (i) syn.silence(s.gapMs);
                // Wraps after 3 octaves so high numbers stay audible.
                const int semis = 12 * ((i / 7) % 3) + MAJOR_SCALE[i % 7];
                syn.tone(f * powf(2.0f, semis / 12.0f), s.toneMs);
            }
            break;

        case IndicatorMode::Voice:
        case IndicatorMode::Name:       // fallback when the name could not be fetched
            speakNumber(syn, s, number);
            break;

        default:
            break;
    }
    syn.silence(s.pauseMs);
    syn.finish();
}
