// SPDX-License-Identifier: GPL-3.0-or-later
// Colour model that reproduces the behaviour of Philips Hue Sync for PC (v1.13.0.77).
// C++ port of extension/screen-sync/huesync-model.js of the GNOME "smart-home" extension
// (MIT, (c) 2026 Dhiego). Pure C++20, no Qt: the same test vectors as the JS tests apply.
// The numbers are the official app's own default settings; see HUE-SYNC-ANALYSIS.md there.
#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <map>
#include <utility>
#include <vector>

namespace hs {

using Vec3 = std::array<double, 3>;
using Rect = std::array<double, 4>;   // x0, x1, y0, y1

// 8-bit RGB picture, 3 bytes per pixel, row-major
struct Image {
    int width = 0, height = 0;
    std::vector<uint8_t> rgb;
    uint8_t at(int x, int y, int c) const { return rgb[(size_t(y) * width + x) * 3 + c]; }
};

namespace official {
inline constexpr double interpolationFps = 60;
inline constexpr double pollingIntervalMs = 61;
inline constexpr double darknessThreshold = 25;
inline constexpr double darkAlphaLFloor = 0.005, darkAlphaLCeiling = 0.01;
inline constexpr double darkAlphaABFloor = 0.01, darkAlphaABCeiling = 0.03;
inline constexpr double desaturationFloor = 3, desaturationCeiling = 20;
inline constexpr double blackThreshold = 1;
inline constexpr int trimeanMaxSamples = 5000;
inline constexpr int blackBarColorThreshold = 9;
inline constexpr double blackBarScanFrom = 0.4, blackBarScanTo = 0.6;
}  // namespace official

// ------------------------------------------------------------------ intensity presets
struct Preset {
    const char *name;
    double alphaL, alphaAB, compareThreshold;
};

// Subtle is the official Hue Sync value (alphas per 61 ms capture: 0.005 / 0.15 = time constants 12 s lightness,
// 375 ms colour). The official Moderate / High / Intense were 2-4x faster in colour and up to 130x in lightness
// and read as too abrupt, so (as in the Android app) they are defined by time constants that stay closer to
// Subtle's calm: colour 300 / 230 / 170 ms, lightness 3.5 s / 1.6 s / 0.8 s.
inline Preset presetOfTau(const char *name, double tauL, double tauAB, double compareThreshold) {
    return {name, 1 - std::exp(-official::pollingIntervalMs / tauL), 1 - std::exp(-official::pollingIntervalMs / tauAB), compareThreshold};
}
inline const std::array<Preset, 4> kPresets{{
    {"Subtle", 0.005, 0.15, 5},
    presetOfTau("Moderate", 3500, 300, 2),
    presetOfTau("High", 1600, 230, 1),
    presetOfTau("Intense", 800, 170, 0),
}};

inline double lerp(double a, double b, double t) { return a + (b - a) * t; }

// Slider 0..1 -> continuous intensity; the official presets sit at 0.125/0.375/0.625/0.875.
inline Preset presetFromSlider(double v) {
    constexpr double A[4] = {0.125, 0.375, 0.625, 0.875};
    auto rateOf = [](double a) { return -std::log(1 - a); };
    auto alphaOf = [](double r) { return 1 - std::exp(-r); };
    if (!std::isfinite(v)) v = A[1];
    v = std::min(1.0, std::max(0.0, v));
    if (v <= A[0]) {
        const Preset &p = kPresets[0];
        const double extra = std::pow(2.0, (v - A[0]) / A[0]);   // 0.5 .. 1
        return {v == A[0] ? "Subtle" : "Subtle+", p.alphaL, alphaOf(rateOf(p.alphaAB) * extra), p.compareThreshold};
    }
    if (v >= A[3]) return kPresets[3];
    const int i = v < A[1] ? 0 : v < A[2] ? 1 : 2;
    const double t = (v - A[i]) / (A[i + 1] - A[i]);
    const Preset &a = kPresets[i], &b = kPresets[i + 1];
    auto logLerp = [&](double x, double y) { return alphaOf(std::exp(lerp(std::log(rateOf(x)), std::log(rateOf(y)), t))); };
    return {t < 0.5 ? a.name : b.name, logLerp(a.alphaL, b.alphaL), logLerp(a.alphaAB, b.alphaAB),
            lerp(a.compareThreshold, b.compareThreshold, t)};
}

// ------------------------------------------------------------------ colour space
namespace detail {
inline constexpr double XN = 0.95047, YN = 1.0, ZN = 1.08883;
inline constexpr double EPS = 216.0 / 24389.0, KAPPA = 24389.0 / 27.0;
inline double fLab(double t) { return t > EPS ? std::cbrt(t) : (KAPPA * t + 16) / 116; }
inline double fLabInv(double f) { const double f3 = f * f * f; return f3 > EPS ? f3 : (116 * f - 16) / KAPPA; }
}  // namespace detail

inline double srgbToLinear(double c) {   // c in 0..255
    c /= 255;
    return c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4);
}

