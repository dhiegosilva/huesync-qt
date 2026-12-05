// SPDX-License-Identifier: GPL-3.0-or-later
// Screen capture of one Wayland output with ext-image-copy-capture-v1 (no portal, no dialog;
// wlroots compositors such as labwc/sway/Hyprland, KDE). Frames are downscaled to ~160 px wide
// 8-bit sRGB images; 10-bit PQ (HDR) outputs are tone mapped (PQ -> linear -> BT.709 -> sRGB).
#pragma once
#include <QObject>
#include <QSocketNotifier>
#include <QStringList>
#include "../model/huesync_model.h"

struct wl_display;
struct wl_registry;
struct wl_shm;
struct wl_output;
struct wl_buffer;
struct ext_output_image_capture_source_manager_v1;
struct ext_image_copy_capture_manager_v1;
struct ext_image_copy_capture_session_v1;
struct ext_image_copy_capture_frame_v1;

class WlCapture : public QObject {
    Q_OBJECT
public:
    explicit WlCapture(QObject *parent = nullptr);
    ~WlCapture() override;
    // colorSpace: auto | srgb | pq ; referenceWhite: nits that become sRGB white for pq
    bool start(const QString &outputName, const QString &colorSpace, double referenceWhite, QString *err);
    void stop();
    void requestFrame();                     // asks for one frame; frameReady() follows
    const hs::Image &image() const { return m_image; }
    QString outputName() const { return m_outName; }
    bool isPq() const { return m_pq; }

signals:
    void frameReady();
    void failed(const QString &why);

private:
    struct Out { wl_output *o; QString name; };
    static void registryGlobal(void *, wl_registry *, uint32_t, const char *, uint32_t);
    void onReadable();
    void rebuildBuffer();
    void convert();
    void fail(const QString &why);
    void cleanup();

    wl_display *m_dp = nullptr;
    wl_registry *m_reg = nullptr;
    wl_shm *m_shm = nullptr;
    ext_output_image_capture_source_manager_v1 *m_srcMgr = nullptr;
    ext_image_copy_capture_manager_v1 *m_capMgr = nullptr;
    ext_image_copy_capture_session_v1 *m_session = nullptr;
    ext_image_copy_capture_frame_v1 *m_frame = nullptr;
    wl_buffer *m_buf = nullptr;
    QSocketNotifier *m_notifier = nullptr;
    std::vector<Out> m_outs;
    QStringList m_formats;
    uint32_t m_bw = 0, m_bh = 0, m_fmt = 0;
    bool m_haveFmt = false, m_sessionReady = false, m_inFlight = false, m_stopped = true;
    void *m_map = nullptr;
    size_t m_mapSize = 0;
    int m_fd = -1;
    int m_failures = 0;
    QString m_outName, m_colorSpaceCfg;
    double m_refWhite = 203;
    bool m_pq = false;
    hs::Image m_image;
    std::vector<float> m_pqLut;      // 10-bit code -> linear, 1.0 = reference white
    std::vector<uint8_t> m_srgbLut;  // 0..4095 linear -> sRGB 8-bit

    friend struct WlCallbacks;
};
