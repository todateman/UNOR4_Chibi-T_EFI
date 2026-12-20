#include "ui.h"

#include <algorithm>
#include <cmath>

//==================== 配色（webgui/css/app.css と同じ）====================
static constexpr uint32_t C_BG = 0x14181Du, C_PANEL = 0x1B2026u, C_LINE = 0x2A3038u, C_GRID = 0x262C34u,
  C_FG = 0xE6EBF1u, C_MUTED = 0x8B97A6u, C_ACCENT = 0x4DA3FFu, C_GHOST = 0x6C7886u, C_DANGER = 0xFF5C5Cu,
  C_WARN = 0xFFB84Du, C_OK = 0x4ECB7Au, C_LIVE = 0xFFD24Du, C_WHITE = 0xFFFFFFu, C_BTN = 0x2C343Eu,
  C_SELBG = 0x22405Fu, C_LIVEBG = 0x4A3F1Au;

static const lgfx::IFont* const JP20 = &fonts::lgfxJapanGothicP_20;
static const lgfx::IFont* const JP24 = &fonts::lgfxJapanGothicP_24;
static const lgfx::IFont* const JP28 = &fonts::lgfxJapanGothicP_28;
static const lgfx::IFont* const N12 = &fonts::DejaVu12;
static const lgfx::IFont* const N18 = &fonts::DejaVu18;
static const lgfx::IFont* const N24 = &fonts::DejaVu24;
static const lgfx::IFont* const N40 = &fonts::DejaVu40;
static const lgfx::IFont* const N56 = &fonts::DejaVu56;

//==================== 配置 ====================
static constexpr int W = 1280, H = 720;
static constexpr int ROTATION = 3;      // キーボードを手前にした横向き
static constexpr int TOP_H = 44, LIVE_Y = 44, LIVE_H = 84, MAIN_Y = 130, MAIN_H = 500;
static constexpr int CHART_W = 780, TABLE_X = 788, TABLE_W = W - TABLE_X;
static constexpr int MSG_Y = 632, MSG_H = 30, BTN_Y = 664, BTN_H = 54;
static constexpr int ROW_H = 26, HEAD_H = 30, VISIBLE = (MAIN_H - HEAD_H) / ROW_H;   // 18 行
static constexpr int TILE = 64;
static constexpr int COL_NO = 46;
static constexpr int COL_W = (TABLE_W - COL_NO) / 4;

static const Act BUTTONS[] = { Act::Menu, Act::Read, Act::Push, Act::Upload, Act::Save, Act::Undo, Act::Redo,
                               Act::Minus, Act::Plus, Act::Live };
static const char* const BTN_LABEL[] = { "メニュー", "読出", "変更を送信", "全行転送", "保存", "戻す", "やり直す",
                                         "－", "＋", "ライブ" };
static const char* const BTN_KEY[] = { "M", "R", "Ctrl+Enter", "T", "Ctrl+S", "Ctrl+Z", "Ctrl+Y", "-", "+", "L" };
static constexpr int BTN_N = sizeof(BUTTONS) / sizeof(BUTTONS[0]);
static constexpr int BTN_W = W / BTN_N;

static constexpr int CH_GAP = 6, CH_H = (MAIN_H - CH_GAP) / 2;

template <typename... A>
static std::string fmt(const char* f, A... a) {
  char b[160];
  snprintf(b, sizeof(b), f, a...);
  return b;
}

static uint32_t mix(uint32_t a, uint32_t b, float t) {
  auto ch = [&](int s) { const int x = (a >> s) & 255, y = (b >> s) & 255; return (uint32_t)(x + (y - x) * t) << s; };
  return ch(16) | ch(8) | ch(0);
}

bool Ui::begin() {
  M5.Display.setRotation(ROTATION);
  M5.Display.setBrightness(200);
  M5.Display.fillScreen(C_BG);
  cv_.setColorDepth(16);
  cv_.setPsram(true);
  return cv_.createSprite(W, H) != nullptr;
}