inline double linearToSrgb(double c, bool round) {   // -> 0..255
    c = std::min(1.0, std::max(0.0, c));
    const double v = (c <= 0.0031308 ? 12.92 * c : 1.055 * std::pow(c, 1 / 2.4) - 0.055) * 255;
    return round ? std::round(v) : v;
}

inline Vec3 srgbToLab(const Vec3 &rgb) {
    using namespace detail;
    const double r = srgbToLinear(rgb[0]), g = srgbToLinear(rgb[1]), b = srgbToLinear(rgb[2]);
    const double x = (0.4124564 * r + 0.3575761 * g + 0.1804375 * b) / XN;
    const double y = (0.2126729 * r + 0.7151522 * g + 0.0721750 * b) / YN;
    const double z = (0.0193339 * r + 0.1191920 * g + 0.9503041 * b) / ZN;
    const double fx = fLab(x), fy = fLab(y), fz = fLab(z);
    return {116 * fy - 16, 500 * (fx - fy), 200 * (fy - fz)};
}

inline Vec3 labToSrgb(const Vec3 &lab, bool round = true) {
    using namespace detail;
    const double fy = (lab[0] + 16) / 116, fx = fy + lab[1] / 500, fz = fy - lab[2] / 200;
    const double x = fLabInv(fx) * XN, y = fLabInv(fy) * YN, z = fLabInv(fz) * ZN;
    return {linearToSrgb(3.2404542 * x - 1.5371385 * y - 0.4985314 * z, round),
            linearToSrgb(-0.9692660 * x + 1.8760108 * y + 0.0415560 * z, round),
            linearToSrgb(0.0556434 * x - 0.2040259 * y + 1.0572252 * z, round)};
}

inline double deltaE(const Vec3 &p, const Vec3 &q) {
    return std::hypot(std::hypot(p[0] - q[0], p[1] - q[1]), p[2] - q[2]);
}

// ------------------------------------------------------------------ zones
struct Zone { double x[2], y[2], z[2]; Rect screen; };

// Lamp position box (entertainment-area coordinates -1..1) -> screen rectangle (0..1); first match wins.
inline const std::array<Zone, 14> &videoZones() {
    static const std::array<Zone, 14> z{{
        {{0.33, 1.0}, {0.1, -1.0}, {1.0, -1.0}, {0.5, 1.0, 0.0, 1.0}},
        {{-0.33, 0.33}, {0.1, -1.0}, {1.0, -1.0}, {0.25, 0.75, 0.0, 1.0}},
        {{-1.0, -0.33}, {0.1, -1.0}, {1.0, -1.0}, {0.0, 0.5, 0.0, 1.0}},
        {{-0.33, 0.33}, {1.0, 0.1}, {0.33, -0.33}, {0.3, 0.7, 0.3, 0.7}},
        {{-0.33, 0.33}, {1.0, 0.1}, {-0.33, -1.0}, {0.2, 0.8, 0.8, 1.0}},
        {{0.33, 1.0}, {1.0, 0.1}, {-0.33, -1.0}, {0.7, 1.0, 0.67, 1.0}},
        {{0.33, 1.0}, {1.0, 0.1}, {0.33, -0.33}, {0.8, 1.0, 0.24, 0.76}},
        {{0.39, 1.0}, {1.0, 0.1}, {1.0, 0.33}, {0.7, 1.0, 0.0, 0.375}},
        {{0.13, 0.39}, {1.0, 0.1}, {1.0, 0.33}, {0.6, 0.9, 0.0, 0.2}},
        {{-0.13, 0.13}, {1.0, 0.1}, {1.0, 0.33}, {0.35, 0.65, 0.0, 0.2}},
        {{-0.39, -0.13}, {1.0, 0.1}, {1.0, 0.33}, {0.1, 0.4, 0.0, 0.2}},
        {{-1.0, -0.39}, {1.0, 0.1}, {1.0, 0.33}, {0.0, 0.3, 0.0, 0.375}},
        {{-1.0, -0.33}, {1.0, 0.1}, {0.33, -0.33}, {0.0, 0.2, 0.24, 0.76}},
        {{-1.0, -0.33}, {1.0, 0.1}, {-0.33, -1.0}, {0.0, 0.29, 0.67, 1.0}},
    }};
    return z;
}

