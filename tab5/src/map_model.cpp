#include "map_model.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>

const char* const CSV_HEADER = "RPM,  INJ(0.1msec), IGN(CA), INJ_END(CA)";

static const FieldMeta META[FIELD_COUNT] = {
  // header      name          unit   min max                 digits cyclic    live yTicks
  { "RPM",       "RPM",        "rpm", 1,  MAP_RPM_MAX,        0,     0,        0,   0 },
  { "噴射 ms",   "噴射時間",   "ms",  0,  MAP_INJ_MAX,        1,     0,        10,  5 },
  { "進角 CA",   "点火進角",   "CA",  0,  MAP_IGN_CA_MAX,     0,     0,        5,   6 },
  { "終了 CA",   "噴射終了角", "CA",  0,  MAP_INJ_END_CA_MAX, 0,     CYCLE_CA, 30,  4 },
};

const FieldMeta& fieldMeta(Field f) { return META[f]; }

static const Field EDIT_FIELDS[] = { F_INJ, F_IGN, F_END };

template <typename... A>
static std::string fmt(const char* f, A... a) {
  char buf[256];
  snprintf(buf, sizeof(buf), f, a...);
  return buf;
}

const char* mapErrText(MapErr e) {
  switch (e) {
    case MapErr::None:        return "問題なし";
    case MapErr::NoRows:      return "行がありません";
    case MapErr::TooManyRows: return "行数が上限(24)を超えています";
    case MapErr::RpmRange:    return "RPMが範囲外です(1〜20000)";
    case MapErr::InjRange:    return "噴射時間が範囲外です(0〜25.5ms)";
    case MapErr::IgnRange:    return "点火進角が範囲外です(0〜90CA)";
    case MapErr::EndRange:    return "噴射終了角が範囲外です(0〜720CA)";
    case MapErr::RpmOrder:    return "RPMが昇順になっていません";
  }
  return "";
}

static bool inRange(Field f, int v) { return v >= META[f].min && v <= META[f].max; }

MapErr validate(const Rows& rows) {
  if (rows.empty()) return MapErr::NoRows;
  if (rows.size() > (size_t)MAP_MAX_ENTRIES) return MapErr::TooManyRows;
  int prev = 0;
  for (const Row& r : rows) {
    if (!inRange(F_RPM, r.rpm())) return MapErr::RpmRange;
    if (!inRange(F_INJ, r.inj())) return MapErr::InjRange;
    if (!inRange(F_IGN, r.ign())) return MapErr::IgnRange;
    if (!inRange(F_END, r.end())) return MapErr::EndRange;
    if (r.rpm() <= prev) return MapErr::RpmOrder;
    prev = r.rpm();
  }
  return MapErr::None;
}

bool cellInvalid(const Rows& rows, int i, Field f) {
  if (!inRange(f, rows[i].v[f])) return true;
  return f == F_RPM && i > 0 && rows[i].rpm() <= rows[i - 1].rpm();
}

// CRC-16/CCITT-FALSE を MapEntry の生バイト列（1 行 8 バイト。inj の後ろに 0 のパディング 1 バイト）に
// 対して計算する。MAP INFO の crc= と突き合わせて転送を検証する。
uint16_t crc16(const Rows& rows) {
  uint16_t crc = 0xFFFF;
  for (const Row& r : rows) {
    const uint8_t b[8] = {
      (uint8_t)r.rpm(), (uint8_t)(r.rpm() >> 8), (uint8_t)r.inj(), 0,
      (uint8_t)r.ign(), (uint8_t)(r.ign() >> 8), (uint8_t)r.end(), (uint8_t)(r.end() >> 8),
    };
    for (uint8_t x : b) {
      crc ^= (uint16_t)x << 8;
      for (int k = 0; k < 8; k++) crc = (crc & 0x8000) ? (uint16_t)((crc << 1) ^ 0x1021) : (uint16_t)(crc << 1);
    }
  }
  return crc;
}

int rowForRpm(const Rows& rows, int rpm) {
  for (size_t i = 0; i < rows.size(); i++) if (rpm < rows[i].rpm()) return (int)i;
  return -1;
}

int angleDelta(int a, int b) {
  int d = (a - b) % CYCLE_CA;
  if (d > CYCLE_CA / 2) d -= CYCLE_CA;
  if (d < -CYCLE_CA / 2) d += CYCLE_CA;
  return d;
}

int fieldDelta(Field f, int a, int b) { return META[f].cyclic ? angleDelta(a, b) : a - b; }

std::string formatValue(Field f, int v) {
  return META[f].digits ? fmt("%d.%d", v / 10, v % 10) : fmt("%d", v);
}

std::string formatDelta(Field f, int d) {
  const char* sign = d > 0 ? "+" : d < 0 ? "-" : "";
  return sign + formatValue(f, std::abs(d));
}