// DSI は PSRAM のフレームバッファを読み続けているので、直接描かずに canvas から矩形で転送する。
//
// パネルは縦置き（720x1280）なので 90 度回す必要がある。M5GFX に任せると 1 画素ずつの汎用処理になって
// 遅いので、内蔵 RAM の小さなタイルの中で回し、回転なしの転送（行ごとの memcpy）で送る。
//   横向きの (x, y) → パネルの (y, W-1-x)
void Ui::push(const Rect& r) {
  static uint16_t tile[TILE * TILE];
  const uint32_t t0 = micros();
  const auto* src = static_cast<const uint16_t*>(cv_.getBuffer());   // RGB565（上位バイトが先）
  M5.Display.startWrite();
  M5.Display.setRotation(0);
  for (int y = r.y; y < r.y + r.h; y += TILE) {
    const int h = std::min(TILE, r.y + r.h - y);
    for (int x = r.x; x < r.x + r.w; x += TILE) {
      const int w = std::min(TILE, r.x + r.w - x);
      for (int j = 0; j < h; j++) {
        const uint16_t* s = src + (y + j) * W + x + w - 1;
        uint16_t* d = tile + j;
        for (int i = 0; i < w; i++, s--, d += h) *d = __builtin_bswap16(*s);
      }
      M5.Display.pushImage(y, W - x - w, h, w, reinterpret_cast<const lgfx::rgb565_t*>(tile));
    }
  }
  M5.Display.setRotation(ROTATION);
  M5.Display.endWrite();
  pushUs += micros() - t0;
}

int Ui::verifyScreen() {
  static uint16_t a[W], b[W];
  int bad = 0;
  for (int y = 0; y < H; y++) {
    M5.Display.readRect(0, y, W, 1, reinterpret_cast<lgfx::rgb565_t*>(a));
    cv_.readRect(0, y, W, 1, reinterpret_cast<lgfx::rgb565_t*>(b));
    for (int x = 0; x < W; x++) bad += a[x] != b[x];
  }
  return bad;
}

void Ui::text(const std::string& s, int x, int y, const lgfx::IFont* f, uint32_t c, textdatum_t d) {
  cv_.setFont(f);
  cv_.setTextColor(c);
  cv_.setTextDatum(d);
  cv_.drawString(s.c_str(), x, y);
}

std::string Ui::fit(const std::string& s, int w, const lgfx::IFont* f) {
  cv_.setFont(f);
  if (cv_.textWidth(s.c_str()) <= w) return s;
  std::string t = s;
  while (!t.empty()) {
    size_t i = t.size() - 1;
    while (i > 0 && ((uint8_t)t[i] & 0xC0) == 0x80) i--;   // UTF-8 の文字の途中で切らない
    t.resize(i);
    if (cv_.textWidth((t + "…").c_str()) <= w) return t + "…";
  }
  return "";
}

void Ui::pill(const Rect& r, const std::string& s, uint32_t fill, uint32_t fg) {
  cv_.fillRoundRect(r.x, r.y, r.w, r.h, r.h / 2, fill);
  text(s, r.x + r.w / 2, r.y + r.h / 2, JP20, fg, textdatum_t::middle_center);
}

//==================== 上段 ====================
void Ui::drawTop(const App& a, const UiStatus& st) {
  cv_.fillRect(0, 0, W, TOP_H, C_PANEL);
  text("MAP チューナ", 12, 22, JP24, C_FG);
  std::string s;
  uint32_t c = C_BTN, fg = C_FG;
  switch (a.conn) {
    case Conn::NoUsb:       s = st.unsupportedUsb ? "ECU ではない USB 機器" : "ECU 未接続"; if (st.unsupportedUsb) { c = C_WARN; fg = C_BG; } break;
    case Conn::Handshake:   s = "確認中…"; break;
    case Conn::Ready:       s = "ECU 接続中"; c = C_OK; fg = C_BG; break;
    case Conn::NoAnswer:    s = "ECU の応答なし"; c = C_WARN; fg = C_BG; break;
    case Conn::OldFirmware: s = "ECU のファームが古い"; c = C_DANGER; fg = C_BG; break;
  }
  pill({ 180, 8, 220, 28 }, s, c, fg);
  if (a.ready()) {
    text(fmt("fw %s", a.version.fw.c_str()), 414, 22, N18, C_MUTED);
    if (a.info.valid)
      text(fmt("%s  rows %d  crc %04X  eeprom %s", a.info.src.c_str(), a.info.rows, a.info.crc, a.info.eeprom.c_str()),
           520, 22, N18, C_MUTED);
  }
  text(st.keyboard ? "キーボード" : "キーボードなし", 1010, 22, JP20, st.keyboard ? C_MUTED : C_WARN);
  text(st.sd ? "SD" : "SD なし", 1150, 22, JP20, C_MUTED);
  if (st.battery >= 0) text(fmt("%d%%", st.battery), W - 12, 22, N18, C_MUTED, textdatum_t::middle_right);
}

