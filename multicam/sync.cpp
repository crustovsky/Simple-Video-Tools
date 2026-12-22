#include "sync.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <stdexcept>

#include "fft.h"
#include "paths.h"
#include "subprocess.h"

namespace audiosync {

namespace {

constexpr int ENVELOPE_HOP = SAMPLE_RATE / 100;  // 100 Hz envelope
constexpr long WINDOW = 1 << 16;      // 8.2 s of audio
constexpr long MIN_WINDOW = 1 << 13;  // 1 s: the least a short clip gets
constexpr int SEARCH = SAMPLE_RATE / 2;          // fine search, +-0.5 s
constexpr int MAX_WINDOWS = 100;
constexpr double MIN_RATE_SPAN = 60.0;  // seconds between first/last window
// A clock-speed fit needs enough agreeing windows that one locked on an
// echo cannot tilt the line, and must come out as a clock could: device
// clocks differ by tens of ppm, so anything far beyond that is a bad fit.
constexpr size_t MIN_RATE_WINDOWS = 6;
constexpr double MAX_RATE_ERROR = 500e-6;
// Windows whose lags sit this close to one line agree with each other.
// Wide enough for a hall (reflections and a camera that moves shift a
// window's peak by a few milliseconds), narrow enough that windows of
// unrelated audio, whose peaks fall anywhere in the search, rarely do:
// one lands inside by chance with probability AGREE_CHANCE.
constexpr double AGREE = 0.010;  // seconds either side
constexpr double AGREE_CHANCE =
    (2.0 * AGREE * SAMPLE_RATE + 1.0) / (2.0 * SEARCH + 1.0);
// Fewer windows than this cannot show agreement; a clip that short is
// judged by how far its peaks stand out instead.
constexpr size_t MIN_AGREE_WINDOWS = 3;
constexpr double MAX_CONFIDENCE = 99.0;

void check(const std::atomic<bool> *cancel) {
    if (cancel && cancel->load())
        throw std::runtime_error("sync cancelled");
}

// Onset strength: the rise in RMS level from one 10 ms hop to the next,
// mean removed. Sharp in time and indifferent to each microphone's gain
// and tone, which is what makes the coarse peak stand out.
std::vector<double> envelope(const std::vector<float> &pcm) {
    const size_t n = pcm.size() / ENVELOPE_HOP;
    std::vector<double> env(n, 0.0);
    double prev = 0.0, mean = 0.0;
    for (size_t i = 0; i < n; i++) {
        double sum = 0.0;
        for (int k = 0; k < ENVELOPE_HOP; k++) {
            const double s = pcm[i * ENVELOPE_HOP + k];
            sum += s * s;
        }
        const double rms = std::sqrt(sum / ENVELOPE_HOP);
        // The first hop has nothing before it: counting it as a rise
        // from silence would give every file an onset at its start,
        // and two such onsets line up.
        env[i] = i ? std::max(0.0, rms - prev) : 0.0;
        prev = rms;
        mean += env[i];
    }
    if (n)
        mean /= static_cast<double>(n);
    for (double &e : env)
        e -= mean;
    return env;
}

// Cross-correlation r[k] = sum a[i + k] * b[i], optionally PHAT-weighted
// (magnitudes flattened so only phase, that is timing, counts). Returned
// circular with size n: lag k >= 0 at [k], lag -k at [n - k].
template <typename A, typename B>
std::vector<double> correlate(const A *a, size_t na, const B *b, size_t nb,
                              bool phat) {
    const size_t n = fft::next_pow2(na + nb);
    std::vector<fft::Complex> fa(n), fb(n);
    for (size_t i = 0; i < na; i++)
        fa[i] = a[i];
    for (size_t i = 0; i < nb; i++)
        fb[i] = b[i];
    fft::transform(fa, false);
    fft::transform(fb, false);
    for (size_t i = 0; i < n; i++) {
        fa[i] *= std::conj(fb[i]);
        if (phat) {
            const double mag = std::abs(fa[i]);
            fa[i] = mag > 1e-12 ? fa[i] / mag : 0.0;
        }
    }
    fft::transform(fa, true);
    std::vector<double> r(n);
    for (size_t i = 0; i < n; i++)
        r[i] = fa[i].real();
    return r;
}

struct Peak {
    long lag = 0;
    double score = 0.0;  // peak over the best value outside `guard`
    double fraction = 0.0;  // sub-sample correction, -0.5..0.5
};

// Highest value among lags lo..hi of a circular correlation.
Peak find_peak(const std::vector<double> &r, long lo, long hi, long guard) {
    const long n = static_cast<long>(r.size());
    auto at = [&](long lag) { return r[((lag % n) + n) % n]; };
    Peak p;
    double best = 0.0;
    bool found = false;
    for (long lag = lo; lag <= hi; lag++)
        if (!found || at(lag) > best) {
            best = at(lag);
            p.lag = lag;
            found = true;
        }
    if (!found || best <= 0.0)
        return p;
    double second = 0.0;
    for (long lag = lo; lag <= hi; lag++)
        if (std::abs(lag - p.lag) > guard)
            second = std::max(second, at(lag));
    p.score = second > 0.0 ? best / second : 0.0;
    // Parabola through the peak and its two neighbours.
    const double l = at(p.lag - 1), c = best, rr = at(p.lag + 1);
    const double denom = l - 2 * c + rr;
    if (denom < 0.0)
        p.fraction = std::clamp(0.5 * (l - rr) / denom, -0.5, 0.5);
    return p;
}

double median(std::vector<double> v) {
    std::sort(v.begin(), v.end());
    const size_t n = v.size();
    return n % 2 ? v[n / 2] : 0.5 * (v[n / 2 - 1] + v[n / 2]);
}

struct WindowLag {
    double at;     // window centre in other's time, seconds
    double lag;    // ref_time - other_time there, seconds
    double score;  // how far the peak stands out (peak / next best)
};

// The GCC-PHAT peak of every window spread across the part of `other`
// that overlaps `ref`, each searched +-0.5 s around the lag the line
// a + b * at (seconds) predicts there. Every window is returned, matched
// or not: which of them to believe is decided by their agreement.
std::vector<WindowLag> window_lags(const std::vector<float> &ref,
                                   const std::vector<float> &other,
                                   long coarse, double a, double b,
                                   const std::atomic<bool> *cancel) {
    // other[i] pairs with ref[i + coarse]; keep the search inside ref.
    const long nref = static_cast<long>(ref.size());
    const long first = std::max(0L, SEARCH - coarse);
    const long end = std::min(static_cast<long>(other.size()),
                              nref - SEARCH - coarse);
    std::vector<WindowLag> lags;
    // A clip shorter than a full window gets the biggest one that fits.
    long window = WINDOW;
    while (window > end - first && window > MIN_WINDOW)
        window /= 2;
    const long last = end - window;
    if (last < first)
        return lags;
    const int count = std::clamp(
        static_cast<int>((last - first) / window) + 1, 1, MAX_WINDOWS);
    for (int w = 0; w < count; w++) {
        check(cancel);
        const long start =
            count == 1 ? (first + last) / 2
                       : first + (last - first) * w / (count - 1);
        const double at =
            (static_cast<double>(start) + window / 2.0) / SAMPLE_RATE;
        const long centre = std::lround((a + b * at) * SAMPLE_RATE);
        const long ref_start = start + centre - SEARCH;
        if (ref_start < 0 || ref_start + window + 2 * SEARCH > nref)
            continue;  // drifted off the end of the reference
        const std::vector<double> r =
            correlate(ref.data() + ref_start, window + 2 * SEARCH,
                      other.data() + start, window, true);
        // Lag SEARCH in this correlation means "exactly the centre".
        const Peak p = find_peak(r, 0, 2 * SEARCH, 8);
        if (p.score <= 0.0)
            continue;  // nothing there at all (silence)
        lags.push_back({at,
                        (static_cast<double>(centre - SEARCH + p.lag) +
                         p.fraction) /
                            SAMPLE_RATE,
                        p.score});
    }
    return lags;
}

// -log10 of the chance that `agree` or more of `n` unrelated windows
// would fall inside the band: 3 is one in a thousand.
double agreement_confidence(size_t agree, size_t n) {
    if (agree == 0)
        return MAX_CONFIDENCE;  // "zero or more" is certain; not reached
    double tail = 0.0;
    for (size_t i = agree; i <= n; i++)
        tail += std::exp(std::lgamma(n + 1.0) - std::lgamma(i + 1.0) -
                         std::lgamma(n - i + 1.0) +
                         i * std::log(AGREE_CHANCE) +
                         (n - i) * std::log(1.0 - AGREE_CHANCE));
    return tail > 0.0 ? std::min(MAX_CONFIDENCE, -std::log10(tail))
                      : MAX_CONFIDENCE;
}

struct Consensus {
    std::vector<WindowLag> windows;  // those that agree
    double confidence = 0.0;
};

// The largest set of windows whose lags lie on one line a clock could
// produce. In a reverberant hall no single window's peak stands out
// (the reflections are nearly as tall as the direct sound), but the
// windows of a real match still put it in the same place, and windows
// of unrelated audio do not.
Consensus consensus(const std::vector<WindowLag> &lags) {
    Consensus best;
    const size_t n = lags.size();
    auto consider = [&](double a, double b, size_t fixed) {
        std::vector<WindowLag> in;
        for (const WindowLag &l : lags)
            if (std::abs(l.lag - (a + b * l.at)) <= AGREE)
                in.push_back(l);
        // The windows that defined the line agree with it by
        // construction and prove nothing.
        const double confidence =
            in.size() > fixed
                ? agreement_confidence(in.size() - fixed, n - fixed)
                : 0.0;
        if (confidence > best.confidence ||
            (confidence == best.confidence &&
             in.size() > best.windows.size())) {
            best.confidence = confidence;
            best.windows = std::move(in);
        }
    };
    for (size_t i = 0; i < n; i++)
        consider(lags[i].lag, 0.0, 1);  // clocks in step
    for (size_t i = 0; i < n; i++)
        for (size_t j = i + 1; j < n; j++) {
            const double dt = lags[j].at - lags[i].at;
            if (dt < MIN_RATE_SPAN / 2)
                continue;
            const double b = (lags[j].lag - lags[i].lag) / dt;
            if (std::abs(b) <= MAX_RATE_ERROR)
                consider(lags[i].lag - b * lags[i].at, b, 2);
        }
    return best;
}

// Theil-Sen line through the window lags: lag = a + b * at. The median
// of pairwise slopes shrugs off the odd window that locked onto an echo.
void fit_line(const std::vector<WindowLag> &lags, double &a, double &b) {
    b = 0.0;
    if (lags.size() >= MIN_RATE_WINDOWS &&
        lags.back().at - lags.front().at >= MIN_RATE_SPAN) {
        std::vector<double> slopes;
        for (size_t i = 0; i < lags.size(); i++)
            for (size_t j = i + 1; j < lags.size(); j++)
                if (lags[j].at - lags[i].at >= MIN_RATE_SPAN / 2)
                    slopes.push_back((lags[j].lag - lags[i].lag) /
                                     (lags[j].at - lags[i].at));
        if (!slopes.empty())
            b = median(std::move(slopes));
        if (std::abs(b) > MAX_RATE_ERROR)
            b = 0.0;  // no clock is that far off: keep the offset only
    }
    std::vector<double> rest;
    for (const WindowLag &l : lags)
        rest.push_back(l.lag - b * l.at);
    a = median(std::move(rest));
}

}  // namespace

std::vector<float> decode_audio(const std::string &path, double start_time,
                                const std::atomic<bool> *cancel) {
    std::vector<float> pcm;
    std::string pending;
    auto on_data = [&](std::string_view chunk) {
        pending.append(chunk);
        const size_t n = pending.size() / sizeof(float);
        const size_t old = pcm.size();
        pcm.resize(old + n);
        std::memcpy(pcm.data() + old, pending.data(), n * sizeof(float));
        pending.erase(0, n * sizeof(float));
    };
    // first_pts pins sample 0 to the file's start time: raw PCM carries
    // no timestamps, so a late-starting audio stream would otherwise
    // read as early by its delay.
    const long first_pts = std::lround(start_time * SAMPLE_RATE);
    bool cancelled = false;
    subprocess::RunResult r = subprocess::run_sink(
        {paths::binary_path("ffmpeg"), "-v", "error", "-i", path, "-map",
         "0:a:0", "-af",
         "aresample=" + std::to_string(SAMPLE_RATE) +
             ":async=1:first_pts=" + std::to_string(first_pts),
         "-ac", "1", "-f", "f32le", "-"},
        on_data, cancel, &cancelled);
    if (cancelled)
        throw std::runtime_error("sync cancelled");
    if (r.status != 0)
        throw std::runtime_error("Audio decode failed for " + path + ":\n" +
                                 r.err);
    return pcm;
}

namespace {

// The fine stage: offset, rate and confidence from windows searched
// around `lag` (samples), which some coarser search has found.
Alignment refine(const std::vector<float> &ref,
                 const std::vector<float> &other, long lag,
                 const std::atomic<bool> *cancel) {
    Alignment result;
    result.offset = static_cast<double>(lag) / SAMPLE_RATE;
    const double coarse_s = result.offset;

    std::vector<WindowLag> lags =
        window_lags(ref, other, lag, coarse_s, 0.0, cancel);
    if (lags.empty())
        return result;
    if (lags.size() < MIN_AGREE_WINDOWS) {
        // Too few windows to agree with each other: believe the ones
        // whose peak stands out, as far as it does.
        std::vector<double> scores;
        std::vector<WindowLag> good;
        for (const WindowLag &l : lags) {
            scores.push_back(l.score);
            if (l.score >= MIN_CONFIDENCE)
                good.push_back(l);
        }
        result.confidence = median(std::move(scores));
        if (good.empty())
            return result;
        double a = 0.0, b = 0.0;
        fit_line(good, a, b);
        result.offset = a;
        result.windows = static_cast<int>(good.size());
        return result;
    }
    Consensus found = consensus(lags);
    double a = coarse_s, b = 0.0;
    if (found.windows.size() >= 2)
        fit_line(found.windows, a, b);
    // Clocks that drift apart by more than the search reaches leave the
    // far windows outside it: look again along the line found so far.
    const double reach = 0.5 * SEARCH / SAMPLE_RATE;
    if (found.confidence >= MIN_CONFIDENCE &&
        (std::abs(a + b * lags.front().at - coarse_s) > reach ||
         std::abs(a + b * lags.back().at - coarse_s) > reach)) {
        lags = window_lags(ref, other, lag, a, b, cancel);
        Consensus again = consensus(lags);
        if (again.confidence >= found.confidence) {
            found = std::move(again);
            fit_line(found.windows, a, b);
        }
    }
    result.confidence = found.confidence;
    if (found.confidence < MIN_CONFIDENCE)
        return result;  // the coarse offset, flagged
    // ref_time = other_time * (1 + b) + a.
    result.offset = a;
    result.rate = 1.0 / (1.0 + b);
    result.windows = static_cast<int>(found.windows.size());
    return result;
}

}  // namespace

Alignment align(const std::vector<float> &ref,
                const std::vector<float> &other,
                const std::atomic<bool> *cancel) {
    Alignment result;
    const std::vector<double> eref = envelope(ref), eother = envelope(other);
    if (eref.empty() || eother.empty())
        return result;
    check(cancel);
    const std::vector<double> r = correlate(
        eref.data(), eref.size(), eother.data(), eother.size(), false);
    check(cancel);
    // Every lag at which the two overlap at all; 1 s of guard around the
    // peak when looking for the runner-up.
    const Peak coarse =
        find_peak(r, -static_cast<long>(eother.size()) + 1,
                  static_cast<long>(eref.size()) - 1, 100);
    if (coarse.score <= 0.0)
        return result;
    // The coarse peak only says where to look: two recordings that both
    // start with a click line up on it. Confidence is the fine stage's.
    return refine(ref, other, coarse.lag * ENVELOPE_HOP, cancel);
}

Alignment align_near(const std::vector<float> &ref,
                     const std::vector<float> &other, double expected,
                     double slack, const std::atomic<bool> *cancel) {
    // With only a few seconds either side to search, the audio itself
    // can be correlated (the envelope is for searching whole events):
    // the start of the clip against the stretch of the reference it
    // must lie in.
    const long n = std::min(static_cast<long>(other.size()), 1L << 18);
    const long reach = std::lround(slack * SAMPLE_RATE);
    const long want = std::lround(expected * SAMPLE_RATE) - reach;
    const long from = std::max(0L, want);
    const long to = std::min(static_cast<long>(ref.size()),
                             want + n + 2 * reach);
    if (n < MIN_WINDOW || to - from < n)
        return {};
    check(cancel);
    const std::vector<double> r = correlate(
        ref.data() + from, static_cast<size_t>(to - from), other.data(),
        static_cast<size_t>(n), true);
    const Peak p = find_peak(r, 0, to - from - n, 8);
    if (p.score <= 0.0)
        return {};
    return refine(ref, other, from + p.lag, cancel);
}

}  // namespace audiosync