inline bool within(double v, const double r[2]) { return v >= std::min(r[0], r[1]) && v <= std::max(r[0], r[1]); }

inline double boxDistance(double px, double py, double pz, const Zone &a) {
    double d = 0;
    const std::pair<double, const double *> axes[3] = {{px, a.x}, {py, a.y}, {pz, a.z}};
    for (const auto &[v, r] : axes) {
        const double lo = std::min(r[0], r[1]), hi = std::max(r[0], r[1]);
        d += v < lo ? (lo - v) * (lo - v) : v > hi ? (v - hi) * (v - hi) : 0;
    }
    return d;
}

inline Rect screenRectForPosition(double x, double y, double z) {
    const auto &zones = videoZones();
    for (const auto &a : zones)
        if (within(x, a.x) && within(y, a.y) && within(z, a.z)) return a.screen;
    const Zone *best = &zones[0];
    double bestD = INFINITY;
    for (const auto &a : zones) {
        const double d = boxDistance(x, y, z, a);
        if (d < bestD) { bestD = d; best = &a; }
    }
    return best->screen;
}

// ------------------------------------------------------------------ trimean
// (Q1 + 2*median + Q3) / 4 per RGB channel inside rect, histogram based, regular sampling grid.
inline Vec3 trimeanRGB(const Image &img, const Rect &rect, int maxSamples = official::trimeanMaxSamples) {
    const int x0 = std::max(0, int(std::floor(rect[0]))), x1 = std::min(img.width, int(std::ceil(rect[1])));
    const int y0 = std::max(0, int(std::floor(rect[2]))), y1 = std::min(img.height, int(std::ceil(rect[3])));
    const int w = std::max(0, x1 - x0), h = std::max(0, y1 - y0);
    if (w == 0 || h == 0) return {0, 0, 0};
    const int step = std::max(1, int(std::ceil(std::sqrt(double(w) * h / maxSamples))));
    uint32_t hist[3][256] = {};
    uint32_t n = 0;
    for (int y = y0; y < y1; y += step)
        for (int x = x0; x < x1; x += step) {
            for (int c = 0; c < 3; ++c) hist[c][img.at(x, y, c)]++;
            ++n;
        }
    Vec3 out{};
    for (int c = 0; c < 3; ++c) {
        auto q = [&](double frac) {
            const double target = frac * (n - 1);
            double acc = 0;
            for (int v = 0; v < 256; ++v) { acc += hist[c][v]; if (acc > target) return double(v); }
            return 255.0;
        };
        out[c] = (q(0.25) + 2 * q(0.5) + q(0.75)) / 4;
    }
    return out;
}

// ------------------------------------------------------------------ black bars ("robust" mode)
// Letterbox / pillarbox detection so lamps follow the picture, not the bars. A line is black when
// at most 5 % of its pixels are brighter than 9; a bar is trusted once it was present in every
// informative frame of the last windowMs; symmetric (the larger side counts).
class BlackBarDetector {
public:
    using Content = std::array<int, 4>;   // x0, x1, y0, y1 in pixels
    explicit BlackBarDetector(double windowMs = 5000, int minFrames = 15) : m_windowMs(windowMs), m_minFrames(minFrames) {}

