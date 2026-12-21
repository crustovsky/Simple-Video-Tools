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

// Below this a source is flagged for a manual check, and a single window
// is left out of the fit. On synthetic audio unrelated material scores
// about 1 and a match 15 or more; a reverberant hall will sit lower, so
// revisit this against real recordings.
inline constexpr double MIN_CONFIDENCE = 3.0;

struct Alignment {
    // other_time = (ref_time - offset) * rate, all in seconds.
    double offset = 0.0;
    double rate = 1.0;
    // Peak / next-best peak of the fine windows: the median of those
    // that matched when a quarter or more did, else of all of them. 0
    // when there was nothing to correlate.
    double confidence = 0.0;
    int windows = 0;  // fine windows used; 0 means the offset is coarse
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

}  // namespace audiosync
