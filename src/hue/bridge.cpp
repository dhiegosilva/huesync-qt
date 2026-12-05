// SPDX-License-Identifier: GPL-3.0-or-later
#include "bridge.h"
#include <chrono>
#include <map>
#include <thread>
#include <unistd.h>
#include "net.h"

bool Bridge::load(std::string *err) {
    m_cred = Credentials::load();
    if (m_cred.valid()) return true;
    if (err) *err = "not paired with a Hue bridge (no ~/.config/huesync/bridge.json)";
    return false;
}

std::string Bridge::clientKey() const { return hexToBytes(m_cred.clientKeyHex); }

json Bridge::request(const std::string &method, const std::string &path, const json &body, std::string *err, std::string *appId) {
    std::string pin = m_cred.pin;
    const HttpResult r = httpsRequest(m_cred.bridgeIp, method, path, body.is_null() ? std::string() : body.dump(), m_cred.username, &pin);
    if (!r.error.empty()) { if (err) *err = r.error; return json(); }
    if (m_cred.pin.empty() && !pin.empty()) { m_cred.pin = pin; m_cred.save(); }   // trust on first use
    if (appId) *appId = r.appId;
    json j = json::parse(r.body, nullptr, false);
    if (j.is_discarded()) { if (err) *err = "unexpected answer from the bridge (HTTP " + std::to_string(r.status) + ")"; return json(); }
    return j;
}

std::string Bridge::applicationId(std::string *err) {
    if (m_appId.empty()) request("GET", "/auth/v1", nullptr, err, &m_appId);
    return m_appId;
}

static std::string str(const json &j, const char *k) { return j.contains(k) && j[k].is_string() ? j[k].get<std::string>() : std::string(); }

std::vector<AreaInfo> Bridge::areas(std::string *err) {
    std::vector<AreaInfo> out;
    std::string firstErr;
    const json r = request("GET", "/clip/v2/resource/entertainment_configuration", nullptr, &firstErr);
    if (!firstErr.empty()) { if (err) *err = firstErr; return out; }   // unreachable: do not wait for more timeouts
    // entertainment service id -> device id, device id -> lamp name: to label the channels
    std::map<std::string, std::string> deviceName, ownerOf;
    std::string e;
    const json dev = request("GET", "/clip/v2/resource/device", nullptr, &e);
    for (const auto &d : dev.value("data", json::array()))
        deviceName[str(d, "id")] = d.contains("metadata") ? str(d["metadata"], "name") : std::string();
    const json ent = request("GET", "/clip/v2/resource/entertainment", nullptr, &e);
    for (const auto &d : ent.value("data", json::array()))
        ownerOf[str(d, "id")] = d.contains("owner") ? str(d["owner"], "rid") : std::string();
    for (const auto &o : r.value("data", json::array())) {
        AreaInfo a;
        a.id = str(o, "id");
        a.name = o.contains("metadata") ? str(o["metadata"], "name") : std::string();
        for (const auto &c : o.value("channels", json::array())) {
            const int id = c.value("channel_id", 0);
            const json p = c.value("position", json::object());
            a.channels.push_back({id, p.value("x", 0.0), p.value("y", 0.0), p.value("z", 0.0)});
            std::string rid;
            const json members = c.value("members", json::array());
            if (!members.empty() && members[0].contains("service")) rid = str(members[0]["service"], "rid");
            const std::string devId = ownerOf[rid];
            a.info.push_back({id, deviceName[devId], devId});
        }
        // gradient lamps have several channels with the same name: number their segments
        std::map<std::string, int> total, seen;
        for (const auto &ci : a.info) total[ci.name]++;
        for (auto &ci : a.info) if (!ci.name.empty() && total[ci.name] > 1) ci.name += " " + std::to_string(++seen[ci.name]);
        for (const auto &l : o.value("light_services", json::array())) a.lightIds.push_back(str(l, "rid"));
        out.push_back(std::move(a));
    }
    return out;
}

bool Bridge::setStreaming(const std::string &areaId, bool on, std::string *err) {
    std::string e;
    const json r = request("PUT", "/clip/v2/resource/entertainment_configuration/" + areaId, json{{"action", on ? "start" : "stop"}}, &e);
    if (!e.empty()) { if (err) *err = e; return false; }
    const json errs = r.value("errors", json::array());
    if (!errs.empty()) { if (err) *err = str(errs[0], "description"); return false; }
    return true;
}

std::string Bridge::name() {
    std::string e;
    return str(request("GET", "/api/config", nullptr, &e), "name");
}

bool Bridge::identify(const std::string &deviceId, std::string *err) {
    std::string e;
    request("PUT", "/clip/v2/resource/device/" + deviceId, json{{"identify", {{"action", "identify"}}}}, &e);
    if (!e.empty() && err) *err = e;
    return e.empty();
}

std::vector<json> Bridge::snapshotLights(const std::vector<std::string> &ids, std::string *err) {
    std::vector<json> out;
    for (const auto &id : ids) {
        const json d = request("GET", "/clip/v2/resource/light/" + id, nullptr, err).value("data", json::array());
        if (!d.empty()) out.push_back(d[0]);
    }
    return out;
}

void Bridge::restoreLights(const std::vector<json> &snapshot) {
    for (const auto &l : snapshot) {
        json body{{"on", l.value("on", json::object())},
                  {"dimming", {{"brightness", l.value("dimming", json::object()).value("brightness", 100.0)}}}};
        const json ct = l.value("color_temperature", json::object());
        if (ct.contains("mirek") && !ct["mirek"].is_null()) body["color_temperature"] = {{"mirek", ct["mirek"]}};
        else if (l.contains("color") && l["color"].contains("xy")) body["color"] = {{"xy", l["color"]["xy"]}};
        std::string e;
        request("PUT", "/clip/v2/resource/light/" + str(l, "id"), body, &e);
    }
}

Bridge::PairResult Bridge::tryPair(const std::string &ip, std::string *err) {
    char host[64] = "linux";
    ::gethostname(host, sizeof host);
    std::string pin;   // first contact: learn the key
    const json body{{"devicetype", "huesync#" + std::string(host).substr(0, 19)}, {"generateclientkey", true}};
    const HttpResult r = httpsRequest(ip, "POST", "/api", body.dump(), "", &pin, 4000);
    if (!r.error.empty()) { if (err) *err = r.error; return PairResult::Failed; }
    const json j = json::parse(r.body, nullptr, false);
    if (!j.is_array() || j.empty()) { if (err) *err = "unexpected answer from the bridge"; return PairResult::Failed; }
    if (j[0].contains("success")) {
        const json s = j[0]["success"];
        Credentials c{ip, str(s, "username"), str(s, "clientkey"), pin};
        if (!c.valid() || !c.save()) { if (err) *err = "cannot write bridge.json"; return PairResult::Failed; }
        return PairResult::Paired;
    }
    const json e = j[0].value("error", json::object());
    if (err) *err = str(e, "description").empty() ? "link button not pressed" : str(e, "description");
    return e.value("type", 0) == 101 ? PairResult::ButtonNotPressed : PairResult::Failed;
}

bool Bridge::pair(const std::string &ip, int timeoutSec, std::string *err) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(timeoutSec);
    std::string last;
    while (std::chrono::steady_clock::now() < end) {
        const PairResult r = tryPair(ip, &last);
        if (r == PairResult::Paired) return true;
        if (r == PairResult::Failed) { if (err) *err = last; return false; }
        std::this_thread::sleep_for(std::chrono::seconds(2));
    }
    if (err) *err = last.empty() ? "link button not pressed" : last;
    return false;
}
