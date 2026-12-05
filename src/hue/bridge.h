// SPDX-License-Identifier: GPL-3.0-or-later
// Philips Hue bridge REST API v2. Every call blocks (up to a few seconds), so the daemon runs them on its
// worker thread; one Bridge object is only ever used from that thread.
#pragma once
#include <string>
#include <vector>
#include "../config.h"
#include "../model/huesync_model.h"

struct ChannelInfo {
    int id = 0;
    std::string name;       // the lamp's name; gradient lamps get "Strip 1", "Strip 2", ...
    std::string deviceId;   // for "identify"
};

struct AreaInfo {
    std::string id, name;
    std::vector<hs::Channel> channels;
    std::vector<ChannelInfo> info;          // same order as channels
    std::vector<std::string> lightIds;
};

class Bridge {
public:
    bool load(std::string *err);                           // reads bridge.json
    void forget() { m_cred = {}; m_appId.clear(); }
    const Credentials &cred() const { return m_cred; }
    std::string applicationId(std::string *err);           // identity for the DTLS PSK
    std::string clientKey() const;                         // raw PSK bytes
    std::vector<AreaInfo> areas(std::string *err);
    bool setStreaming(const std::string &areaId, bool on, std::string *err);
    std::string name();                                    // from /api/config (no key needed)
    bool identify(const std::string &deviceId, std::string *err);
    std::vector<json> snapshotLights(const std::vector<std::string> &ids, std::string *err);
    void restoreLights(const std::vector<json> &snapshot);   // best effort

    enum class PairResult { Paired, ButtonNotPressed, Failed };
    // One attempt: the bridge answers "link button not pressed" until the button was pressed. On success the
    // credentials (with the bridge's key pin) are stored in bridge.json.
    static PairResult tryPair(const std::string &ip, std::string *err);
    static bool pair(const std::string &ip, int timeoutSec, std::string *err);   // loops tryPair (command line)

private:
    json request(const std::string &method, const std::string &path, const json &body, std::string *err, std::string *appId = nullptr);
    Credentials m_cred;
    std::string m_appId;
};