    Content update(const Image &img, int64_t nowMs) {
        const int W = img.width, H = img.height;
        const int cx0 = int(std::floor(W * official::blackBarScanFrom)), cx1 = int(std::ceil(W * official::blackBarScanTo));
        const int cy0 = int(std::floor(H * official::blackBarScanFrom)), cy1 = int(std::ceil(H * official::blackBarScanTo));
        int top = 0, bottom = 0, left = 0, right = 0;
        while (top < H / 2.0 - 1 && isBlack(img, cx0, cx1, top, top + 1)) ++top;
        while (bottom < H / 2.0 - 1 && isBlack(img, cx0, cx1, H - 1 - bottom, H - bottom)) ++bottom;
        while (left < W / 2.0 - 1 && isBlack(img, left, left + 1, cy0, cy1)) ++left;
        while (right < W / 2.0 - 1 && isBlack(img, W - 1 - right, W - right, cy0, cy1)) ++right;

        if (top + bottom < H * 0.6 && left + right < W * 0.6) {
            if (m_lastInformative >= 0)
                m_clock += std::min(std::max(double(nowMs - m_lastInformative), 0.0), 250.0);
            m_lastInformative = nowMs;
            m_hist.push_back({m_clock, std::max(top, bottom), std::max(left, right)});
        }
        while (!m_hist.empty() && m_hist.front().t < m_clock - m_windowMs) m_hist.erase(m_hist.begin());

        if (int(m_hist.size()) < m_minFrames || m_clock - m_hist.front().t < m_windowMs * 0.8) return {0, W, 0, H};
        int tb = INT32_MAX, lr = INT32_MAX;
        for (const auto &h : m_hist) { tb = std::min(tb, h.tb); lr = std::min(lr, h.lr); }
        return {lr, W - lr, tb, H - tb};
    }

    void reset() { m_hist.clear(); m_clock = 0; m_lastInformative = -1; }

private:
    struct Entry { double t; int tb, lr; };
    static bool isBlack(const Image &img, int x0, int x1, int y0, int y1) {
        const double total = double(std::max(0, x1 - x0)) * std::max(0, y1 - y0);
        const double maxBright = total / 20;
        double bright = 0;
        for (int y = y0; y < y1; ++y)
            for (int x = x0; x < x1; ++x)
                if ((img.at(x, y, 0) > official::blackBarColorThreshold || img.at(x, y, 1) > official::blackBarColorThreshold ||
                     img.at(x, y, 2) > official::blackBarColorThreshold) && ++bright > maxBright)
                    return false;
        return true;
    }
    double m_windowMs; int m_minFrames;
    std::vector<Entry> m_hist;
    double m_clock = 0;
    int64_t m_lastInformative = -1;
};

// ------------------------------------------------------------------ zone colour
// Colour of a screen zone as the eye sees it (Android app's ZoneColor, instead of Hue Sync's trimean, which
// loses the colour when less than half of a zone is coloured):
//  - brightness = the zone's average emitted light (mean in linear light), so a zone that is 30 % bright orange
//    gives a clearly lit orange lamp instead of the dark background value;
//  - colour = mean of the pixels weighted by saturation^2 x brightness, so black areas do not wash the colour
//    out and white / grey details (subtitles, logos) hardly tint the lamp;
//  - mostly grey zones fall back to the plain mean (neutral white light);
//  - lamp brightness follows sqrt(zone light): white stays white, a dim colourful zone (3 % light) gives a
//    clearly lit lamp (17 %), same colour. Below 2 % a steep toe keeps near-black dark.
// Samples at most maxSamples pixels on a regular grid. Returns sRGB 0..255 (fractional).
inline const std::array<double, 256> &linearLut() {
    static const std::array<double, 256> t = [] {
        std::array<double, 256> a{};
        for (int i = 0; i < 256; ++i) a[i] = srgbToLinear(i);
        return a;
    }();
    return t;
}

