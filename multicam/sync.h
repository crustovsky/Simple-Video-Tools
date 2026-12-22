// Audio sync: where one recording sits on another's timeline.
//
// Deterministic signal processing, two stages on mono 8 kHz audio:
//   coarse: cross-correlate onset envelopes (100 Hz) over the full range;
//   fine:   GCC-PHAT in short windows spread across the overlap, then a
//           robust line through the per-window lags, which gives the
//           offset and the clock-rate difference in one go.
// The coarse stage only locates; confidence comes from the fine stage.
// Windows are short (about 8 s) on purpose: a 50 ppm clock difference
// already smears a 30 s window's peak by 12 samples.

#pragma once

#include <atomic>
#include <string>
#include <vector>

namespace audiosync {

inline constexpr int SAMPLE_RATE = 8000;

// Below this a source is flagged for a manual check. See
// Alignment::confidence for what the number is.
inline constexpr double MIN_CONFIDENCE = 3.0;

struct Alignment {
    // other_time = (ref_time - offset) * rate, all in seconds.
    double offset = 0.0;
    double rate = 1.0;
    // How sure the match is, from how many fine windows put the lag in
    // the same place (within 10 ms of one line): -log10 of the chance
    // that unrelated audio would agree that well, so 3 is one in a
    // thousand, capped at 99. Not how far each window's peak stands
    // out: in a hall the reflections are nearly as tall as the direct
    // sound and that ratio sits near 1 on a perfectly good match.
    // A clip too short for three windows cannot show agreement and
    // falls back to that ratio (peak / next-best, median). 0 when
    // there was nothing to correlate.
    double confidence = 0.0;
    int windows = 0;  // fine windows that agreed; 0: the offset is coarse
};

// Mono float samples at SAMPLE_RATE. Sample 0 is the file's start time,
// so an audio stream that starts late comes back padded with silence.
// Throws std::runtime_error on failure or when *cancel fires.
std::vector<float> decode_audio(const std::string &path, double start_time,
                                const std::atomic<bool> *cancel = nullptr);

// Locate `other` on `ref`'s timeline. The rate is only fitted when six
// or more agreeing windows span at least a minute and it comes out
// within 500 ppm; otherwise it is 1.
Alignment align(const std::vector<float> &ref,
                const std::vector<float> &other,
                const std::atomic<bool> *cancel = nullptr);

// As align(), for a clip known to start within `slack` seconds of
// `expected` on ref's timeline (from the devices' own clocks, say). A
// clip of a few seconds has too little sound to be found in a whole
// event, where some chance match always scores higher; in a window of
// seconds the true place wins. The result's confidence is still only
// what the audio shows, so a short clip stays flagged.
Alignment align_near(const std::vector<float> &ref,
                     const std::vector<float> &other, double expected,
                     double slack,
                     const std::atomic<bool> *cancel = nullptr);

}  // namespace audiosync