//==================== 現在値 ====================
void Ui::drawLive(const App& a) {
  cv_.fillRect(0, LIVE_Y, W, LIVE_H, C_BG);
  const Telemetry* t = a.live();
  const bool run = a.running();
  const Rect b{ 10, LIVE_Y + 10, 130, 64 };
  const char* state = !t ? "－" : t->cranking() ? "始動中" : run ? "稼働中" : "停止";
  cv_.fillRoundRect(b.x, b.y, b.w, b.h, 10, t && run ? C_OK : C_BTN);
  text(state, b.x + b.w / 2, b.y + b.h / 2, JP28, t && run ? C_BG : C_MUTED, textdatum_t::middle_center);

  auto kv = [&](int x, const char* label, const std::string& v, const char* unit, const lgfx::IFont* f, uint32_t c) {
    text(label, x, LIVE_Y + 14, JP20, C_MUTED);
    text(v, x, LIVE_Y + 54, f, c);
    cv_.setFont(f);
    const int w = cv_.textWidth(v.c_str());
    text(unit, x + w + 8, LIVE_Y + 66, N18, C_MUTED);
  };
  const std::string none = "-";
  kv(160, "回転数", t ? fmt("%d", t->rpm) : none, "rpm", N56, C_LIVE);
  kv(420, "噴射", t ? formatValue(F_INJ, t->inj01) : none, "ms", N40, C_FG);
  kv(580, "進角", t ? fmt("%d", t->ign) : none, "CA", N40, C_FG);
  // 噴射終了角は MAP 外では前回の値が残っているだけなので出さない
  kv(710, "噴射終了", t && t->end >= 0 && t->row != 255 ? fmt("%d", t->end) : none, "CA", N40, C_FG);
  kv(870, "車速", t ? formatValue(F_INJ, t->spd01) : none, "km/h", N40, C_FG);
  if (t && t->outOfRange()) {
    pill({ 1060, LIVE_Y + 20, 210, 44 }, "噴射・点火停止", C_DANGER, C_BG);
  } else {
    text("採用行", 1070, LIVE_Y + 14, JP20, C_MUTED);
    text(!t ? "-" : t->legacy ? "-" : t->row == 255 ? "MAP外" : fmt("%d 行目", t->row + 1), 1070, LIVE_Y + 54, JP28, C_FG);
  }
}

//==================== グラフ ====================
Ui::Plot Ui::plot(const App& a, const Rect& r, Field f) const {
  Plot p;
  p.x0 = r.x + 54; p.x1 = r.x + r.w - 14;
  p.y0 = r.y + 44; p.y1 = r.y + r.h - 24;
  const int last = a.rows.empty() ? 0 : a.rows.back().rpm();
  p.rpmMax = std::max(last, TACHO_RPM_MAX) * 1.06;
  // 噴射は 25.5ms まであるが、実際の値は 10ms 以下。使っている範囲に合わせて 5ms 刻みで縦軸を決める
  p.vMax = fieldMeta(f).max;
  if (f == F_INJ || f == F_IGN) {
    int m = 0;
    for (const Row& x : a.rows) m = std::max(m, x.v[f]);
    for (const Row& x : a.device) m = std::max(m, x.v[f]);
    const int step = f == F_INJ ? 50 : 15;
    p.vMax = std::min(f == F_INJ ? 300 : 90, std::max(step * 2, (m / step + 1) * step));
  }
  return p;
}

