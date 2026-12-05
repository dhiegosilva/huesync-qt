// SPDX-License-Identifier: GPL-3.0-or-later
#include "wlcapture.h"
#include <QDebug>
#include <algorithm>
#include <cmath>
#include <sys/mman.h>
#include <unistd.h>
#include <wayland-client.h>
#include "ext-foreign-toplevel-list-v1-client-protocol.h"
#include "ext-image-capture-source-v1-client-protocol.h"
#include "ext-image-copy-capture-v1-client-protocol.h"

namespace {
constexpr uint32_t FMT_ARGB8888 = 0, FMT_XRGB8888 = 1, FMT_XBGR8888 = 0x34324258, FMT_ABGR8888 = 0x34324241;
constexpr uint32_t FMT_XRGB2101010 = 0x30335258, FMT_XBGR2101010 = 0x30334258, FMT_ARGB2101010 = 0x30335241,
                   FMT_ABGR2101010 = 0x30334241;
constexpr int OUT_W = 160;

bool is10(uint32_t f) { return f == FMT_XRGB2101010 || f == FMT_XBGR2101010 || f == FMT_ARGB2101010 || f == FMT_ABGR2101010; }
bool is8(uint32_t f) { return f == FMT_ARGB8888 || f == FMT_XRGB8888 || f == FMT_XBGR8888 || f == FMT_ABGR8888; }
bool swapped(uint32_t f) { return f == FMT_XBGR8888 || f == FMT_ABGR8888 || f == FMT_XBGR2101010 || f == FMT_ABGR2101010; }

double pqToNits(double e) {   // SMPTE ST 2084 EOTF, e in 0..1
    const double m1 = 2610.0 / 16384, m2 = 2523.0 / 4096 * 128, c1 = 3424.0 / 4096, c2 = 2413.0 / 4096 * 32, c3 = 2392.0 / 4096 * 32;
    const double p = std::pow(e, 1 / m2);
    return 10000 * std::pow(std::max(p - c1, 0.0) / (c2 - c3 * p), 1 / m1);
}
}  // namespace

struct WlCallbacks {
    // wl_output
    static void outGeometry(void *, wl_output *, int32_t, int32_t, int32_t, int32_t, int32_t, const char *, const char *, int32_t) {}
    static void outMode(void *, wl_output *, uint32_t, int32_t, int32_t, int32_t) {}
    static void outDone(void *, wl_output *) {}
    static void outScale(void *, wl_output *, int32_t) {}
    static void outName(void *d, wl_output *o, const char *n) {
        for (auto &x : static_cast<WlCapture *>(d)->m_outs) if (x.o == o) x.name = QString::fromUtf8(n);
    }
    static void outDesc(void *, wl_output *, const char *) {}
    static constexpr wl_output_listener outL{outGeometry, outMode, outDone, outScale, outName, outDesc};
    // session
    static void sSize(void *d, ext_image_copy_capture_session_v1 *, uint32_t w, uint32_t h) {
        auto *s = static_cast<WlCapture *>(d); s->m_bw = w; s->m_bh = h;
    }
    static void sShm(void *d, ext_image_copy_capture_session_v1 *, uint32_t f) {
        auto *s = static_cast<WlCapture *>(d);
        // the compositor lists formats in order of preference: keep the first one we can read
        if (!s->m_haveFmt && (is8(f) || is10(f))) { s->m_fmt = f; s->m_haveFmt = true; }
    }
    static void sDmaDev(void *, ext_image_copy_capture_session_v1 *, wl_array *) {}
    static void sDmaFmt(void *, ext_image_copy_capture_session_v1 *, uint32_t, wl_array *) {}
    static void sDone(void *d, ext_image_copy_capture_session_v1 *) {
        auto *s = static_cast<WlCapture *>(d);
        if (!s->m_haveFmt) { s->fail(QStringLiteral("compositor offers no readable shm format")); return; }
        s->rebuildBuffer();
        s->m_sessionReady = true;
        s->m_haveFmt = false;   // the next constraints event announces its formats afresh
    }
    static void sStopped(void *d, ext_image_copy_capture_session_v1 *) { static_cast<WlCapture *>(d)->fail(QStringLiteral("capture stopped by the compositor (output removed?)")); }
    static constexpr ext_image_copy_capture_session_v1_listener sL{sSize, sShm, sDmaDev, sDmaFmt, sDone, sStopped};
    // frame
    static void fTransform(void *, ext_image_copy_capture_frame_v1 *, uint32_t) {}
    static void fDamage(void *, ext_image_copy_capture_frame_v1 *, int32_t, int32_t, int32_t, int32_t) {}
    static void fTime(void *, ext_image_copy_capture_frame_v1 *, uint32_t, uint32_t, uint32_t) {}
    static void fReady(void *d, ext_image_copy_capture_frame_v1 *f) {
        auto *s = static_cast<WlCapture *>(d);
        ext_image_copy_capture_frame_v1_destroy(f);
        s->m_frame = nullptr; s->m_inFlight = false; s->m_failures = 0;
        s->convert();
        emit s->frameReady();
    }
    static void fFailed(void *d, ext_image_copy_capture_frame_v1 *f, uint32_t reason) {
        auto *s = static_cast<WlCapture *>(d);
        ext_image_copy_capture_frame_v1_destroy(f);
        s->m_frame = nullptr; s->m_inFlight = false;
        if (reason == EXT_IMAGE_COPY_CAPTURE_FRAME_V1_FAILURE_REASON_STOPPED || ++s->m_failures > 30)
            s->fail(QStringLiteral("screen capture keeps failing (reason %1)").arg(reason));
        // buffer_constraints: a new constraints/done round follows, the next requestFrame() uses it
    }
    static constexpr ext_image_copy_capture_frame_v1_listener fL{fTransform, fDamage, fTime, fReady, fFailed};
    static constexpr wl_registry_listener rL{WlCapture::registryGlobal, [](void *, wl_registry *, uint32_t) {}};
};

