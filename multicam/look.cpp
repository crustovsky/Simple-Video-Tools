#include "look.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace multicam {

namespace {

// BT.709 luma weights.
constexpr double LR = 0.2126, LG = 0.7152, LB = 0.0722;

std::string num(double v) {
    char buf[32];
    std::snprintf(buf, sizeof buf, "%.5f", v);
    return buf;
}

// White balance as a gain per channel, scaled so that a grey of the
// same luma comes out at the same luma: warmth and tint change colour,
// not exposure.
std::array<double, 3> gains(const Look &l) {
    std::array<double, 3> g = {std::exp(l.warmth), std::exp(-l.tint),
                               std::exp(-l.warmth)};
    const double luma = LR * g[0] + LG * g[1] + LB * g[2];
    for (double &v : g)
        v /= luma;
    return g;
}

// Row-major 3x3: saturation (a mix with luma) after the gains.
std::array<double, 9> matrix(const Look &l) {
    const std::array<double, 3> g = gains(l);
    const double s = l.saturation;
    const double w[3] = {LR, LG, LB};
    std::array<double, 9> m{};
    for (int row = 0; row < 3; row++)
        for (int col = 0; col < 3; col++)
            m[row * 3 + col] =
                ((row == col ? s : 0.0) + (1.0 - s) * w[col]) * g[col];
    return m;
}

}  // namespace

std::array<double, 3> apply_look(const Look &l, std::array<double, 3> rgb) {
    const std::array<double, 9> m = matrix(l);
    std::array<double, 3> out{};
    for (int row = 0; row < 3; row++) {
        const double v = m[row * 3] * rgb[0] + m[row * 3 + 1] * rgb[1] +
                         m[row * 3 + 2] * rgb[2];
        out[row] = std::clamp(
            (std::clamp(v, 0.0, 1.0) - 0.5) * l.contrast + 0.5 + l.brightness,
            0.0, 1.0);
    }
    return out;
}

std::string look_filter(const Look &l, bool fine) {
    if (l.neutral())
        return "";
    const std::array<double, 9> m = matrix(l);
    // To RGB and back with the matrix spelled out: left to itself the
    // conversion assumes BT.601 for untagged video, and the gains would
    // be applied on the wrong axes.
    std::string f = "scale=in_color_matrix=bt709:in_range=tv,format=";
    f += fine ? "gbrp16le" : "gbrp";
    f += ",colorchannelmixer=rr=" + num(m[0]) + ":rg=" + num(m[1]) +
         ":rb=" + num(m[2]) + ":gr=" + num(m[3]) + ":gg=" + num(m[4]) +
         ":gb=" + num(m[5]) + ":br=" + num(m[6]) + ":bg=" + num(m[7]) +
         ":bb=" + num(m[8]);
    if (l.contrast != 1.0 || l.brightness != 0.0) {
        const std::string tone = "clip((val/maxval-0.5)*" + num(l.contrast) +
                                 "+0.5+" + num(l.brightness) +
                                 "\\,0\\,1)*maxval";
        f += ",lutrgb=r=" + tone + ":g=" + tone + ":b=" + tone;
    }
    f += ",scale=out_color_matrix=bt709:out_range=tv,format=";
    f += fine ? "yuv444p16le" : "yuv420p";
    return f + ",";
}

std::string turn_filter(int turns) {
    switch (((turns % 4) + 4) % 4) {
    case 1:
        return "transpose=clock,";
    case 2:
        return "hflip,vflip,";
    case 3:
        return "transpose=cclock,";
    default:
        return "";
    }
}

bool is_hdr(const std::string &transfer) {
    return transfer == "smpte2084" || transfer == "arib-std-b67";
}

// The input is spelled out (HDR is BT.2020 in practice) because zscale
// refuses a clip whose tags are incomplete. Highlights lose their
// colour as they near white (the tonemap filter's own default), as on
// a display and in any player: with that switched off, white costumes
// under coloured stage light came out the colour of the light, more
// saturated than the phone itself ever showed them.
std::string tonemap_filter(const std::string &transfer) {
    return "zscale=tin=" + transfer +
           ":min=bt2020nc:pin=bt2020:t=linear:npl=100,format=gbrpf32le,"
           "zscale=p=bt709,tonemap=tonemap=hable,"
           "zscale=t=bt709:m=bt709:r=tv,";
}