void Ui::drawChart(const App& a, const Rect& r, Field f) {
  const FieldMeta& m = fieldMeta(f);
  const bool focus = a.curField == f;
  cv_.fillRect(r.x, r.y, r.w, r.h, C_PANEL);
  cv_.drawRect(r.x, r.y, r.w, r.h, focus ? C_ACCENT : C_LINE);
  text(fmt("%s (%s)", m.name, m.unit), r.x + 12, r.y + 17, JP20, focus ? C_FG : C_MUTED);

  const Plot p = plot(a, r, f);
  auto sx = [&](double rpm) { return p.x0 + (int)(rpm / p.rpmMax * (p.x1 - p.x0)); };
  auto sy = [&](int v) { return p.y1 - (int)((double)v / p.vMax * (p.y1 - p.y0)); };

  if (!a.rows.empty()) {
    if (a.showHeat)
      for (size_t i = 0; i < a.rows.size(); i++) {
        const float d = a.diff.breakpointsMatch ? a.dwell.normalized(i) : 0;
        if (d <= 0.001f) continue;
        const int xa = sx(i ? a.rows[i - 1].rpm() : 0), xb = sx(a.rows[i].rpm());
        cv_.fillRect(xa, p.y0, xb - xa, p.y1 - p.y0, mix(C_PANEL, C_ACCENT, 0.06f + d * 0.22f));
      }
    const int xc = sx(a.rows.back().rpm());
    if (xc < p.x1) cv_.fillRect(xc, p.y0, p.x1 - xc, p.y1 - p.y0, mix(C_PANEL, C_DANGER, 0.22f));
  }

  const int ticks = f == F_INJ ? p.vMax / 50 : f == F_IGN ? p.vMax / 15 : m.yTicks;
  for (int i = 0; i <= ticks; i++) {
    const int v = p.vMax * i / ticks, y = sy(v);
    cv_.drawFastHLine(p.x0, y, p.x1 - p.x0, C_LINE);
    text(m.digits ? fmt("%d", v / 10) : fmt("%d", v), p.x0 - 8, y, N18, C_MUTED, textdatum_t::middle_right);
  }
  for (int rpm = 0; rpm <= p.rpmMax; rpm += 1000) {
    const int x = sx(rpm);
    cv_.drawFastVLine(x, p.y0, p.y1 - p.y0, C_LINE);
    text(fmt("%d", rpm), x, p.y1 + 13, N18, C_MUTED, textdatum_t::middle_center);
  }
  if (f == F_END) {   // ECU は 360CA で噴射中なら強制終了する
    const int y = sy(360);
    for (int x = p.x0; x < p.x1; x += 14) cv_.drawFastHLine(x, y, 8, C_WARN);
    text("360CA で噴射を強制終了", p.x1 - 4, y - 12, JP20, C_WARN, textdatum_t::middle_right);
  }
  if (a.rows.empty()) {
    text("MAP がありません", (p.x0 + p.x1) / 2, (p.y0 + p.y1) / 2, JP24, C_MUTED, textdatum_t::middle_center);
    return;
  }

  // ECU と同じ階段状。行 i の値は [rows[i-1].rpm, rows[i].rpm) で有効
  auto steps = [&](const Rows& rows, uint32_t c, int w) {
    for (size_t i = 0; i < rows.size(); i++) {
      const int y = sy(rows[i].v[f]), xa = sx(i ? rows[i - 1].rpm() : 0), xb = sx(rows[i].rpm());
      cv_.fillRect(xa, y - w / 2, xb - xa + 1, w, c);
      if (i) {
        const int yp = sy(rows[i - 1].v[f]);
        cv_.fillRect(xa - w / 2, std::min(y, yp), w, std::abs(y - yp) + 1, c);
      }
    }
  };
  if (!a.diff.clean() && !a.device.empty()) steps(a.device, C_GHOST, 2);
  steps(a.rows, C_ACCENT, 3);

  if (const Telemetry* t = a.live(); t && t->rpm > 0) {
    const int x = sx(std::min<double>(t->rpm, p.rpmMax));
    cv_.fillRect(x - 1, p.y0, 3, p.y1 - p.y0, C_LIVE);
    cv_.fillTriangle(x, p.y0, x - 7, p.y0 - 10, x + 7, p.y0 - 10, C_LIVE);
  }

  const int act = a.activeRow();
  for (size_t i = 0; i < a.rows.size(); i++) {
    const int x = sx(a.rows[i].rpm()), y = sy(a.rows[i].v[f]);
    const bool cur = focus && (int)i == a.curRow;
    cv_.fillSmoothCircle(x, y, (int)i == act ? 8 : 5, (int)i == act ? C_LIVE : C_ACCENT);
    if (a.selected(i) && focus) cv_.drawCircle(x, y, 8, C_WHITE);
    if (cur) { cv_.drawCircle(x, y, 11, C_WHITE); cv_.drawCircle(x, y, 12, C_WHITE); }
  }
  const Row& cr = a.rows[a.curRow];
  std::string s = fmt("%d rpm 未満: ", cr.rpm()) + formatValue(f, cr.v[f]) + " " + m.unit;
  if (a.diff.breakpointsMatch && a.device[a.curRow].v[f] != cr.v[f])
    s += "（ECU " + formatValue(f, a.device[a.curRow].v[f]) + "）";
  text(s, r.x + r.w - 14, r.y + 17, JP20, focus ? C_FG : C_MUTED, textdatum_t::middle_right);
}