WlCapture::WlCapture(QObject *parent) : QObject(parent) {
    m_pqLut.resize(1024);
    m_srgbLut.resize(4097);
    for (int i = 0; i <= 4096; ++i) m_srgbLut[i] = uint8_t(hs::linearToSrgb(i / 4096.0, true));
}

WlCapture::~WlCapture() { cleanup(); }

void WlCapture::registryGlobal(void *d, wl_registry *r, uint32_t id, const char *iface, uint32_t ver) {
    auto *s = static_cast<WlCapture *>(d);
    const QLatin1String i(iface);
    if (i == QLatin1String("wl_shm")) s->m_shm = static_cast<wl_shm *>(wl_registry_bind(r, id, &wl_shm_interface, 1));
    else if (i == QLatin1String("wl_output") && ver >= 4) {
        auto *o = static_cast<wl_output *>(wl_registry_bind(r, id, &wl_output_interface, 4));
        s->m_outs.push_back({o, QString()});
        wl_output_add_listener(o, &WlCallbacks::outL, s);
    } else if (i == QLatin1String(ext_output_image_capture_source_manager_v1_interface.name))
        s->m_srcMgr = static_cast<ext_output_image_capture_source_manager_v1 *>(
            wl_registry_bind(r, id, &ext_output_image_capture_source_manager_v1_interface, 1));
    else if (i == QLatin1String(ext_image_copy_capture_manager_v1_interface.name))
        s->m_capMgr = static_cast<ext_image_copy_capture_manager_v1 *>(
            wl_registry_bind(r, id, &ext_image_copy_capture_manager_v1_interface, 1));
}