ColourStats colour_stats(const std::vector<unsigned char> &rgb,
                         ColourStats into) {
    for (size_t i = 0; i + 2 < rgb.size(); i += 3) {
        // Padding beside a narrow picture and crushed black say nothing
        // about a camera's colour.
        if (std::max({rgb[i], rgb[i + 1], rgb[i + 2]}) < 8)
            continue;
        const double v[3] = {rgb[i] / 255.0, rgb[i + 1] / 255.0,
                             rgb[i + 2] / 255.0};
        int k = 0;
        for (int a = 0; a < 3; a++) {
            into.sum[a] += v[a];
            for (int b = a; b < 3; b++)
                into.prod[k++] += v[a] * v[b];
        }
        into.samples++;
    }
    return into;
}

namespace {

struct Moments {
    double mean[3];
    double cov[3][3];
};

Moments moments(const ColourStats &s) {
    Moments m{};
    for (int a = 0; a < 3; a++)
        m.mean[a] = s.sum[a] / s.samples;
    int k = 0;
    for (int a = 0; a < 3; a++)
        for (int b = a; b < 3; b++) {
            const double c =
                s.prod[k++] / s.samples - m.mean[a] * m.mean[b];
            m.cov[a][b] = m.cov[b][a] = c;
        }
    return m;
}

// Variance of luma, and of what is left of a pixel once its luma is
// taken out (its colourfulness), under a gain per channel.
void variances(const Moments &m, const std::array<double, 3> &g,
               double &luma, double &chroma) {
    const double w[3] = {LR, LG, LB};
    double c[3][3];
    for (int a = 0; a < 3; a++)
        for (int b = 0; b < 3; b++)
            c[a][b] = g[a] * m.cov[a][b] * g[b];
    luma = 0.0;
    double cw[3] = {0, 0, 0};  // cov * w
    for (int a = 0; a < 3; a++)
        for (int b = 0; b < 3; b++) {
            luma += w[a] * c[a][b] * w[b];
            cw[a] += c[a][b] * w[b];
        }
    // trace of P C P' with P = I - 1 w'.
    chroma = 0.0;
    for (int a = 0; a < 3; a++)
        chroma += c[a][a] - 2 * cw[a] + luma;
}

}  // namespace

Look match_look(const ColourStats &from, const ColourStats &to) {
    Look l;
    if (from.samples == 0 || to.samples == 0)
        return l;
    const Moments a = moments(from), b = moments(to);
    double to_luma = 0.0, to_chroma = 0.0;
    variances(b, {1.0, 1.0, 1.0}, to_luma, to_chroma);
    const double w[3] = {LR, LG, LB};
    // The look is gains, then saturation, then contrast and brightness.
    // The gains show in the average colour, but only once the other
    // three are undone from it, and those are measured with the gains
    // applied: so go round a few times. It settles at once.
    for (int round = 0; round < 8; round++) {
        const std::array<double, 3> g = gains(l);
        double luma = 0.0, chroma = 0.0;
        variances(a, g, luma, chroma);
        if (luma > 1e-9 && to_luma > 0.0)
            l.contrast = std::clamp(std::sqrt(to_luma / luma), 0.5, 2.0);
        if (chroma > 1e-9)
            l.saturation = std::clamp(
                std::sqrt(to_chroma / chroma) / l.contrast, 0.0, 2.0);
        double from_y = 0.0, to_y = 0.0;
        for (int c = 0; c < 3; c++) {
            from_y += w[c] * g[c] * a.mean[c];
            to_y += w[c] * b.mean[c];
        }
        l.brightness = std::clamp(
            to_y - ((from_y - 0.5) * l.contrast + 0.5), -0.5, 0.5);
        // The target's average with brightness, contrast and saturation
        // taken back out is the source's average times the gains.
        double v[3], vy = 0.0;
        for (int c = 0; c < 3; c++) {
            v[c] = (b.mean[c] - 0.5 - l.brightness) / l.contrast + 0.5;
            vy += w[c] * v[c];
        }
        double want[3];
        bool usable = l.saturation > 0.05;
        for (int c = 0; c < 3 && usable; c++) {
            const double unsat = (v[c] - (1.0 - l.saturation) * vy) /
                                 l.saturation;
            usable = unsat > 1e-4 && a.mean[c] > 1e-4;
            if (usable)
                want[c] = std::log(unsat / a.mean[c]);
        }
        if (!usable)
            break;
        l.warmth = std::clamp(0.5 * (want[0] - want[2]), -1.0, 1.0);
        l.tint = std::clamp(0.5 * (want[0] + want[2]) - want[1], -1.0, 1.0);
    }
    // Two decimals, as the sliders show.
    for (double *v : {&l.warmth, &l.tint, &l.brightness, &l.contrast,
                      &l.saturation})
        *v = std::round(*v * 100.0) / 100.0;
    return l;
}

}  // namespace multicam
