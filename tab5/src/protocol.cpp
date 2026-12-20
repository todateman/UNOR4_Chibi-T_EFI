#include "protocol.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <memory>

const char* const TELEMETRY_CSV_HEADER =
    "seq,ms,rpm,inj_ms,ign_ca,speed_kmh,ne_deg,map_row,eng_on,out_of_range,inj_end_ca\n";

static std::vector<std::string> split(const std::string& s, char sep) {
  std::vector<std::string> out;
  size_t a = 0, b;
  while ((b = s.find(sep, a)) != std::string::npos) { out.push_back(s.substr(a, b - a)); a = b + 1; }
  out.push_back(s.substr(a));
  return out;
}

static bool toDouble(const std::string& s, double& v) {
  char* e;
  v = strtod(s.c_str(), &e);
  return e != s.c_str() && *e == '\0';
}

LineKind classifyLine(const std::string& s) {
  if (s.find('\t') != std::string::npos) return LineKind::Telemetry;
  if (s.compare(0, 2, "OK") == 0)  return LineKind::AckOk;
  if (s.compare(0, 3, "ERR") == 0) return LineKind::AckErr;
  return LineKind::Body;
}

bool parseTelemetry(const std::string& line, Telemetry& out) {
  const auto p = split(line, '\t');
  Telemetry t;
  double v[10];
  if (p[0] == "T") {
    if (p.size() != 11) return false;
    for (int i = 0; i < 10; i++) if (!toDouble(p[i + 1], v[i])) return false;
    t.seq = (uint32_t)v[0]; t.ms = (uint32_t)v[1];
    t.rpm = (int)v[2]; t.inj01 = (int)v[3]; t.ign = (int)v[4]; t.end = (int)v[5];
    t.spd01 = (int)v[6]; t.ne = (int)v[7]; t.row = (int)v[8]; t.flags = (int)v[9];
  } else if (p.size() == 9) {   // 旧書式: rpm inj_ms ign speed dist gas fuel work ne
    for (int i = 0; i < 9; i++) if (!toDouble(p[i], v[i])) return false;
    t.rpm = (int)v[0]; t.inj01 = (int)lround(v[1] * 10); t.ign = (int)v[2];
    t.spd01 = (int)lround(v[3] * 10); t.ne = (int)v[8];
    t.legacy = true;
  } else {
    return false;
  }
  out = t;
  return true;
}

EcuInfo parseInfo(const std::vector<std::string>& body) {
  EcuInfo o;
  for (const auto& line : body) {
    if (line.compare(0, 5, "INFO ") != 0) continue;
    for (const auto& tok : split(line.substr(5), ' ')) {
      const size_t eq = tok.find('=');
      if (eq == std::string::npos) continue;
      const std::string k = tok.substr(0, eq), v = tok.substr(eq + 1);
      if (k == "src") o.src = v;
      else if (k == "rows") o.rows = atoi(v.c_str());
      else if (k == "crc") { o.crc = (uint16_t)strtoul(v.c_str(), nullptr, 16); o.valid = true; }
      else if (k == "eeprom") o.eeprom = v;
      else if (k == "rpm") o.rpm = atoi(v.c_str());
      else if (k == "eng") o.eng = v;
    }
  }
  return o;
}

Rows parseDump(const std::vector<std::string>& body) {
  Rows rows;
  for (const auto& line : body) {
    Row r;
    if (sscanf(line.c_str(), "%d,%d,%d,%d", &r.v[0], &r.v[1], &r.v[2], &r.v[3]) == 4) rows.push_back(r);
  }
  return rows;
}

EcuVersion parseVersion(const std::string& ack) {   // "OK VER 1.4.0 proto=5"
  EcuVersion v;
  const auto p = split(ack, ' ');
  if (p.size() > 2) v.fw = p[2];
  for (const auto& t : p) if (t.compare(0, 6, "proto=") == 0) v.proto = atoi(t.c_str() + 6);
  return v;
}

void Dwell::add(const Telemetry& t) {
  const Telemetry p = prev_;
  const bool had = hasPrev_;
  prev_ = t;
  hasPrev_ = true;
  if (!had || t.legacy) return;
  if (((p.seq + 1) & 0xFFFF) != (t.seq & 0xFFFF)) return;
  if (t.row < 0 || t.row >= MAP_MAX_ENTRIES) return;
  const double dt = (double)t.ms - (double)p.ms;
  if (dt <= 0 || dt > 500) return;
  ms_[t.row] += dt;
}

float Dwell::normalized(int row) const {
  double m = 0;
  for (double v : ms_) if (v > m) m = v;
  if (m <= 0 || row < 0 || row >= MAP_MAX_ENTRIES) return 0;
  return (float)(log1p(ms_[row]) / log1p(m));
}

