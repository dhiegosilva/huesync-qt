// SPDX-License-Identifier: GPL-3.0-or-later
// Checks the C++ colour model. The colour space maths, zones, trimean and the Subtle preset are cross-checked
// against values from the original JavaScript model (huesync-model.js); the zone colour, presets (time
// constants), smoother (scene cuts, dark fade, spring follower) are the Android app's model, with the same
// assertions as its SyncModelTest.kt. Exit code 0 = all good.
#include <cstdio>
#include "../src/model/huesync_model.h"

using namespace hs;
static int failures = 0;
static void near(const char *what, double got, double want, double tol = 1e-4) {
    if (std::fabs(got - want) > tol) { std::printf("FAIL %s: got %.6f want %.6f\n", what, got, want); ++failures; }
}
static void check(const char *what, bool ok, double info = 0) {
    if (!ok) { std::printf("FAIL %s (%.4f)\n", what, info); ++failures; }
}

static Image solid(int w, int h, int r, int g, int b) {
    Image i; i.width = w; i.height = h; i.rgb.resize(size_t(w) * h * 3);
    for (size_t k = 0; k < i.rgb.size(); k += 3) { i.rgb[k] = r; i.rgb[k + 1] = g; i.rgb[k + 2] = b; }
    return i;
}
static Vec3 zone(const Image &i) { return zoneColor(i, 0, i.width, 0, i.height, 5000); }

// drive like the engine: output every 60 Hz frame, analysis every 61 ms
static void drive(LabSmoother &s, double ms, const Preset &p) {
    double t = 0, since = 0;
    const double frame = 1000.0 / 60;
    while (t < ms) {
        const double dt = std::min(frame, ms - t);
        t += dt; since += dt;
        if (since >= official::pollingIntervalMs) { since = std::fmod(since, official::pollingIntervalMs); s.commit(); }
        s.step(dt, &p);
    }
}
static void settled(LabSmoother &s, int ch, Vec3 rgb, const Preset &p) { s.setTarget(ch, rgb); s.step(0, &p); s.commit(); }