//==================== 表 ====================
int Ui::tableTop(const App& a) const {
  const int n = (int)a.rows.size();
  if (a.curRow < scroll_) scroll_ = a.curRow;
  if (a.curRow >= scroll_ + VISIBLE) scroll_ = a.curRow - VISIBLE + 1;
  scroll_ = std::max(0, std::min(scroll_, n - VISIBLE));
  return scroll_;
}

void Ui::drawTable(const App& a) {
  cv_.fillRect(TABLE_X, MAIN_Y, TABLE_W, MAIN_H, C_PANEL);
  for (int f = 0; f < FIELD_COUNT; f++)
    text(fieldMeta((Field)f).header, TABLE_X + COL_NO + COL_W * f + COL_W / 2, MAIN_Y + HEAD_H / 2, JP20,
         a.curField == f ? C_FG : C_MUTED, textdatum_t::middle_center);
  cv_.drawFastHLine(TABLE_X, MAIN_Y + HEAD_H - 1, TABLE_W, C_LINE);

  const int top = tableTop(a), n = (int)a.rows.size(), act = a.activeRow();
  const bool lockRpm = a.running();
  for (int k = 0; k < VISIBLE && top + k < n; k++) {
    const int i = top + k, y = MAIN_Y + HEAD_H + k * ROW_H, cy = y + ROW_H / 2;
    if (i == act) cv_.fillRect(TABLE_X, y, TABLE_W, ROW_H, C_LIVEBG);
    else if (a.selected(i)) cv_.fillRect(TABLE_X, y, TABLE_W, ROW_H, C_SELBG);
    if (a.selected(i)) cv_.fillRect(TABLE_X, y, 4, ROW_H, C_ACCENT);
    if (a.showHeat) {
      const float d = a.diff.breakpointsMatch ? a.dwell.normalized(i) : 0;
      if (d > 0) cv_.fillRect(TABLE_X + 6, y + ROW_H - 5, (int)((COL_NO - 10) * d), 3, C_ACCENT);
    }
    text(fmt("%d", i + 1), TABLE_X + COL_NO - 8, cy - 1, N18, i == act ? C_LIVE : C_MUTED, textdatum_t::middle_right);

    for (int f = 0; f < FIELD_COUNT; f++) {
      const Field fd = (Field)f;
      const int x = TABLE_X + COL_NO + COL_W * f;
      const bool cur = i == a.curRow && a.curField == fd;
      const int v = a.rows[i].v[f];
      const bool changed = a.diff.breakpointsMatch && a.device[i].v[f] != v;
      uint32_t c = f == F_RPM ? (lockRpm ? C_GHOST : C_MUTED) : C_FG;
      if (changed) c = C_WARN;
      if (cellInvalid(a.rows, i, fd)) c = C_DANGER;
      std::string s = formatValue(fd, v);
      if (cur) {
        if (a.editing) {
          cv_.fillRect(x, y, COL_W, ROW_H, C_FG);
          s = a.input + "|";
          c = C_BG;
        } else {
          cv_.drawRect(x, y, COL_W, ROW_H, C_WHITE);
          cv_.drawRect(x + 1, y + 1, COL_W - 2, ROW_H - 2, C_WHITE);
        }
      }
      text(s, x + 70, cy, N24, c, textdatum_t::middle_right);
      if (changed && !(cur && a.editing))
        text(formatDelta(fd, fieldDelta(fd, v, a.device[i].v[f])), x + 74, cy + 2, N12, C_WARN);
    }
  }
  // 見えていない行がある向きを示す
  const int cx = TABLE_X + TABLE_W - 8;
  if (top > 0) cv_.fillTriangle(cx, MAIN_Y + 8, cx - 7, MAIN_Y + 20, cx + 7, MAIN_Y + 20, C_LIVE);
  if (top + VISIBLE < n) cv_.fillTriangle(cx, MAIN_Y + MAIN_H - 4, cx - 7, MAIN_Y + MAIN_H - 16, cx + 7, MAIN_Y + MAIN_H - 16, C_LIVE);
}