bool parseValue(Field f, const std::string& text, int& out) {
  if (text.empty() || text.size() > 6) return false;
  long whole = 0, frac = 0;
  int digits = 0, fracDigits = 0;
  bool dot = false;
  for (char c : text) {
    if (c == '.') {
      if (dot || !META[f].digits) return false;
      dot = true;
    } else if (c >= '0' && c <= '9') {
      digits++;
      if (!dot) whole = whole * 10 + (c - '0');
      else if (++fracDigits > META[f].digits) return false;
      else frac = c - '0';
    } else {
      return false;
    }
  }
  if (!digits) return false;
  const long v = META[f].digits ? whole * 10 + frac : whole;
  if (v < META[f].min || v > META[f].max) return false;
  out = (int)v;
  return true;
}

// ECU と同じ式で噴射区間を角度に直す（src/main.cpp の cycleReset）。
// 区間長は回転が速いほど長くなるので、その行が受け持つ最大 rpm で最悪値を見る。
InjectionWindow injectionWindow(const Row& r) {
  const double duration = (double)r.inj() * 100.0 * 360.0 * r.rpm() / 60000000.0;
  double start = r.end() - duration;
  if (start < 0) start += CYCLE_CA;
  return { start, duration };
}

Diff diffRows(const Rows& device, const Rows& edit) {
  Diff d;
  if (device.size() != edit.size()) return d;
  for (size_t i = 0; i < edit.size(); i++) if (device[i].rpm() != edit[i].rpm()) return d;
  d.breakpointsMatch = true;
  for (size_t i = 0; i < edit.size(); i++) if (!(device[i] == edit[i])) d.changed.push_back((int)i);
  return d;
}

StepViolation liveStepViolation(const Rows& device, const Rows& edit, const std::vector<int>& changed) {
  for (int i : changed) {
    for (Field f : EDIT_FIELDS) {
      const int d = fieldDelta(f, edit[i].v[f], device[i].v[f]);
      if (std::abs(d) > META[f].liveMaxStep) return { i, f, d };
    }
  }
  return {};
}

static int roundHalfUp(double v) { return (int)std::floor(v + 0.5); }   // JS の Math.round と同じ

int clampField(Field f, double v) {
  return std::max(META[f].min, std::min(META[f].max, roundHalfUp(v)));
}

static bool has(uint32_t mask, int i) { return i >= 0 && i < 32 && (mask >> i) & 1u; }

static double wrapField(Field f, double v) {
  const int c = META[f].cyclic;
  return c ? std::fmod(std::fmod(v, c) + c, c) : v;
}

Rows trimRatio(const Rows& rows, uint32_t mask, Field f, double ratio) {
  Rows out = rows;
  for (size_t i = 0; i < out.size(); i++)
    if (has(mask, i)) out[i].v[f] = clampField(f, out[i].v[f] * (1.0 + ratio));
  return out;
}

Rows trimDelta(const Rows& rows, uint32_t mask, Field f, int delta) {
  Rows out = rows;
  for (size_t i = 0; i < out.size(); i++)
    if (has(mask, i)) out[i].v[f] = clampField(f, out[i].v[f] + delta);
  return out;
}

// 選択範囲の両端を固定して間を線形補間する。噴射終了角は近い方の回りで補間する。
Rows interpolate(const Rows& rows, uint32_t mask, Field f) {
  int first = -1, last = -1, n = 0;
  for (int i = 0; i < (int)rows.size(); i++) if (has(mask, i)) { if (first < 0) first = i; last = i; n++; }
  if (n < 3 || rows[last].rpm() == rows[first].rpm()) return rows;
  const double x0 = rows[first].rpm(), x1 = rows[last].rpm();
  const int y0 = rows[first].v[f], dy = fieldDelta(f, rows[last].v[f], y0);
  Rows out = rows;
  for (int i = first + 1; i < last; i++) {
    if (!has(mask, i)) continue;
    out[i].v[f] = clampField(f, wrapField(f, y0 + dy * ((rows[i].rpm() - x0) / (x1 - x0))));
  }
  return out;
}

// 選択範囲の内側を 3 点移動平均で平滑化する（両端は据え置き）。
Rows smooth(const Rows& rows, uint32_t mask, Field f) {
  Rows out = rows;
  for (int i = 1; i + 1 < (int)rows.size(); i++) {
    if (!has(mask, i - 1) || !has(mask, i) || !has(mask, i + 1)) continue;
    const int b = rows[i].v[f];
    const double v = b + (fieldDelta(f, rows[i - 1].v[f], b) + fieldDelta(f, rows[i + 1].v[f], b)) / 4.0;
    out[i].v[f] = clampField(f, wrapField(f, v));
  }
  return out;
}

Rows insertRow(const Rows& rows, const Row& r) {
  if (rows.size() >= (size_t)MAP_MAX_ENTRIES) return rows;
  for (const Row& x : rows) if (x.rpm() == r.rpm()) return rows;
  Rows out = rows;
  out.insert(std::upper_bound(out.begin(), out.end(), r,
                              [](const Row& a, const Row& b) { return a.rpm() < b.rpm(); }), r);
  return out;
}

Rows removeRows(const Rows& rows, uint32_t mask) {
  Rows out;
  for (size_t i = 0; i < rows.size(); i++) if (!has(mask, i)) out.push_back(rows[i]);
  return out.empty() ? rows : out;
}

