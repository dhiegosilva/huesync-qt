// SPDX-License-Identifier: GPL-3.0-or-later
#include "config.h"
#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <unistd.h>

namespace fs = std::filesystem;

bool readFile(const std::string &path, std::string &out) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    std::ostringstream ss;
    ss << f.rdbuf();
    out = ss.str();
    return true;
}

bool writeFileAtomic(const std::string &path, const std::string &data, unsigned mode) {
    std::error_code ec;
    fs::create_directories(fs::path(path).parent_path(), ec);
    const std::string tmp = path + ".tmp";
    ::unlink(tmp.c_str());
    const int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, mode);
    if (fd < 0) return false;
    size_t off = 0;
    while (off < data.size()) {
        const ssize_t n = ::write(fd, data.data() + off, data.size() - off);
        if (n <= 0) { ::close(fd); ::unlink(tmp.c_str()); return false; }
        off += size_t(n);
    }
    ::fsync(fd);
    ::close(fd);
    if (::rename(tmp.c_str(), path.c_str()) != 0) { ::unlink(tmp.c_str()); return false; }
    return true;
}

std::string Config::dir() {
    if (const char *x = std::getenv("XDG_CONFIG_HOME"); x && *x) return std::string(x) + "/huesync";
    const char *h = std::getenv("HOME");
    return std::string(h ? h : ".") + "/.config/huesync";
}

static json parseFile(const std::string &path) {
    std::string s;
    if (!readFile(path, s)) return json::object();
    json j = json::parse(s, nullptr, false);
    return j.is_object() ? j : json::object();
}

Config Config::load() {
    Config c;
    const json o = parseFile(dir() + "/config.json");
    auto str = [&](const char *k, std::string &v) { if (o.contains(k) && o[k].is_string()) v = o[k].get<std::string>(); };
    auto num = [&](const char *k, double &v) { if (o.contains(k) && o[k].is_number()) v = o[k].get<double>(); };
    auto flag = [&](const char *k, bool &v) { if (o.contains(k) && o[k].is_boolean()) v = o[k].get<bool>(); };
    str("area", c.area); str("output", c.output); str("colorSpace", c.colorSpace);
    num("intensity", c.intensity); num("brightness", c.brightness); num("referenceWhite", c.referenceWhite);
    flag("mediaOnly", c.mediaOnly); flag("autoStart", c.autoStart);
    if (o.contains("zones") && o["zones"].is_object()) c.zones = o["zones"];
    return c;
}

void Config::save() const {
    const json o{{"area", area}, {"output", output}, {"intensity", intensity}, {"brightness", brightness},
                 {"colorSpace", colorSpace}, {"referenceWhite", referenceWhite}, {"mediaOnly", mediaOnly},
                 {"autoStart", autoStart}, {"zones", zones}};
    writeFileAtomic(dir() + "/config.json", o.dump(2) + "\n", 0644);
}

Credentials Credentials::load() {
    const json o = parseFile(Config::dir() + "/bridge.json");
    auto s = [&](const char *k) { return o.contains(k) && o[k].is_string() ? o[k].get<std::string>() : std::string(); };
    return {s("bridge_ip"), s("username"), s("clientkey"), s("pin")};
}

bool Credentials::save() const {
    const json o{{"bridge_ip", bridgeIp}, {"username", username}, {"clientkey", clientKeyHex}, {"pin", pin}};
    return writeFileAtomic(Config::dir() + "/bridge.json", o.dump(2) + "\n", 0600);
}

void Credentials::remove() { ::unlink((Config::dir() + "/bridge.json").c_str()); }