//==================== メッセージ・ボタン ====================
void Ui::drawMessage(const App& a) {
  cv_.fillRect(0, MSG_Y, W, MSG_H, C_BG);
  // 右端から左へ、項目ごとに色を分けて並べる
  cv_.setFont(JP20);
  int x = W - 10;
  auto put = [&](const std::string& t, uint32_t c) {
    text(t, x, MSG_Y + MSG_H / 2, JP20, c, textdatum_t::middle_right);
    x -= cv_.textWidth(t.c_str()) + 20;
  };
  if (!a.rows.empty()) {
    bool err = a.error != MapErr::None;
    for (const Issue& i : a.issues) err |= i.error;
    if (a.issues.empty()) put("警告なし", err ? C_DANGER : C_MUTED);
    else put(fmt("警告 %d 件 (E)", (int)a.issues.size()), err ? C_DANGER : C_WARN);
    if (a.device.empty()) put("ECU 未読込", C_MUTED);
    else if (!a.diff.breakpointsMatch) put("RPM の構成が違う", C_WARN);
    else if (a.diff.changed.empty()) put("差分なし", C_MUTED);
    else put(fmt("差分 %d 行", (int)a.diff.changed.size()), C_WARN);
    if (a.sel) put(fmt("選択 %d 行", __builtin_popcount(a.sel)), C_FG);
  }
  if (a.recording()) put(fmt("● 記録中 %u", (unsigned)a.recordCount()), C_DANGER);
  static const uint32_t LV[] = { C_FG, C_OK, C_WARN, C_DANGER };
  text(fit(a.message, x - 20, JP20), 10, MSG_Y + MSG_H / 2, JP20, LV[(int)a.messageLevel]);
}

void Ui::button(const Rect& r, const char* label, const char* key, bool enabled, bool active) {
  cv_.fillRoundRect(r.x, r.y, r.w, r.h, 8, active ? C_WARN : enabled ? C_BTN : C_PANEL);
  const uint32_t fg = active ? C_BG : enabled ? C_FG : C_GHOST;
  text(label, r.x + r.w / 2, r.y + 18, JP20, fg, textdatum_t::middle_center);
  text(key, r.x + r.w / 2, r.y + r.h - 12, N12, active ? C_BG : C_MUTED, textdatum_t::middle_center);
}

void Ui::drawButtons(const App& a) {
  cv_.fillRect(0, BTN_Y, W, H - BTN_Y, C_BG);
  for (int i = 0; i < BTN_N; i++) {
    const Rect r{ i * BTN_W + 3, BTN_Y, BTN_W - 6, BTN_H };
    if (BUTTONS[i] == Act::Live && a.liveApply()) {
      button(r, fmt("ライブ中 %d秒", a.liveSecondsLeft()).c_str(), "L", true, true);
    } else {
      button(r, BTN_LABEL[i], BTN_KEY[i], a.enabled(BUTTONS[i]), false);
    }
  }
}

