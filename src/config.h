// SPDX-License-Identifier: GPL-3.0-or-later
// Settings (~/.config/huesync/config.json) and bridge credentials (bridge.json, mode 0600).
#pragma once
#include <nlohmann/json.hpp>
#include <string>

using json = nlohmann::json;

struct Config {
    std::string area;                      // entertainment area name; empty = first area
    std::string output;                    // Wayland output name; empty = first non-eDP output
    double intensity = 0.375;              // 0..1 slider, 0.375 = official "Moderate"
    double brightness = 1.0;               // 0..1 multiplier on the streamed colour
    std::string colorSpace = "auto";       // auto | srgb | pq (how captured pixels are encoded)
    double referenceWhite = 203.0;         // nits that map to sRGB white when colorSpace is pq
    bool mediaOnly = false;                // sync only while a video/music/game plays
    bool autoStart = false;                // switch the sync on at login
    json zones = json::object();           // own zones: areaId -> { channelId -> [left, right, top, bottom] (0..1) }

    static std::string dir();              // ~/.config/huesync
    static Config load();
    void save() const;
};

struct Credentials {
    std::string bridgeIp, username, clientKeyHex;
    std::string pin;                       // SHA-256 of the bridge certificate's public key, learnt on first contact
    bool valid() const { return !bridgeIp.empty() && !username.empty() && !clientKeyHex.empty(); }
    static Credentials load();             // never logged or sent anywhere except to the bridge
    bool save() const;                     // atomic, mode 0600
    static void remove();
};

// small file helpers
bool readFile(const std::string &path, std::string &out);
bool writeFileAtomic(const std::string &path, const std::string &data, unsigned mode);