int main() {
    // ---- shared with the JS reference
    auto lab = srgbToLab({200, 100, 50});
    near("lab L", lab[0], 53.62954, 1e-5); near("lab a", lab[1], 36.305775, 1e-5); near("lab b", lab[2], 45.379528, 1e-5);
    auto rgb = labToSrgb({60, 30, -20}, false);
    near("rgb r", rgb[0], 180.731542, 1e-5); near("rgb g", rgb[1], 126.407155, 1e-5); near("rgb b", rgb[2], 180.231749, 1e-5);

    auto r1 = screenRectForPosition(-0.8, -0.5, 0), r2 = screenRectForPosition(0, 0.8, 0.9), r3 = screenRectForPosition(0.2, 0.5, -0.9);
    const Rect w1{0, 0.5, 0, 1}, w2{0.35, 0.65, 0, 0.2}, w3{0.2, 0.8, 0.8, 1};
    for (int i = 0; i < 4; ++i) { near("rect1", r1[i], w1[i]); near("rect2", r2[i], w2[i]); near("rect3", r3[i], w3[i]); }

    auto p0 = presetFromSlider(0.0);
    near("p0 aL", p0.alphaL, 0.005); near("p0 aAB", p0.alphaAB, 0.078046, 1e-5); near("p0 thr", p0.compareThreshold, 5);

    Image img; img.width = 40; img.height = 30; img.rgb.resize(40 * 30 * 3);
    for (int y = 0; y < 30; ++y) for (int x = 0; x < 40; ++x) {
        auto *p = &img.rgb[(size_t(y) * 40 + x) * 3];
        p[0] = uint8_t(x * 6); p[1] = uint8_t(y * 8); p[2] = uint8_t((x * y) % 256);
    }
    auto t1 = trimeanRGB(img, {5, 30, 3, 25}, 5000), t2 = trimeanRGB(img, {0, 40, 0, 30}, 200);
    const Vec3 w4{102, 106, 117}, w5{112.5, 102, 92.75};
    for (int i = 0; i < 3; ++i) { near("trimean1", t1[i], w4[i]); near("trimean2", t2[i], w5[i]); }

    // ---- presets: anchors are the presets, monotonic in between
    const double anchors[5] = {0.125, 0.375, 0.625, 0.875, 1.0};
    const int idx[5] = {0, 1, 2, 3, 3};
    for (int i = 0; i < 5; ++i) {
        const Preset p = presetFromSlider(anchors[i]);
        near("anchor aL", p.alphaL, kPresets[idx[i]].alphaL, 1e-12); near("anchor aAB", p.alphaAB, kPresets[idx[i]].alphaAB, 1e-12);
    }
    {
        Preset prev = presetFromSlider(0);
        for (double v = 0.01; v <= 1.0001; v += 0.01) {
            const Preset p = presetFromSlider(v);
            check("preset monotonic", p.alphaAB >= prev.alphaAB - 1e-12 && p.alphaL >= prev.alphaL - 1e-12, v);
            prev = p;
        }
    }

    // ---- zone colour (Android ZoneColor)
    {
        const Vec3 c = zone(solid(64, 36, 200, 60, 30));
        const auto &lin = linearLut();
        near("zone keeps the colour (G/R in linear light)", lin[int(c[1])] / lin[int(c[0])], lin[60] / lin[200], 0.02);
        check("dim colours are lifted", c[0] > 200, c[0]);
        const Vec3 w = zone(solid(64, 36, 255, 255, 255));
        for (int k = 0; k < 3; ++k) near("white stays white", w[k], 255, 0.5);
        const Vec3 k0 = zone(solid(64, 36, 0, 0, 0));
        for (int k = 0; k < 3; ++k) near("black stays black", k0[k], 0, 0.01);
        const Vec3 g = zone(solid(64, 36, 60, 60, 60));
        check("grey stays neutral", std::fabs(g[0] - g[2]) < 1 && g[0] > 60, g[0]);
    }
    {   // 30 % bright orange on black: the old trimean gave only a quarter of the orange
        Image o = solid(100, 50, 0, 0, 0);
        for (int y = 0; y < 50; ++y) for (int x = 0; x < 30; ++x) { auto *p = &o.rgb[(size_t(y) * 100 + x) * 3]; p[0] = 255; p[1] = 140; p[2] = 0; }
        const Vec3 c = zone(o);
        check("sparse orange stays visible", c[0] > 120 && c[1] > 50 && c[2] < 5, c[0]);
        check("orange hue kept", c[1] / c[0] > 0.45 && c[1] / c[0] < 0.65, c[1] / c[0]);
    }
    {   // near black stays dark
        Image o = solid(64, 36, 2, 2, 2);
        for (int y = 0; y < 36; ++y) for (int x = 0; x < 64; ++x) if ((x + y) % 7 == 0) { auto *p = &o.rgb[(size_t(y) * 64 + x) * 3]; p[0] = 20; p[1] = 10; p[2] = 0; }
        const Vec3 c = zone(o);
        check("near-black zone stays dark", c[0] < 12 && c[1] < 12 && c[2] < 12, c[0]);
    }
    {   // white subtitles hardly tint
        Image o = solid(100, 50, 30, 50, 160);
        for (int y = 45; y < 50; ++y) for (int x = 0; x < 100; ++x) { auto *p = &o.rgb[(size_t(y) * 100 + x) * 3]; p[0] = p[1] = p[2] = 255; }
        const Vec3 c = zone(o);
        check("still blue with subtitles", c[2] > 1.6 * c[0] && c[2] > 1.4 * c[1], c[2]);
    }

    // ---- smoother (Android LabSmoother)
    const double poll = official::pollingIntervalMs;
    {   // one capture moves by the preset alphas
        const Preset p = kPresets[1];
        LabSmoother s; settled(s, 0, {200, 60, 60}, p); settled(s, 1, {90, 90, 90}, p);
        const Vec3 from = srgbToLab({200, 60, 60});
        s.step(poll, &p); s.setTarget(0, {60, 60, 200});
        const Vec3 to = s.targetLab(0);
        s.commit();
        const Vec3 cur = s.smoothedLab(0);
        near("L step", cur[0], from[0] + (to[0] - from[0]) * p.alphaL, 1e-6);
        near("a step", cur[1], from[1] + (to[1] - from[1]) * p.alphaAB, 1e-6);
    }
    {   // colour fast, lightness slow
        const Preset p = kPresets[1];
        LabSmoother s; settled(s, 0, {90, 20, 20}, p); settled(s, 1, {90, 90, 90}, p);
        const Vec3 start = s.outLab(0);
        s.setTarget(0, {120, 160, 255});
        drive(s, 1500, p);
        const Vec3 o = s.outLab(0), t = s.targetLab(0);
        auto done = [&](int k) { return (o[k] - start[k]) / (t[k] - start[k]); };
        check("colour follows fast", done(1) > 0.95 && done(2) > 0.95, done(1));
        check("lightness follows slowly", done(0) < 0.4, done(0));
    }
    {   // lowest slider is gradual
        const Preset p = presetFromSlider(0.0);
        LabSmoother s; settled(s, 0, {40, 60, 220}, p); settled(s, 1, {90, 90, 90}, p);
        const Vec3 start = s.outLab(0);
        s.setTarget(0, {220, 50, 40});
        const Vec3 t = s.targetLab(0);
        auto frac = [&] { const Vec3 o = s.outLab(0); return std::hypot(o[1] - start[1], o[2] - start[2]) / std::hypot(t[1] - start[1], t[2] - start[2]); };
        drive(s, 250, p); const double q = frac();
        drive(s, 2750, p); const double later = frac();
        check("gradual at 250 ms", q < 0.35, q); check("done after 3 s", later > 0.9, later);
    }
    {   // hard cut speeds a calm preset up, then relaxes
        const Preset p = kPresets[0];
        LabSmoother s; settled(s, 0, {30, 30, 30}, p); settled(s, 1, {40, 30, 30}, p);
        const Vec3 start = s.outLab(0);
        s.setTarget(0, {230, 200, 40}); s.setTarget(1, {20, 60, 220});
        const Vec3 t = s.targetLab(0);
        drive(s, 600, p);
        const double done = (s.outLab(0)[0] - start[0]) / (t[0] - start[0]);
        check("cut: lightness moves", done > 0.12, done);
        check("cut: boost active", s.cutBoost() > 0, s.cutBoost());
        drive(s, 1500, p);
        near("boost relaxes", s.cutBoost(), 0, 1e-9);
    }
    {   // a gradual fade is no cut; one jumping zone of two is no cut
        const Preset p = kPresets[0];
        LabSmoother s; settled(s, 0, {40, 40, 40}, p); settled(s, 1, {40, 40, 40}, p);
        double v = 40; bool boosted = false;
        for (int i = 0; i < 60; ++i) { v += 2.5; s.setTarget(0, {v, v, v}); s.setTarget(1, {v, v, v}); drive(s, poll, p); if (s.cutBoost() > 0) boosted = true; }
        check("fade is not a cut", !boosted);
        LabSmoother q; settled(q, 0, {40, 40, 40}, p); settled(q, 1, {40, 40, 40}, p);
        q.setTarget(0, {250, 20, 20}); drive(q, poll, p);
        check("one of two zones is not a cut", q.cutBoost() == 0.0, q.cutBoost());
    }
    {   // very dark colours fade to neutral
        auto shaped = [](int r, int g, int b) { LabSmoother s; s.setTarget(0, {double(r), double(g), double(b)}); return s.targetLab(0); };
        auto chroma = [](const Vec3 &l) { return std::hypot(l[1], l[2]); };
        check("normal colour keeps its chroma", chroma(shaped(120, 30, 30)) > 40);
        double prev = 1e9;
        for (int v : {60, 40, 28, 20, 14, 10, 8, 6}) { const double c = chroma(shaped(v, v / 4, v / 4)); check("chroma falls with darkness", c <= prev + 1e-9, c); prev = c; }
        check("dim colour is nearly neutral", prev < 8, prev);
        near("black", chroma(shaped(2, 0, 0)), 0, 1e-9);
    }

    std::printf(failures ? "%d FAILURES\n" : "model OK (JS reference values and Android model checks passed)\n", failures);
    return failures ? 1 : 0;
}