std::string telemetryCsvLine(const Telemetry& t) {
  char b[128];
  snprintf(b, sizeof(b), "%lu,%lu,%d,%.1f,%d,%.1f,%d,%d,%d,%d,", (unsigned long)t.seq, (unsigned long)t.ms,
           t.rpm, t.inj01 / 10.0, t.ign, t.spd01 / 10.0, t.ne, t.row, t.engOn(), t.outOfRange());
  std::string s = b;
  if (t.end >= 0) s += std::to_string(t.end);
  return s + "\n";
}

//-----------------------------------------------------------------------------
// EcuClient
//-----------------------------------------------------------------------------
// MAP SAVE などデータフラッシュを触るものは応答が遅い
uint32_t commandTimeout(const std::string& s) {
  if (s == "MAP SAVE" || s == "MAP LOAD" || s == "MAP DEFAULT") return 10000;
  return 3000;
}

void EcuClient::send(const std::string& line, Done done) {
  queue_.push_back({ line, std::move(done) });
}

void EcuClient::sendAll(std::vector<std::string> lines, SeqDone done) {
  auto list = std::make_shared<std::vector<std::string>>(std::move(lines));
  auto step = std::make_shared<std::function<void(size_t)>>();
  std::weak_ptr<std::function<void(size_t)>> weak = step;   // 自分自身を握って漏れないように
  *step = [this, list, weak, done](size_t i) {
    auto self = weak.lock();
    send((*list)[i], [list, self, done, i](const Reply& r) {
      if (!r.ok) { done(false, i, r); return; }
      if (i + 1 == list->size()) { done(true, i + 1, r); return; }
      (*self)(i + 1);
    });
  };
  if (list->empty()) { done(true, 0, {}); return; }
  (*step)(0);
}

void EcuClient::finish(Reply r) {
  active_ = false;
  Done done = std::move(cur_.done);   // done の中で send() されてもよいように先に外す
  cur_ = {};
  r.body.swap(body_);
  body_.clear();
  if (done) done(r);
}

void EcuClient::reset(const char* reason) {
  rx_.clear();
  skipLine_ = quiet_ = false;
  std::deque<Cmd> dropped;
  dropped.swap(queue_);
  const Reply r{ false, true, reason, {} };
  if (active_) finish(r);
  for (auto& c : dropped) if (c.done) c.done(r);
}

void EcuClient::dispatch(const std::string& line) {
  const LineKind kind = classifyLine(line);
  if (kind == LineKind::Telemetry) {
    Telemetry t;
    if (onTelemetry && parseTelemetry(line, t)) onTelemetry(t);
    return;
  }
  if (quiet_) return;   // 時間切れにしたコマンドの、遅れて届いた応答
  if (!active_ || !written_) {
    if (onNotice) onNotice(line);
    return;
  }
  if (kind == LineKind::Body) {
    if (body_.size() < 128) body_.push_back(line);
    return;
  }
  finish({ kind == LineKind::AckOk, false, line, {} });
}

void EcuClient::poll(uint32_t now) {
  now_ = now;
  char buf[512];
  size_t n;
  while ((n = link_.read(buf, sizeof(buf))) > 0) {
    for (size_t i = 0; i < n; i++) {
      const char c = buf[i];
      if (c == '\n' || c == '\r') {
        if (!skipLine_ && !rx_.empty()) {
          const std::string line = rx_;
          rx_.clear();
          dispatch(line);
        }
        rx_.clear();
        skipLine_ = false;
      } else if (rx_.size() < 256) {
        rx_ += c;
      } else {
        skipLine_ = true;   // 行が長すぎる。改行まで捨てる
      }
    }
  }

  if (quiet_ && (int32_t)(now - quietUntil_) >= 0) quiet_ = false;

  if (active_) {
    if (!written_ && link_.write(cur_.line.c_str(), cur_.line.size())) { written_ = true; startMs_ = now; }
    if (now - startMs_ > commandTimeout(cur_.line)) {
      // 続きのコマンドに遅れた応答が対応付くと危険なので、しばらく応答を捨ててから再開する
      quiet_ = true;
      quietUntil_ = now + 500;
      finish({ false, true, "応答がありません", {} });
    }
    return;
  }
  if (!quiet_ && !queue_.empty()) {
    cur_ = std::move(queue_.front());
    queue_.pop_front();
    cur_.line += '\n';   // 終端は LF だけ（CRLF だと空行ができる）
    active_ = true;
    startMs_ = now;
    body_.clear();
    written_ = link_.write(cur_.line.c_str(), cur_.line.size());
  }
}