bool WlCapture::start(const QString &outputName, const QString &colorSpace, double referenceWhite, QString *err) {
    cleanup();
    m_colorSpaceCfg = colorSpace;
    m_refWhite = referenceWhite;
    m_dp = wl_display_connect(nullptr);
    if (!m_dp) { if (err) *err = QStringLiteral("cannot connect to the Wayland compositor"); return false; }
    m_reg = wl_display_get_registry(m_dp);
    wl_registry_add_listener(m_reg, &WlCallbacks::rL, this);
    wl_display_roundtrip(m_dp);
    wl_display_roundtrip(m_dp);   // wl_output names arrive after binding
    if (!m_shm || !m_srcMgr || !m_capMgr) {
        if (err) *err = QStringLiteral("the compositor does not support ext-image-copy-capture-v1");
        cleanup();
        return false;
    }
    wl_output *out = nullptr;
    for (const auto &o : m_outs) {
        if (!outputName.isEmpty() && o.name == outputName) { out = o.o; m_outName = o.name; break; }
    }
    if (!out && outputName.isEmpty())   // default: first output that is not the built-in panel
        for (const auto &o : m_outs) if (!o.name.startsWith(QLatin1String("eDP"))) { out = o.o; m_outName = o.name; break; }
    if (!out && !m_outs.empty() && outputName.isEmpty()) { out = m_outs[0].o; m_outName = m_outs[0].name; }
    if (!out) {
        if (err) *err = QStringLiteral("output '%1' not found").arg(outputName);
        cleanup();
        return false;
    }
    auto *src = ext_output_image_capture_source_manager_v1_create_source(m_srcMgr, out);
    m_session = ext_image_copy_capture_manager_v1_create_session(m_capMgr, reinterpret_cast<ext_image_capture_source_v1 *>(src), 0);
    ext_image_copy_capture_session_v1_add_listener(m_session, &WlCallbacks::sL, this);
    while (!m_sessionReady && m_dp) { if (wl_display_dispatch(m_dp) < 0) { if (err) *err = QStringLiteral("Wayland connection lost"); cleanup(); return false; } }
    if (!m_dp) { if (err) *err = QStringLiteral("capture setup failed"); return false; }
    m_stopped = false;
    m_notifier = new QSocketNotifier(wl_display_get_fd(m_dp), QSocketNotifier::Read, this);
    connect(m_notifier, &QSocketNotifier::activated, this, &WlCapture::onReadable);
    return true;
}

void WlCapture::onReadable() {
    if (!m_dp) return;
    while (wl_display_prepare_read(m_dp) != 0) wl_display_dispatch_pending(m_dp);
    wl_display_flush(m_dp);
    if (wl_display_read_events(m_dp) < 0) { fail(QStringLiteral("Wayland connection lost")); return; }
    wl_display_dispatch_pending(m_dp);
}

void WlCapture::rebuildBuffer() {
    if (m_buf) { wl_buffer_destroy(m_buf); m_buf = nullptr; }
    if (m_map) { munmap(m_map, m_mapSize); m_map = nullptr; }
    if (m_fd >= 0) { close(m_fd); m_fd = -1; }
    const size_t stride = size_t(m_bw) * 4;
    m_mapSize = stride * m_bh;
    m_fd = memfd_create("huesync-capture", 0);
    if (m_fd < 0 || ftruncate(m_fd, off_t(m_mapSize)) < 0) { fail(QStringLiteral("cannot allocate the capture buffer")); return; }
    m_map = mmap(nullptr, m_mapSize, PROT_READ | PROT_WRITE, MAP_SHARED, m_fd, 0);
    wl_shm_pool *pool = wl_shm_create_pool(m_shm, m_fd, int32_t(m_mapSize));
    m_buf = wl_shm_pool_create_buffer(pool, 0, int32_t(m_bw), int32_t(m_bh), int32_t(stride), m_fmt);
    wl_shm_pool_destroy(pool);
    m_pq = m_colorSpaceCfg == QLatin1String("pq") || (m_colorSpaceCfg == QLatin1String("auto") && is10(m_fmt));
    if (m_pq)
        for (int c = 0; c < 1024; ++c) m_pqLut[c] = float(pqToNits(c / 1023.0) / m_refWhite);
}

void WlCapture::requestFrame() {
    if (m_stopped || m_inFlight || !m_session || !m_buf) return;
    m_inFlight = true;
    m_frame = ext_image_copy_capture_session_v1_create_frame(m_session);
    ext_image_copy_capture_frame_v1_add_listener(m_frame, &WlCallbacks::fL, this);
    ext_image_copy_capture_frame_v1_attach_buffer(m_frame, m_buf);
    ext_image_copy_capture_frame_v1_damage_buffer(m_frame, 0, 0, int32_t(m_bw), int32_t(m_bh));
    ext_image_copy_capture_frame_v1_capture(m_frame);
    wl_display_flush(m_dp);
}

