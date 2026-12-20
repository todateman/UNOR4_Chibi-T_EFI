// src/map_console.cpp と src/map_store.cpp の挙動をまねる偽の ECU（テスト専用）。
#pragma once
#include <cstring>
#include <map>
#include "../src/app.h"

struct FakeEcu : EcuLink {
  Rows map, eeprom, staging;
  std::string src = "EEPROM", in, out;
  bool sess = false, eng = false, telem = false, mute = false, stuck = false;
  int rpm = 0, proto = 5, failSetAfter = -1, engineRunningReplies = 0;
  bool corrupt = false;             // SET を 1 行だけ取り違える
  uint32_t id = 1, seq = 0, ms = 0;
  std::vector<std::string> log;     // 受け取った行

  uint32_t session() const override { return id; }
  size_t read(char* b, size_t n) override {
    n = std::min(n, out.size());
    memcpy(b, out.data(), n);
    out.erase(0, n);
    return n;
  }
  bool write(const char* b, size_t n) override {
    if (stuck) return false;
    in.append(b, n);
    size_t e;
    while ((e = in.find('\n')) != std::string::npos) { const std::string l = in.substr(0, e); in.erase(0, e + 1); if (!l.empty()) line(l); }
    return true;
  }
  void ok(const std::string& s) { out += "OK " + s + "\r\n"; }
  void err(const std::string& s) { out += "ERR " + s + "\r\n"; }
  void step(uint32_t now) {
    ms = now;
    if (!telem || sess || mute) return;
    const int r = rowForRpm(map, rpm);
    char b[128];
    snprintf(b, sizeof b, "T\t%u\t%u\t%d\t%d\t%d\t%d\t0\t0\t%d\t%d\n", ++seq, ms, rpm, r < 0 ? 0 : map[r].inj(),
             r < 0 ? 0 : map[r].ign(), r < 0 ? 0 : map[r].end(), r < 0 ? 255 : r, (eng ? 1 : 0) | (r < 0 ? 8 : 0));
    out += b;
  }
  void line(const std::string& l) {
    log.push_back(l);
    if (mute) return;
    Row r;
    char b[64];
    if (l == "MAP?") {
      out += std::string(CSV_HEADER) + "\r\n";
      for (auto& x : map) { snprintf(b, sizeof b, "%d,%d,%d,%d\r\n", x.v[0], x.v[1], x.v[2], x.v[3]); out += b; }
      ok("ROWS " + std::to_string(map.size()));
    } else if (l == "MAP INFO") {
      snprintf(b, sizeof b, "%X", crc16(map));
      out += "INFO src=" + src + " rows=" + std::to_string(map.size()) + " crc=0x" + b + " eeprom=VALID rpm=" +
             std::to_string(rpm) + " eng=" + (eng ? "ON" : "OFF") + "\r\n";
      ok("INFO");
    } else if (l == "MAP BEGIN") { sess = true; staging.clear(); ok("BEGIN");
    } else if (l == "MAP ABORT") { sess = false; ok("ABORTED");
    } else if (l == "MAP END") {
      sess = false;
      if (validate(staging) != MapErr::None) { err("RPM_NOT_ASCENDING"); return; }
      map = staging; src = "SERIAL"; ok("APPLIED " + std::to_string(map.size()));
    } else if (sscanf(l.c_str(), "MAP SET %d %d %d %d", &r.v[0], &r.v[1], &r.v[2], &r.v[3]) == 4) {
      if (failSetAfter == 0) { err("SET_REJECTED"); return; }
      if (failSetAfter > 0) failSetAfter--;
      if (corrupt) { r.v[1]++; corrupt = false; }
      bool hit = false;
      for (auto& x : map) if (x.rpm() == r.rpm()) { x = r; hit = true; }
      if (!hit) map = insertRow(map, r);
      src = "SERIAL"; ok("SET");
    } else if (l == "MAP SAVE") {
      if (eng || rpm || engineRunningReplies-- > 0) { err("ENGINE_RUNNING"); return; }
      ok(eeprom == map ? "UNCHANGED" : "SAVED"); eeprom = map; src = "EEPROM";
    } else if (l == "MAP LOAD") { map = eeprom; src = "EEPROM"; ok("LOADED");
    } else if (l == "VER") {
      if (proto < 2) err("UNKNOWN_COMMAND"); else ok("VER 1.4.0 proto=" + std::to_string(proto));
    } else if (l.compare(0, 8, "TELEM ON") == 0) { telem = true; ok("TELEM ON 100");
    } else if (sess && sscanf(l.c_str(), "%d,%d,%d,%d", &r.v[0], &r.v[1], &r.v[2], &r.v[3]) == 4) {
      staging.push_back(r); ok("ROW " + std::to_string(staging.size()));
    } else err("UNKNOWN_COMMAND");
  }
  int count(const std::string& prefix) const {
    int n = 0;
    for (auto& l : log) if (l.compare(0, prefix.size(), prefix) == 0) n++;
    return n;
  }
};

struct FakeSd : Storage {
  std::map<std::string, std::string> f;
  bool present = true, full = false;
  bool ready() override { return present; }
  std::vector<std::string> listCsv() override { std::vector<std::string> v; for (auto& x : f) v.push_back(x.first); return v; }
  bool read(const std::string& n, std::string& o) override { if (!f.count(n)) return false; o = f[n]; return true; }
  bool write(const std::string& n, const std::string& d) override { if (full) return false; f[n] = d; return true; }
  bool append(const std::string& n, const std::string& d) override { if (full) return false; f[n] += d; return true; }
  bool exists(const std::string& n) override { return f.count(n) > 0; }
};