inline Vec3 zoneColor(const Image &img, int x0, int x1, int y0, int y1, int maxSamples = official::trimeanMaxSamples) {
    const int ax = std::max(0, x0), bx = std::min(img.width, x1), ay = std::max(0, y0), by = std::min(img.height, y1);
    const int w = bx - ax, h = by - ay;
    if (w <= 0 || h <= 0) return {0, 0, 0};
    const auto &lin = linearLut();
    const int step = std::max(1, int(std::ceil(std::sqrt(double(w) * h / maxSamples))));
    int n = 0;
    double mr = 0, mg = 0, mb = 0;    // plain mean (linear)
    double cr = 0, cg = 0, cb = 0;    // colour-weighted sum
    double cw = 0, light = 0;         // sum of colour weights, sum of per-pixel max (brightness mass)
    for (int y = ay; y < by; y += step)
        for (int x = ax; x < bx; x += step) {
            const double r = lin[img.at(x, y, 0)], g = lin[img.at(x, y, 1)], b = lin[img.at(x, y, 2)];
            mr += r; mg += g; mb += b;
            const double hi = std::max({r, g, b});
            if (hi > 1e-4) {
                const double sat = (hi - std::min({r, g, b})) / hi, wgt = sat * sat * hi;
                cr += r * wgt; cg += g * wgt; cb += b * wgt;
                cw += wgt;
                light += hi;
            }
            ++n;
        }
    mr /= n; mg /= n; mb /= n;
    double rr = mr, gg = mg, bb = mb;
    if (cw > 1e-9 && light > 1e-9) {
        // hue of the colourful pixels, scaled to the zone's mean luminance
        double hr = cr / cw, hg = cg / cw, hb = cb / cw;
        const double yMean = 0.2126 * mr + 0.7152 * mg + 0.0722 * mb, yHue = 0.2126 * hr + 0.7152 * hg + 0.0722 * hb;
        if (yHue > 1e-9) {
            double k = yMean / yHue;
            const double peak = std::max({hr, hg, hb}) * k;
            if (peak > 1.0) k /= peak;
            hr *= k; hg *= k; hb *= k;
        }
        const double t = std::min(1.0, 3.0 * cw / light);   // how colourful the light is: 1 = all coloured, 0 = all grey/white
        rr = mr + (hr - mr) * t; gg = mg + (hg - mg) * t; bb = mb + (hb - mb) * t;
    }
    const double yz = 0.2126 * rr + 0.7152 * gg + 0.0722 * bb;
    if (yz > 1e-6) {
        constexpr double toe = 0.02;
        const double target = yz >= toe ? std::sqrt(yz) : std::sqrt(toe) * (yz / toe) * (yz / toe);
        double k = target / yz;
        const double peak = std::max({rr, gg, bb}) * k;
        if (peak > 1.0) k /= peak;
        rr *= k; gg *= k; bb *= k;
    }
    return {linearToSrgb(rr, false), linearToSrgb(gg, false), linearToSrgb(bb, false)};
}

struct Channel { int id; double x, y, z; };

// Colours for every channel from one downscaled frame.
// custom: the user's own zone per channel id (screen fractions, x0 x1 y0 y1); missing = automatic zone.
inline std::vector<std::pair<int, Vec3>> channelColors(const Image &img, const std::vector<Channel> &channels,
                                                       const BlackBarDetector::Content &content,
                                                       const std::map<int, Rect> *custom = nullptr) {
    const double cw = content[1] - content[0], ch = content[3] - content[2];
    const int perZone = std::max(200, int(official::trimeanMaxSamples / std::max<size_t>(1, channels.size())));
    std::vector<std::pair<int, Vec3>> out;
    for (const auto &c : channels) {
        Rect r = screenRectForPosition(c.x, c.y, c.z);
        if (custom) if (auto it = custom->find(c.id); it != custom->end()) r = it->second;
        out.push_back({c.id, zoneColor(img, int(std::floor(content[0] + r[0] * cw)), int(std::ceil(content[0] + r[1] * cw)),
                                       int(std::floor(content[2] + r[2] * ch)), int(std::ceil(content[2] + r[3] * ch)), perZone)});
    }
    return out;
}

// ------------------------------------------------------------------ smoothing
// Hue Sync style easing in CIELAB, two stages (port of the Android app's LabSmoother):
//  1. commit(), once per capture: the smoothed colour moves towards the captured one by the preset alphas
//     (61 ms time unit); L and a/b separately; dark scenes slower; changes below the compare threshold ignored;
//     near-grey colours lose their tint, black below L 1. A hard cut (more than half of the zones jump at once)
//     briefly speeds the easing up, and very dark colours fade to neutral.
//  2. step(), every output frame (60 Hz): the output follows the newest analysed colour with a critically
//     damped spring (smooth damp), so position and velocity stay continuous when a capture lands.
inline constexpr double followSmoothS = 0.1;
inline constexpr double cutDelta = 22.0, cutBoostMs = 700.0, cutRateAB = 4.0, cutRateL = 7.0;
inline constexpr double darkColorFadeL = 6.0;

class LabSmoother {
public:
    void setTarget(int channel, const Vec3 &rgb) {
        const Vec3 lab = shape(rgb);
        auto it = m_ch.find(channel);
        if (it == m_ch.end()) { m_ch[channel] = {lab, lab, {0, 0, 0}, lab, 0}; return; }   // start there, no fade-in
        State &s = it->second;
        const double d = deltaE(lab, s.target);
        s.delta = std::max(s.delta, d);
        if (d >= m_preset.compareThreshold) s.target = lab;
    }