// Downscale to OUT_W wide: 2x2 samples per output pixel. PQ is averaged in linear light.
void WlCapture::convert() {
    const int W = OUT_W, H = std::max(1, int(std::lround(double(m_bh) * W / m_bw)));
    m_image.width = W;
    m_image.height = H;
    m_image.rgb.resize(size_t(W) * H * 3);
    const auto *px = static_cast<const uint32_t *>(m_map);
    const bool ten = is10(m_fmt), sw = swapped(m_fmt);
    const double sx = double(m_bw) / W, sy = double(m_bh) / H;
    const double offs[2] = {0.25, 0.75};
    for (int y = 0; y < H; ++y) {
        for (int x = 0; x < W; ++x) {
            double acc[3] = {0, 0, 0};
            for (double oy : offs) for (double ox : offs) {
                const uint32_t v = px[size_t((y + oy) * sy) * m_bw + size_t((x + ox) * sx)];
                int c[3];   // r, g, b codes
                if (ten) { c[0] = (v >> 20) & 1023; c[1] = (v >> 10) & 1023; c[2] = v & 1023; if (sw) std::swap(c[0], c[2]); }
                else { c[0] = (v >> 16) & 255; c[1] = (v >> 8) & 255; c[2] = v & 255; if (sw) std::swap(c[0], c[2]); }
                if (m_pq) for (int k = 0; k < 3; ++k) acc[k] += m_pqLut[c[k]];
                else for (int k = 0; k < 3; ++k) acc[k] += ten ? c[k] / 4.0 : c[k];
            }
            uint8_t *o = &m_image.rgb[(size_t(y) * W + x) * 3];
            if (m_pq) {
                // BT.2020 -> BT.709 primaries, then scale (keeping the hue) if brighter than reference white
                const double r2 = acc[0] / 4, g2 = acc[1] / 4, b2 = acc[2] / 4;
                double r = 1.6605 * r2 - 0.5876 * g2 - 0.0728 * b2;
                double g = -0.1246 * r2 + 1.1329 * g2 - 0.0083 * b2;
                double b = -0.0182 * r2 - 0.1006 * g2 + 1.1187 * b2;
                const double m = std::max({r, g, b});
                if (m > 1) { r /= m; g /= m; b /= m; }
                const double ch[3] = {r, g, b};
                for (int k = 0; k < 3; ++k) o[k] = m_srgbLut[int(std::lround(std::clamp(ch[k], 0.0, 1.0) * 4096))];
            } else {
                for (int k = 0; k < 3; ++k) o[k] = uint8_t(std::lround(acc[k] / 4));
            }
        }
    }
}

void WlCapture::fail(const QString &why) {
    if (m_stopped) return;
    m_stopped = true;
    emit failed(why);
}

void WlCapture::stop() { m_stopped = true; cleanup(); }

void WlCapture::cleanup() {
    delete m_notifier; m_notifier = nullptr;
    if (m_frame) { ext_image_copy_capture_frame_v1_destroy(m_frame); m_frame = nullptr; }
    if (m_session) { ext_image_copy_capture_session_v1_destroy(m_session); m_session = nullptr; }
    if (m_buf) { wl_buffer_destroy(m_buf); m_buf = nullptr; }
    if (m_map) { munmap(m_map, m_mapSize); m_map = nullptr; }
    if (m_fd >= 0) { close(m_fd); m_fd = -1; }
    if (m_dp) { wl_display_flush(m_dp); wl_display_disconnect(m_dp); m_dp = nullptr; }
    m_reg = nullptr; m_shm = nullptr; m_srcMgr = nullptr; m_capMgr = nullptr;
    m_outs.clear();
    m_sessionReady = m_inFlight = m_haveFmt = false;
    m_failures = 0;
}