//==================== ダイアログ ====================
void Ui::drawModal(const App& a) {
  cv_.fillRect(0, MAIN_Y, W, H - MAIN_Y, C_BG);
  menuHits_.clear();
  okRect_ = cancelRect_ = listRect_ = {};

  if (a.modal == Modal::Menu) {
    text("メニュー（キーを押すか、タッチで実行）", 16, MAIN_Y + 18, JP24, C_FG);
    const int cols = 5, bw = W / cols, bh = 62;
    for (int i = 0; i < ACTION_COUNT; i++) {
      const Rect r{ (i % cols) * bw + 4, MAIN_Y + 42 + (i / cols) * bh, bw - 8, bh - 6 };
      const bool on = a.enabled(ACTIONS[i].act);
      cv_.fillRoundRect(r.x, r.y, r.w, r.h, 8, on ? C_BTN : C_PANEL);
      text(ACTIONS[i].label, r.x + 12, r.y + r.h / 2, JP20, on ? C_FG : C_GHOST);
      text(ACTIONS[i].act == Act::Push ? "Ctrl+Enter" : ACTIONS[i].keyLabel, r.x + r.w - 10, r.y + r.h / 2, N18, on ? C_ACCENT : C_GHOST, textdatum_t::middle_right);
      menuHits_.push_back({ r, ACTIONS[i].act });
    }
    const int y = MAIN_Y + 436;
    text("↑↓←→: セルの移動　　Aa+↑↓: 範囲を選択　　スペース: 行を選択　　Tab: 列を切替", 16, y, JP20, C_MUTED);
    text("数字 / Enter: 値を直接入力（Enter で確定、Esc で取消）　　グラフの点は上下にドラッグできます", 16, y + 28, JP20, C_MUTED);
    text("段・%・補間・平滑化は、選択した行（無ければカーソルの行）の、いまの列に効きます", 16, y + 56, JP20, C_MUTED);
    cancelRect_ = { W - 220, H - 62, 204, 54 };
    button(cancelRect_, "閉じる", "Esc", true, false);
    return;
  }

  const Rect box{ 140, MAIN_Y + 16, 1000, 540 };
  cv_.fillRoundRect(box.x, box.y, box.w, box.h, 14, C_PANEL);
  cv_.drawRoundRect(box.x, box.y, box.w, box.h, 14, C_ACCENT);
  text(a.modalTitle, box.x + 28, box.y + 36, JP28, C_FG);
  int y = box.y + 86;

  if (a.modal == Modal::Files || a.modal == Modal::Issues) {
    const bool files = a.modal == Modal::Files;
    const int n = (int)(files ? a.files.size() : a.issues.size()), lh = 44, vis = 8;
    if (!n) text("警告はありません", box.x + 28, y + 20, JP24, C_OK);
    const int first = std::max(0, std::min(a.listIndex - vis / 2, n - vis));
    listFirst_ = first;
    listRect_ = { box.x + 16, y - 6, box.w - 32, vis * lh };
    for (int k = 0; k < vis && first + k < n; k++) {
      const int i = first + k, ly = y - 6 + k * lh;
      if (i == a.listIndex) cv_.fillRoundRect(box.x + 16, ly, box.w - 32, lh - 4, 6, C_SELBG);
      if (files) {
        text(fit(a.files[i], box.w - 80, N24), box.x + 32, ly + lh / 2 - 2, N24, C_FG);
      } else {
        const Issue& is = a.issues[i];
        text(fit(is.text, box.w - 64, JP20), box.x + 32, ly + lh / 2 - 2, JP20, is.error ? C_DANGER : C_WARN);
      }
    }
    if (n > vis) text(fmt("%d / %d", a.listIndex + 1, n), box.x + box.w - 28, box.y + 36, N18, C_MUTED, textdatum_t::middle_right);
  } else {
    for (const auto& l : a.modalLines) {
      const bool warn = l.compare(0, strlen("【注意】"), "【注意】") == 0;
      text(fit(l, box.w - 56, JP24), box.x + 28, y, JP24, warn ? C_WARN : C_FG);
      y += 40;
    }
    if (a.modal == Modal::Prompt) {
      const Rect in{ box.x + 28, y + 10, box.w - 56, 56 };
      cv_.fillRoundRect(in.x, in.y, in.w, in.h, 8, C_BG);
      cv_.drawRoundRect(in.x, in.y, in.w, in.h, 8, C_ACCENT);
      text(a.input + "|", in.x + 16, in.y + in.h / 2, N24, C_FG);
      if (a.messageLevel == Level::Error) text(fit(a.message, in.w, JP20), in.x, in.y + 84, JP20, C_DANGER);
    }
  }
  if (a.modal != Modal::Issues) {
    okRect_ = { box.x + box.w - 250, box.y + box.h - 76, 222, 60 };
    button(okRect_, a.modal == Modal::Files ? "開く" : "実行", "Enter", true, true);
  }
  cancelRect_ = { box.x + box.w - 490, box.y + box.h - 76, 222, 60 };
  button(cancelRect_, a.modal == Modal::Issues ? "閉じる" : "やめる", "Esc", true, false);
}

//==================== 描画の入口 ====================
void Ui::render(App& a, const UiStatus& st) {
  if (!(st == shown_)) { shown_ = st; a.dirty |= D_TOP; }
  uint32_t d = a.dirty;
  // グラフは描画と転送に 70ms ほどかかる。操作中は表だけを先に描き、グラフは間を置いて追いかける
  const uint32_t now = millis();
  if ((d & D_CHART) && !(d & D_MODAL) && a.modal == Modal::None &&
      ((d & D_TABLE) || now - inputMs_ < 120) && now - chartMs_ < 400) d &= ~(uint32_t)D_CHART;
  if (!d) return;
  a.dirty &= ~d;
  if (a.modal != Modal::None) {
    // ダイアログの間は下半分だけを占有し、現在値は動かし続ける
    if (d & D_TOP)  { drawTop(a, st); push({ 0, 0, W, TOP_H }); }
    if (d & D_LIVE) { drawLive(a); push({ 0, LIVE_Y, W, LIVE_H }); }
    if (d & (D_MODAL | (a.modal == Modal::Menu ? (uint32_t)D_BTN : 0u))) { drawModal(a); push({ 0, MAIN_Y, W, H - MAIN_Y }); }
    return;
  }
  const bool full = d & D_MODAL;
  if (full) { cv_.fillRect(0, MAIN_Y, W, H - MAIN_Y, C_BG); d = D_ALL; }
  if (d & D_TOP)  { drawTop(a, st); if (!full) push({ 0, 0, W, TOP_H }); }
  if (d & D_LIVE) { drawLive(a); if (!full) push({ 0, LIVE_Y, W, LIVE_H }); }
  if (d & D_CHART) {
    chartMs_ = now;
    drawChart(a, { 0, MAIN_Y, CHART_W, CH_H }, F_INJ);
    drawChart(a, { 0, MAIN_Y + CH_H + CH_GAP, CHART_W, CH_H }, secondField(a));
    if (!full) push({ 0, MAIN_Y, CHART_W, MAIN_H });
  }
  if (d & D_TABLE) { drawTable(a); if (!full) push({ TABLE_X, MAIN_Y, TABLE_W, MAIN_H }); }
  if (d & D_MSG)   { drawMessage(a); if (!full) push({ 0, MSG_Y, W, MSG_H }); }
  if (d & D_BTN)   { drawButtons(a); if (!full) push({ 0, BTN_Y, W, H - BTN_Y }); }
  if (full) push({ 0, 0, W, H });
}