    void commit() {
        using namespace official;
        double dt = m_lastCommit < 0 ? pollingIntervalMs : m_clock - m_lastCommit;
        dt = std::min(std::max(dt, 0.0), 4 * pollingIntervalMs);   // after a stall: no lurch
        m_lastCommit = m_clock;
        const double n = dt / pollingIntervalMs;
        int zones = 0, jumped = 0;
        for (auto &[id, s] : m_ch) { ++zones; if (s.delta >= cutDelta) ++jumped; s.delta = 0; }
        m_boost = zones > 0 && jumped * 2 > zones ? 1.0 : std::max(0.0, m_boost - dt / cutBoostMs);
        const double nL = n * (1 + (cutRateL - 1) * m_boost), nAB = n * (1 + (cutRateAB - 1) * m_boost);
        for (auto &[id, s] : m_ch) {
            double aL = m_preset.alphaL, aAB = m_preset.alphaAB;
            if (s.target[0] < darknessThreshold) {
                const double t = std::max(0.0, s.target[0]) / darknessThreshold;
                aL = std::min(aL, lerp(darkAlphaLFloor, darkAlphaLCeiling, t));
                aAB = std::min(aAB, lerp(darkAlphaABFloor, darkAlphaABCeiling, t));
            }
            const double eL = 1 - std::pow(1 - aL, nL), eAB = 1 - std::pow(1 - aAB, nAB);
            s.smoothed[0] += (s.target[0] - s.smoothed[0]) * eL;
            s.smoothed[1] += (s.target[1] - s.smoothed[1]) * eAB;
            s.smoothed[2] += (s.target[2] - s.smoothed[2]) * eAB;
        }
    }

    // returns {channel, r, g, b} sRGB 0..255 (fractional)
    std::vector<std::array<double, 4>> step(double dtMs, const Preset *preset = nullptr) {
        if (preset) m_preset = *preset;
        const double dt = std::max(0.0, dtMs);
        m_clock += dt;
        const double dts = dt / 1000.0, omega = 2.0 / followSmoothS, x = omega * dts;
        const double decay = 1.0 / (1.0 + x + 0.48 * x * x + 0.235 * x * x * x);   // critically damped spring (smooth damp)
        std::vector<std::array<double, 4>> out;
        for (auto &[id, s] : m_ch) {
            if (dts > 0)
                for (int k = 0; k < 3; ++k) {
                    const double change = s.out[k] - s.smoothed[k];
                    const double temp = (s.vel[k] + omega * change) * dts;
                    s.vel[k] = (s.vel[k] - omega * temp) * decay;
                    s.out[k] = s.smoothed[k] + (change + temp) * decay;
                }
            const Vec3 rgb = labToSrgb(s.out, false);
            out.push_back({double(id), rgb[0], rgb[1], rgb[2]});
        }
        return out;
    }

    void reset() { m_ch.clear(); m_lastCommit = -1; m_boost = 0; m_clock = 0; }
    size_t size() const { return m_ch.size(); }
    double cutBoost() const { return m_boost; }
    // for tests
    Vec3 targetLab(int ch) const { return m_ch.at(ch).target; }
    Vec3 smoothedLab(int ch) const { return m_ch.at(ch).smoothed; }
    Vec3 outLab(int ch) const { return m_ch.at(ch).out; }

private:
    struct State { Vec3 target, smoothed, vel, out; double delta; };
    static Vec3 shape(const Vec3 &rgb) {
        using namespace official;
        Vec3 lab = srgbToLab(rgb);
        if (lab[0] < blackThreshold) return {0, 0, 0};
        const double chroma = std::hypot(lab[1], lab[2]);
        double f = std::min(1.0, std::max(0.0, (chroma - desaturationFloor) / (desaturationCeiling - desaturationFloor)));
        if (lab[0] < darkColorFadeL) { const double u = lab[0] / darkColorFadeL; f *= u * u * (3 - 2 * u); }   // very dark: fade to neutral
        return {lab[0], lab[1] * f, lab[2] * f};
    }
    std::map<int, State> m_ch;
    Preset m_preset = kPresets[1];
    double m_clock = 0, m_lastCommit = -1, m_boost = 0;
};

}  // namespace hs