std::vector<Issue> lint(const Rows& rows) {
  std::vector<Issue> out;
  if (rows.empty()) return out;
  const int n = (int)rows.size();

  if (rows.back().rpm() < TACHO_RPM_MAX)
    out.push_back({ true, n - 1, fmt("最終行が %d rpm で、レブリミット %d rpm より手前です。超えると噴射・点火が止まります",
                                     rows.back().rpm(), TACHO_RPM_MAX) });

  for (int i = 0; i < n; i++) {
    const Row& r = rows[i];
    if (r.inj() == 0 && i < n - 1)
      out.push_back({ true, i, fmt("%d rpm の噴射時間が 0 です（燃料カット）", r.rpm()) });

    // ECU は 360CA で噴射中なら強制 OFF する。そこを跨ぐ行は指示より噴射が短くなる（リーン）
    const InjectionWindow w = injectionWindow(r);
    if (w.duration >= CYCLE_CA)
      out.push_back({ true, i, fmt("%d rpm で噴射時間が1サイクル(720CA)より長く、噴射が閉じません", r.rpm()) });
    else if (r.inj() > 0 && w.start < 360 && w.start + w.duration > 360)
      out.push_back({ false, i, fmt("%d rpm で噴射が360CAを跨ぎます（%d→%dCA）。360CAで強制終了され、指示より短くなります",
                                    r.rpm(), roundHalfUp(w.start), r.end()) });
    if (i == 0) continue;

    const Row& p = rows[i - 1];
    if (p.inj() > 0 && std::abs(r.inj() - p.inj()) / (double)p.inj() > 0.3)
      out.push_back({ false, i, fmt("%d rpm で噴射時間が前行から %.0f%% 跳んでいます", r.rpm(),
                                    (r.inj() - p.inj()) * 100.0 / p.inj()) });
    if (std::abs(r.ign() - p.ign()) > 8)
      out.push_back({ false, i, fmt("%d rpm で進角が前行から %+d CA 跳んでいます", r.rpm(), r.ign() - p.ign()) });
    const int dEnd = angleDelta(r.end(), p.end());
    if (std::abs(dEnd) > END_JUMP_WARN_CA)
      out.push_back({ false, i, fmt("%d rpm で噴射終了角が前行から %+d CA 跳んでいます（720CA周回で比較）",
                                    r.rpm(), dEnd) });
  }
  if (n >= MAP_MAX_ENTRIES) out.push_back({ false, -1, "行数が上限 24 です。これ以上行を追加できません" });
  return out;
}

bool parseCsv(const std::string& text, Rows& rows, std::string& error) {
  Rows out;
  size_t pos = 0;
  int lineNo = 0;
  if (text.compare(0, 3, "\xEF\xBB\xBF") == 0) pos = 3;   // BOM
  while (pos < text.size()) {
    size_t e = text.find_first_of("\r\n", pos);
    if (e == std::string::npos) e = text.size();
    const std::string line = text.substr(pos, e - pos);
    pos = e + ((e + 1 < text.size() && text[e] == '\r' && text[e + 1] == '\n') ? 2 : 1);
    lineNo++;
    const char* p = line.c_str();
    while (*p == ' ' || *p == '\t') p++;
    if (*p < '0' || *p > '9') continue;                    // 空行・コメント・見出し
    Row r;
    for (int c = 0; c < FIELD_COUNT; c++) {
      while (*p == ' ' || *p == '\t') p++;
      char* q;
      const long v = strtol(p, &q, 10);
      if (q == p || v < 0 || v > 999999) {
        error = c == 3 ? fmt("%d行目: 4列目(噴射終了角)がありません（3列の旧書式は使えません）", lineNo)
                       : fmt("%d行目: 数値として読めません", lineNo);
        return false;
      }
      r.v[c] = (int)v;
      p = q;
      while (*p == ' ' || *p == '\t') p++;
      if (c < 3 && *p == ',') p++;
      else if (c < 3 && *p != '\0') { error = fmt("%d行目: 区切りが不正です", lineNo); return false; }
    }
    while (*p == ' ' || *p == '\t' || *p == ',') p++;
    if (*p != '\0') { error = fmt("%d行目: 余分な文字があります", lineNo); return false; }
    out.push_back(r);
  }
  if (out.empty()) { error = "有効な行がありません"; return false; }
  rows = out;
  return true;
}

std::string formatCsv(const Rows& rows) {
  std::string s = CSV_HEADER;
  s += '\n';
  for (const Row& r : rows) s += fmt("%d,%d,%d,%d\n", r.rpm(), r.inj(), r.ign(), r.end());
  return s;
}

void History::commit(const Rows& before) {
  undo_.push_back(before);
  if (undo_.size() > LIMIT) undo_.erase(undo_.begin());
  redo_.clear();
}

bool History::undo(Rows& cur) {
  if (undo_.empty()) return false;
  redo_.push_back(cur);
  cur = undo_.back();
  undo_.pop_back();
  return true;
}

bool History::redo(Rows& cur) {
  if (redo_.empty()) return false;
  undo_.push_back(cur);
  cur = redo_.back();
  redo_.pop_back();
  return true;
}