//==================== タッチ ====================
void Ui::touch(App& a, const m5::touch_detail_t& t) {
  if (t.wasPressed()) down(a, t.x, t.y);
  else if (t.isPressed()) move(a, t.x, t.y);
  else if (t.wasReleased()) up(a, t.x, t.y);
}

void Ui::down(App& a, int x, int y) {
  pressed_ = true;
  dragging_ = false;
  downX_ = x;
  downY_ = y;
  dragRow_ = -1;
  if (a.modal != Modal::None || a.rows.empty()) return;
  if (x >= TABLE_X && y >= MAIN_Y + HEAD_H && y < MAIN_Y + MAIN_H) {
    const int row = scroll_ + (y - MAIN_Y - HEAD_H) / ROW_H;
    const int col = std::max(0, std::min(3, (x - TABLE_X - COL_NO) / COL_W));
    a.tapCell(row, (Field)col);
    return;
  }
  if (x < CHART_W && y >= MAIN_Y && y < MAIN_Y + MAIN_H) {
    const bool upper = y < MAIN_Y + CH_H;
    const Field f = upper ? F_INJ : secondField(a);
    const Rect r{ 0, upper ? MAIN_Y : MAIN_Y + CH_H + CH_GAP, CHART_W, CH_H };
    const Plot p = plot(a, r, f);
    const double rpm = (double)(x - p.x0) / (p.x1 - p.x0) * p.rpmMax;
    int best = 0;
    for (size_t i = 1; i < a.rows.size(); i++)
      if (std::abs(a.rows[i].rpm() - rpm) < std::abs(a.rows[best].rpm() - rpm)) best = i;
    a.tapCell(best, f);
    dragRow_ = best;
    dragField_ = f;
    dragStart_ = a.rows[best].v[f];
    dragH_ = p.y1 - p.y0;
    dragVMax_ = p.vMax;
  }
}

void Ui::move(App& a, int, int y) {
  if (!pressed_ || dragRow_ < 0 || a.modal != Modal::None) return;
  if (!dragging_) {
    if (std::abs(y - downY_) < 12) return;
    dragging_ = true;
    downY_ = y;          // しきい値の分だけ値が飛ばないように、ここを基準にし直す
    a.dragBegin(dragRow_, dragField_);
  }
  a.dragTo(dragStart_ + (int)std::lround((double)(downY_ - y) * dragVMax_ / dragH_));
}

void Ui::up(App& a, int x, int y) {
  if (!pressed_) return;
  pressed_ = false;
  if (dragging_) { dragging_ = false; a.dragEnd(); return; }
  if (std::abs(x - downX_) > 40 || std::abs(y - downY_) > 40) return;   // ずれて離したら押さなかったことにする
  if (a.modal != Modal::None) {
    if (cancelRect_.has(x, y)) { a.modalCancel(); return; }
    if (okRect_.has(x, y)) { a.modalOk(); return; }
    if (a.modal == Modal::Menu) {
      for (const auto& h : menuHits_) if (h.first.has(x, y)) { a.act(h.second); return; }
    }
    if (listRect_.has(x, y)) {
      const int i = listFirst_ + (y - listRect_.y) / 44;
      if (a.modal == Modal::Files) a.fileTap(i);
      else if (i < (int)a.issues.size()) { a.listIndex = i; a.dirty |= D_MODAL; }
    }
    return;
  }
  if (y >= BTN_Y) a.act(BUTTONS[std::max(0, std::min(BTN_N - 1, x / BTN_W))]);
}
