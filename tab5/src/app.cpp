#include "app.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>

static constexpr uint32_t LIVE_ARM_MS    = 60000;
static constexpr uint32_t LIVE_STALE_MS  = 1500;   // これより古いテレメトリは「今の値」として扱わない
static constexpr uint32_t SILENCE_MS     = 4000;   // 接続中にこれだけ無音なら、つなぎ直しの手順をやり直す
static constexpr int      SAVE_RETRIES   = 5;      // ベンチではノイズで ENGINE_RUNNING が返ることがある
static constexpr uint32_t SAVE_RETRY_MS  = 400;

const ActInfo ACTIONS[] = {
  { Act::Read,       "実機から読出",     "R",        'r', false },
  { Act::Push,       "変更を送信",       "Ctrl+⏎",   '\n', true },
  { Act::Upload,     "全行を転送",       "T",        't', false },
  { Act::Save,       "EEPROM へ保存",    "Ctrl+S",   's', true },
  { Act::Load,       "EEPROM 読直し",    "Ctrl+L",   'l', true },
  { Act::Default,    "内蔵 MAP へ戻す",  "Ctrl+D",   'd', true },
  { Act::Live,       "ライブ適用",       "L",        'l', false },
  { Act::Undo,       "元に戻す",         "Ctrl+Z",   'z', true },
  { Act::Redo,       "やり直す",         "Ctrl+Y",   'y', true },
  { Act::Revert,     "実機の値へ戻す",   "V",        'v', false },
  { Act::Plus,       "+1 段",            "+",        '+', false },
  { Act::Minus,      "-1 段",            "-",        '-', false },
  { Act::Plus10,     "+10 段",           "]",        ']', false },
  { Act::Minus10,    "-10 段",           "[",        '[', false },
  { Act::RatioUp,    "+5%",              "P",        'p', false },
  { Act::RatioDown,  "-5%",              "O",        'o', false },
  { Act::Interp,     "線形補間",         "I",        'i', false },
  { Act::Smooth,     "平滑化",           "S",        's', false },
  { Act::SelectAll,  "全行を選択",       "Ctrl+A",   'a', true },
  { Act::SelectNone, "選択を解除",       "A",        'a', false },
  { Act::InsertRow,  "行を追加",         "N",        'n', false },
  { Act::DeleteRows, "行を削除",         "Del",      0,   false },
  { Act::OpenCsv,    "CSV を開く",       "F",        'f', false },
  { Act::SaveCsv,    "CSV に保存",       "W",        'w', false },
  { Act::Record,     "記録 開始/停止",   "G",        'g', false },
  { Act::DwellReset, "滞在時間を消す",   "C",        'c', false },
  { Act::ToggleHeat, "滞在表示 切替",    "H",        'h', false },
  { Act::Issues,     "警告の一覧",       "E",        'e', false },
};
const int ACTION_COUNT = sizeof(ACTIONS) / sizeof(ACTIONS[0]);

template <typename... A>
static std::string fmt(const char* f, A... a) {
  char buf[256];
  snprintf(buf, sizeof(buf), f, a...);
  return buf;
}

static std::string setLine(const Row& r) {
  return fmt("MAP SET %d %d %d %d", r.rpm(), r.inj(), r.ign(), r.end());
}

App::App(EcuLink& link, Storage& sd) : link_(link), sd_(sd), client_(link) {
  client_.onTelemetry = [this](const Telemetry& t) { onTelemetry(t); };
  client_.onNotice = [this](const std::string& s) {
    lastRxMs_ = now_;
    if (conn == Conn::Ready) say(Level::Info, "受信: " + s);
  };
  message = "ECU を USB-A につないでください（M でメニュー）";
}

void App::say(Level l, const std::string& text) {
  message = text;
  messageLevel = l;
  dirty |= D_MSG;
}

void App::refresh(uint32_t extra) {
  diff = diffRows(device, rows);
  error = validate(rows);
  issues = lint(rows);
  clampCursor();
  dirty |= D_CHART | D_TABLE | D_MSG | D_BTN | extra;
}

void App::clampCursor() {
  const int n = (int)rows.size();
  curRow = std::max(0, std::min(curRow, n - 1));
  if (n < 32) sel &= (1u << n) - 1;
}

//==================== 状態の判定 ====================
bool App::running() const {
  if (liveFresh_) return live_.running();
  return info.eng == "ON" || info.rpm >= RUNNING_RPM_MIN;
}

int App::activeRow() const {
  if (!liveFresh_) return -1;
  // 旧書式は行番号を持たないので回転数から推測する。新書式は ECU の報告を真とする
  const int r = live_.legacy ? rowForRpm(device, live_.rpm) : live_.row;
  return diff.breakpointsMatch && r >= 0 && r < (int)rows.size() ? r : -1;
}

int App::liveSecondsLeft() const {
  const int32_t ms = (int32_t)(liveUntil_ - now_);
  return liveOn_ && ms > 0 ? (ms + 999) / 1000 : 0;
}

bool App::enabled(Act a) const {
  const bool dev = ready() && !busy && !liveBusy_;
  switch (a) {
    case Act::Read: case Act::Load: case Act::Default: return dev;
    case Act::Push:   return dev && error == MapErr::None && diff.breakpointsMatch && !diff.changed.empty();
    case Act::Upload: return dev && error == MapErr::None;
    case Act::Save:   return dev && !running();
    case Act::Live:   return liveOn_ || (ready() && !busy);
    case Act::Undo:   return history_.canUndo();
    case Act::Redo:   return history_.canRedo();
    case Act::Revert: return !device.empty();
    case Act::InsertRow: case Act::DeleteRows: return !rows.empty() && !running();
    case Act::Plus: case Act::Minus: case Act::Plus10: case Act::Minus10:
    case Act::RatioUp: case Act::RatioDown: case Act::Interp: case Act::Smooth:
    case Act::SelectAll: case Act::SaveCsv: return !rows.empty();
    default: return true;
  }
}

//==================== 接続 ====================
void App::tick(uint32_t now) {
  now_ = now;

  const uint32_t s = link_.session();
  if (s != session_) {
    session_ = s;
    client_.reset("USB が切断されました");
    later_.clear();
    busy = false;
    liveBusy_ = livePending_ = false;
    if (liveOn_) liveStop(Level::Warn, "切断されたのでライブ適用を解除しました");
    liveFresh_ = false;
    info = {};
    version = {};
    dirty |= D_ALL;
    if (s) {
      conn = Conn::Handshake;
      lastRxMs_ = now;
      later_.push_back({ now + 300, [this] { handshake(); } });   // CDC の立ち上がり待ち
    } else {
      if (conn == Conn::Ready) say(Level::Warn, "ECU との USB 接続が切れました");
      conn = Conn::NoUsb;
    }
  }

  client_.poll(now);

  for (size_t i = 0; i < later_.size();) {
    if ((int32_t)(now - later_[i].at) >= 0) {
      auto fn = std::move(later_[i].fn);
      later_.erase(later_.begin() + i);
      fn();
    } else {
      i++;
    }
  }

  if (liveFresh_ && now - lastRxMs_ > LIVE_STALE_MS) {
    liveFresh_ = false;
    dirty |= D_LIVE | D_CHART | D_TABLE | D_BTN;
  }
  // ECU がリセットされると TELEM の設定が消える。USB が切れずに黙った場合もここで拾う
  if (ready() && !busy && !liveBusy_ && client_.idle() && now - lastRxMs_ > SILENCE_MS) {
    conn = Conn::Handshake;
    dirty |= D_TOP | D_BTN;
    handshake();
  }
  if (conn == Conn::NoAnswer && (int32_t)(now - retryAt_) >= 0) {
    conn = Conn::Handshake;
    dirty |= D_TOP;
    handshake();
  }
  if (liveOn_ && (int32_t)(now - liveUntil_) >= 0)
    liveStop(Level::Warn, "60 秒操作がなかったのでライブ適用を解除しました");
  if (recording_) flushRecord(false);
}

void App::handshake() {
  lastRxMs_ = now_;
  // 前回の転送が途中で終わっていた場合に備えて、まずセッションを捨てる（結果は問わない）
  client_.send("MAP ABORT", nullptr);
  client_.send("VER", [this](const Reply& r) {
    if (r.lost) {
      if (conn == Conn::Handshake) {
        conn = Conn::NoAnswer;
        retryAt_ = now_ + 2000;
        dirty |= D_TOP | D_BTN;
        say(Level::Warn, "USB 機器はつながっていますが、ECU の応答がありません");
      }
      return;
    }
    version = r.ok ? parseVersion(r.ack) : EcuVersion{};
    dirty |= D_TOP;
    if (version.proto < MAP4_MIN_PROTO) {
      conn = Conn::OldFirmware;
      say(Level::Error, fmt("ECU のファームが古く、使えません（proto=%d、必要: %d 以上）", version.proto, MAP4_MIN_PROTO));
      return;
    }
    conn = Conn::Ready;
    dirty |= D_BTN;
    if (version.proto >= TELEMETRY_MIN_PROTO) client_.send("TELEM ON 100", nullptr);
    readDevice(false);
  });
}

void App::onTelemetry(const Telemetry& t) {
  lastRxMs_ = now_;
  if (conn != Conn::Ready) return;
  const int  row = activeRow(), rpm = live() ? live_.rpm : -1;
  const bool was = running();
  live_ = t;
  liveFresh_ = true;
  dwell.add(t);
  dirty |= D_LIVE;
  // グラフは描くのが重いので、見た目が変わるときだけ。滞在時間の色は 1 秒ごとに更新する
  if (t.rpm != rpm || activeRow() != row) dirty |= D_CHART;
  if (activeRow() != row) dirty |= D_TABLE;
  if (showHeat && t.row < MAP_MAX_ENTRIES && (int32_t)(now_ - heatAt_) >= 0) {
    heatAt_ = now_ + 1000;
    dirty |= D_CHART | D_TABLE;
  }
  if (running() != was) dirty |= D_BTN | D_TABLE;
  if (recording_) { recBuf_ += telemetryCsvLine(t); recCount_++; }
}

//==================== 実機とのやりとり ====================
// 確認ダイアログを開いている間に切断していることがあるので、実行の直前にも確かめる
bool App::canStart() {
  if (ready() && !busy && !liveBusy_) return true;
  say(Level::Warn, ready() ? "ECU と通信中です" : "ECU とつながっていません");
  return false;
}

void App::readDevice(bool syncEdit, std::function<void()> then) {
  busy = true;
  dirty |= D_BTN;
  client_.send("MAP?", [this, syncEdit, then](const Reply& dump) {
    if (!dump.ok) {
      busy = false;
      dirty |= D_BTN;
      say(Level::Error, "読み出しに失敗しました: " + dump.ack);
      return;
    }
    const Rows got = parseDump(dump.body);
    client_.send("MAP INFO", [this, syncEdit, then, got](const Reply& r) {
      busy = false;
      dirty |= D_BTN | D_TOP;
      if (!r.ok) { say(Level::Error, "状態の読み出しに失敗しました: " + r.ack); return; }
      info = parseInfo(r.body);
      if (got.empty() || !info.valid || info.crc != crc16(got)) {
        say(Level::Error, fmt("読み出した内容と ECU の CRC が一致しません（ECU %04X / 受信 %04X）。R で読み直してください",
                              info.crc, crc16(got)));
        return;
      }
      const bool untouched = rows.empty() || diffRows(device, rows).clean();
      device = got;
      std::string note;
      if (untouched) {
        rows = device;
      } else if (syncEdit && !diffRows(device, rows).clean()) {
        history_.commit(rows);
        rows = device;
        sel = 0;
        note = "。編集中の内容は Ctrl+Z で戻せます";
      }
      refresh();
      if (then) then();
      else say(Level::Ok, fmt("ECU から %d 行を読み出しました（%s, CRC %04X）", (int)device.size(),
                              info.src.c_str(), info.crc) + note);
    });
  });
}

void App::verifyCrc(uint16_t expect, bool quiet, std::function<void(bool)> then) {
  client_.send("MAP INFO", [this, expect, quiet, then](const Reply& r) {
    bool ok = false;
    if (r.ok) {
      info = parseInfo(r.body);
      ok = info.valid && info.crc == expect;
      dirty |= D_TOP;
    }
    if (!ok) say(Level::Error, r.ok ? fmt("CRC が一致しません（期待 %04X / ECU %04X）", expect, info.crc)
                                    : "CRC の確認に失敗しました: " + r.ack);
    else if (!quiet) say(Level::Ok, fmt("CRC 確認 OK（%04X）", expect));
    if (then) then(ok);
  });
}

// 変更行だけを MAP SET で送る。セッションを使わないのでテレメトリが途切れない
void App::push() {
  std::vector<std::string> lines;
  for (int i : diff.changed) lines.push_back(setLine(rows[i]));
  const uint16_t crc = crc16(rows);
  const int n = (int)lines.size();
  busy = true;
  dirty |= D_BTN;
  client_.sendAll(lines, [this, crc, n](bool ok, size_t sent, const Reply& last) {
    if (!ok) {
      const std::string why = last.ack;
      if (last.lost && !link_.session()) return;
      readDevice(false, [this, sent, n, why] {
        say(Level::Error, fmt("%d 行のうち %d 行で止まりました: ", n, (int)sent) + why);
      });
      return;
    }
    verifyCrc(crc, true, [this, n](bool match) {
      readDevice(false, [this, n, match] {
        if (match) say(Level::Ok, fmt("%d 行を ECU へ反映しました（RAM。残すには Ctrl+S で保存）", n));
      });
    });
  });
}

// MAP BEGIN〜END の一括転送。ECU は検証に通ったときだけ原子的に切り替える
void App::upload() {
  std::vector<std::string> lines{ "MAP BEGIN" };
  for (const Row& r : rows) lines.push_back(fmt("%d,%d,%d,%d", r.rpm(), r.inj(), r.ign(), r.end()));
  lines.push_back("MAP END");
  const uint16_t crc = crc16(rows);
  const int n = (int)rows.size();
  busy = true;
  dirty |= D_BTN;
  say(Level::Info, fmt("%d 行を転送しています…", n));
  client_.sendAll(lines, [this, crc, n](bool ok, size_t, const Reply& last) {
    if (!ok) {
      const std::string why = last.ack;
      if (last.lost && !link_.session()) return;
      client_.send("MAP ABORT", [this, why](const Reply&) {
        readDevice(false, [this, why] { say(Level::Error, "転送に失敗しました: " + why); });
      });
      return;
    }
    verifyCrc(crc, true, [this, n](bool match) {
      readDevice(false, [this, n, match] {
        if (match) say(Level::Ok, fmt("%d 行を転送しました（RAM。残すには Ctrl+S で保存）", n));
      });
    });
  });
}

void App::save(int attempt) {
  busy = true;
  dirty |= D_BTN;
  client_.send("MAP SAVE", [this, attempt](const Reply& r) {
    if (!r.ok && !r.lost && r.ack.find("ENGINE_RUNNING") != std::string::npos && attempt < SAVE_RETRIES) {
      say(Level::Warn, fmt("ENGINE_RUNNING が返りました。再試行します (%d/%d)", attempt, SAVE_RETRIES));
      later_.push_back({ now_ + SAVE_RETRY_MS, [this, attempt] { save(attempt + 1); } });
      return;
    }
    if (r.lost && !link_.session()) return;
    const bool ok = r.ok;
    const std::string text = !ok && r.ack.find("ENGINE_RUNNING") != std::string::npos
                               ? std::string("ECU が保存を断りました（回転数が 0 になっていません。センサのノイズでも起きます）")
                           : !ok ? "EEPROM への保存に失敗しました: " + r.ack
                           : r.ack.find("UNCHANGED") != std::string::npos
                               ? std::string("EEPROM の内容は同じなので、書き込みませんでした")
                               : std::string("EEPROM へ保存しました");
    readDevice(false, [this, ok, text] { say(ok ? Level::Ok : Level::Error, text); });
  });
}

void App::simple(const char* line, const char* label) {
  busy = true;
  dirty |= D_BTN;
  const std::string name = label;
  client_.send(line, [this, name](const Reply& r) {
    if (r.lost && !link_.session()) return;
    const bool ok = r.ok;
    const std::string ack = r.ack;
    readDevice(ok, [this, ok, name, ack] {
      say(ok ? Level::Ok : Level::Error, ok ? name + "ました" : name + "ませんでした: " + ack);
    });
  });
}

//==================== ライブ適用 ====================
void App::liveStop(Level l, const std::string& why) {
  liveOn_ = false;
  livePending_ = false;
  dirty |= D_BTN;
  say(l, why);
}

// 編集のたびに呼ぶ。送信中に届いた編集は捨てずに保留し、終わってからまとめて送る
void App::liveKick() {
  if (!liveOn_ || !ready() || busy) return;
  liveUntil_ = now_ + LIVE_ARM_MS;
  livePending_ = true;
  if (!liveBusy_) liveStep();
}

void App::liveStep() {
  livePending_ = false;
  if (!liveOn_) { liveBusy_ = false; dirty |= D_BTN; return; }
  if (!diff.breakpointsMatch || error != MapErr::None) {
    liveBusy_ = false;
    say(Level::Warn, error != MapErr::None ? std::string("送れません: ") + mapErrText(error)
                                           : "RPM の構成が ECU と違うので、ライブ適用できません（T で全行を転送）");
    return;
  }
  if (diff.changed.empty()) { liveBusy_ = false; return; }
  const StepViolation v = liveStepViolation(device, rows, diff.changed);
  if (v.row >= 0) {
    liveBusy_ = false;
    say(Level::Warn, fmt("%d rpm の%sの変化が大きすぎるので送りません（%s、上限 ±%s%s）。Ctrl+Enter で送信できます",
                         rows[v.row].rpm(), fieldMeta(v.field).name, formatDelta(v.field, v.delta).c_str(),
                         formatValue(v.field, fieldMeta(v.field).liveMaxStep).c_str(), fieldMeta(v.field).unit));
    return;
  }

  liveBusy_ = true;
  std::vector<std::string> lines;
  std::vector<Row> sentRows;
  for (int i : diff.changed) { lines.push_back(setLine(rows[i])); sentRows.push_back(rows[i]); }
  client_.sendAll(lines, [this, sentRows](bool ok, size_t sent, const Reply& last) {
    // OK SET が返った行だけを反映済みとする
    for (size_t k = 0; k < sent; k++)
      for (Row& d : device) if (d.rpm() == sentRows[k].rpm()) d = sentRows[k];
    refresh();
    if (!ok) {
      liveBusy_ = false;
      if (last.lost && !link_.session()) return;
      liveStop(Level::Error, "ライブ適用に失敗したので解除しました: " + last.ack);
      return;
    }
    if (livePending_) { liveStep(); return; }
    verifyCrc(crc16(device), true, [this](bool match) {
      liveBusy_ = false;
      dirty |= D_BTN;
      if (!match) { liveStop(Level::Error, "ECU の CRC が合わないのでライブ適用を解除しました。R で読み直してください"); return; }
      if (livePending_) liveStep();
      else say(Level::Ok, "ライブ適用: ECU へ反映しました");
    });
  });
}

//==================== 編集 ====================
uint32_t App::target() const { return sel ? sel : (rows.empty() ? 0 : 1u << curRow); }

void App::edit(const Rows& next) {
  if (next == rows) return;
  history_.commit(rows);
  rows = next;
  refresh();
  liveKick();
}

bool App::structureLocked() {
  if (!running()) return false;
  say(Level::Warn, "エンジン稼働中は RPM と行の構成を変えられません");
  return true;
}

void App::moveCursor(int dRow, int dCol, bool extend) {
  if (rows.empty()) return;
  const int from = curRow;
  curRow = std::max(0, std::min((int)rows.size() - 1, curRow + dRow));
  curField = (Field)std::max(0, std::min((int)F_END, (int)curField + dCol));
  if (extend) {
    if (anchor_ < 0) anchor_ = from;
    const int a = std::min(anchor_, curRow), b = std::max(anchor_, curRow);
    sel = 0;
    for (int i = a; i <= b; i++) sel |= 1u << i;
  } else {
    anchor_ = -1;
  }
  dirty |= D_TABLE | D_CHART | D_MSG;
}

void App::tapCell(int row, Field f) {
  if (modal != Modal::None || row < 0 || row >= (int)rows.size()) return;
  editing = false;
  curRow = row;
  curField = f;
  anchor_ = -1;
  dirty |= D_TABLE | D_CHART | D_MSG;
}

void App::dragBegin(int row, Field f) {
  if (modal != Modal::None || row < 0 || row >= (int)rows.size() || f == F_RPM) return;
  tapCell(row, f);
  dragRow_ = row;
  dragField_ = f;
  dragBefore_ = rows;
}

void App::dragTo(int value) {
  if (dragRow_ < 0 || dragRow_ >= (int)rows.size()) return;
  const int v = clampField(dragField_, value);
  if (rows[dragRow_].v[dragField_] == v) return;
  rows[dragRow_].v[dragField_] = v;
  refresh();
}

// ドラッグ中は履歴にも ECU にも送らず、指を離したときに 1 回の編集として確定する
void App::dragEnd() {
  if (dragRow_ < 0) return;
  dragRow_ = -1;
  if (rows == dragBefore_ || rows.size() != dragBefore_.size()) return;
  const Rows after = rows;
  rows = dragBefore_;
  edit(after);
}

bool App::commitInput() {
  editing = false;
  dirty |= D_TABLE | D_MSG;
  if (input.empty()) return true;
  int v;
  if (!parseValue(curField, input, v)) {
    const FieldMeta& m = fieldMeta(curField);
    say(Level::Error, fmt("%s は %s〜%s %s で入力してください（入力: %s）", m.name, formatValue(curField, m.min).c_str(),
                          formatValue(curField, m.max).c_str(), m.unit, input.c_str()));
    return false;
  }
  if (curField == F_RPM && v != rows[curRow].rpm() && structureLocked()) return false;
  Rows next = rows;
  next[curRow].v[curField] = v;
  edit(next);
  return true;
}

//==================== 操作 ====================
void App::act(Act a) {
  if (modal == Modal::Menu) closeModal();
  if (modal != Modal::None) return;
  if (editing && !commitInput()) return;

  if (!enabled(a)) {
    if (a == Act::InsertRow || a == Act::DeleteRows) { if (structureLocked()) return; }
    const char* why = "今は実行できません";
    if (rows.empty()) why = "MAP がありません。ECU をつなぐか、F で CSV を開いてください";
    if (a == Act::Read || a == Act::Push || a == Act::Upload || a == Act::Save || a == Act::Load ||
        a == Act::Default || a == Act::Live) {
      if (!ready()) why = "ECU とつながっていません";
      else if (busy || liveBusy_) why = "ECU と通信中です";
      else if (a == Act::Save) why = "EEPROM への保存はエンジン停止中だけできます";
      else if (error != MapErr::None) why = mapErrText(error);
      else if (a == Act::Push) why = diff.breakpointsMatch ? "ECU との違いはありません"
                                                           : "RPM の構成が ECU と違います。T で全行を転送してください";
    }
    say(Level::Warn, why);
    return;
  }

  auto trim = [this](std::function<Rows(uint32_t)> fn) {
    if (curField == F_RPM) { say(Level::Warn, "RPM は数字を直接入力して変えてください"); return; }
    edit(fn(target()));
  };
  auto needRange = [this] {
    if (curField != F_RPM && __builtin_popcount(sel) < 3) {
      say(Level::Warn, "3 行以上を選んでください（Aa+↑↓ で範囲、スペースで 1 行ずつ）");
      return true;
    }
    return false;
  };

  switch (a) {
    case Act::Menu:
      modal = Modal::Menu;
      modalTitle = "メニュー";
      dirty |= D_ALL;
      break;
    case Act::Read:
      readDevice(true);
      break;
    case Act::Push:
      push();
      break;
    case Act::Upload: {
      std::vector<std::string> lines{ fmt("%d 行すべてを ECU の RAM へ転送します。", (int)rows.size()) };
      if (running()) lines.push_back("【注意】エンジンが回っています。転送中はテレメトリが止まります。");
      int shown = 0;
      for (const Issue& i : issues) if (i.error && shown++ < 4) lines.push_back("・" + i.text);
      confirm("全行を転送", lines, [this] { if (canStart()) upload(); });
      break;
    }
    case Act::Save: {
      std::vector<std::string> lines{ "ECU の RAM にある MAP を EEPROM へ保存します。" };
      if (!diff.clean()) lines.push_back("【注意】まだ ECU へ送っていない編集があります。それは保存されません。");
      confirm("EEPROM へ保存", lines, [this] { if (canStart()) save(1); });
      break;
    }
    case Act::Load: {
      std::vector<std::string> lines{ "ECU の MAP を、EEPROM に保存した内容に戻します。" };
      if (running()) lines.push_back("【注意】エンジンが回っています。すぐに反映されます。");
      confirm("EEPROM から読み直し", lines, [this] { if (canStart()) simple("MAP LOAD", "EEPROM から読み直し"); });
      break;
    }
    case Act::Default: {
      std::vector<std::string> lines{ "ECU の MAP を、ファーム内蔵の MAP に戻します（EEPROM は変えません）。" };
      if (running()) lines.push_back("【注意】エンジンが回っています。すぐに反映されます。");
      confirm("内蔵 MAP へ戻す", lines, [this] { if (canStart()) simple("MAP DEFAULT", "内蔵 MAP へ戻し"); });
      break;
    }
    case Act::Live:
      if (liveOn_) { liveStop(Level::Info, "ライブ適用を解除しました"); break; }
      if (!diff.clean()) {
        // 未送信の編集が残ったまま有効にすると、次の 1 打鍵でまとめて送られてしまう
        say(Level::Warn, "未送信の変更があります。Ctrl+Enter で送るか、V で戻してから有効にしてください");
        break;
      }
      liveOn_ = true;
      liveUntil_ = now_ + LIVE_ARM_MS;
      say(Level::Warn, "ライブ適用を有効にしました。編集はすぐ ECU へ送られます（60 秒操作がないと解除）");
      dirty |= D_BTN;
      break;
    case Act::Undo: case Act::Redo: {
      const Rows before = rows;
      if (a == Act::Undo ? !history_.undo(rows) : !history_.redo(rows)) break;
      // 稼働中に行の構成が変わる取り消しは、編集と同じ理由で受け付けない
      if (running() && !diffRows(before, rows).breakpointsMatch) {
        if (a == Act::Undo) history_.redo(rows); else history_.undo(rows);
        structureLocked();
        break;
      }
      refresh();
      liveKick();
      break;
    }
    case Act::Revert: {
      if (!diff.breakpointsMatch) {
        if (structureLocked()) break;
        edit(device);
        say(Level::Info, "ECU の値に戻しました（行の構成が違ったので全行）");
        break;
      }
      Rows next = rows;
      const uint32_t m = target();
      for (size_t i = 0; i < next.size(); i++) if ((m >> i) & 1u) next[i] = device[i];
      edit(next);
      break;
    }
    case Act::Plus:    trim([this](uint32_t m) { return trimDelta(rows, m, curField, 1); }); break;
    case Act::Minus:   trim([this](uint32_t m) { return trimDelta(rows, m, curField, -1); }); break;
    case Act::Plus10:  trim([this](uint32_t m) { return trimDelta(rows, m, curField, 10); }); break;
    case Act::Minus10: trim([this](uint32_t m) { return trimDelta(rows, m, curField, -10); }); break;
    case Act::RatioUp:   trim([this](uint32_t m) { return trimRatio(rows, m, curField, 0.05); }); break;
    case Act::RatioDown: trim([this](uint32_t m) { return trimRatio(rows, m, curField, -0.05); }); break;
    case Act::Interp: if (!needRange()) trim([this](uint32_t m) { return interpolate(rows, m, curField); }); break;
    case Act::Smooth: if (!needRange()) trim([this](uint32_t m) { return smooth(rows, m, curField); }); break;
    case Act::SelectAll:
      sel = (1u << rows.size()) - 1;
      dirty |= D_TABLE | D_CHART | D_MSG;
      break;
    case Act::SelectNone:
      sel = 0;
      anchor_ = -1;
      dirty |= D_TABLE | D_CHART | D_MSG;
      break;
    case Act::InsertRow:
      if (rows.size() >= (size_t)MAP_MAX_ENTRIES) { say(Level::Warn, "行数が上限 24 です"); break; }
      prompt("行を追加", "", { "追加する RPM を入力してください。", "噴射・進角・終了は、今その回転数で使われる行の値を写します。" },
             [this](const std::string& s) {
        int rpm;
        if (!parseValue(F_RPM, s, rpm)) { say(Level::Error, "RPM は 1〜20000 の整数で入力してください"); return false; }
        if (structureLocked()) return true;
        for (const Row& r : rows) if (r.rpm() == rpm) { say(Level::Error, "同じ RPM の行がもうあります"); return false; }
        const int src = rowForRpm(rows, rpm);
        Row r = rows[src >= 0 ? src : (int)rows.size() - 1];
        r.v[F_RPM] = rpm;
        const Rows next = insertRow(rows, r);
        sel = 0;
        for (size_t i = 0; i < next.size(); i++) if (next[i].rpm() == rpm) curRow = (int)i;
        edit(next);
        say(Level::Ok, fmt("%d rpm の行を追加しました（ECU へは T で転送）", rpm));
        return true;
      });
      break;
    case Act::DeleteRows: {
      if (structureLocked()) break;
      const uint32_t m = target();
      const Rows next = removeRows(rows, m);
      if (next == rows) { say(Level::Warn, "すべての行は削除できません"); break; }
      const int n = (int)(rows.size() - next.size());
      sel = 0;
      edit(next);
      say(Level::Info, fmt("%d 行を削除しました（Ctrl+Z で戻せます。ECU へは T で転送）", n));
      break;
    }
    case Act::OpenCsv:
      openFiles();
      break;
    case Act::SaveCsv:
      if (!sd_.ready()) { say(Level::Error, "SD カードがありません"); break; }
      prompt("CSV に保存", "RPM_EDIT.CSV", { "SD カードのルートに保存します。ファイル名を入力してください。" },
             [this](const std::string& s) {
        std::string name = s;
        for (char c : name)
          if (!isalnum((unsigned char)c) && c != '_' && c != '-' && c != '.') {
            say(Level::Error, "ファイル名に使えるのは英数字と _ - . です");
            return false;
          }
        std::string up = name;
        for (char& c : up) c = (char)toupper((unsigned char)c);
        if (up.size() < 4 || up.compare(up.size() - 4, 4, ".CSV") != 0) name += ".CSV";
        if (sd_.exists(name)) {
          confirm("上書きの確認", { name + " はもうあります。上書きしますか？" }, [this, name] { saveFile(name); });
          return true;
        }
        saveFile(name);
        return true;
      });
      break;
    case Act::Record:
      toggleRecord();
      break;
    case Act::DwellReset:
      dwell.reset();
      dirty |= D_CHART | D_TABLE;
      say(Level::Info, "滞在時間を消しました");
      break;
    case Act::ToggleHeat:
      showHeat = !showHeat;
      dirty |= D_CHART | D_TABLE;
      break;
    case Act::Issues:
      modal = Modal::Issues;
      modalTitle = fmt("警告の一覧（%d 件）", (int)issues.size());
      listIndex = 0;
      dirty |= D_ALL;
      break;
    case Act::None:
      break;
  }
}

//==================== ダイアログ ====================
void App::confirm(const std::string& title, std::vector<std::string> lines, std::function<void()> yes) {
  modal = Modal::Confirm;
  modalTitle = title;
  modalLines = std::move(lines);
  onYes_ = std::move(yes);
  dirty |= D_ALL;
}

void App::prompt(const std::string& title, const std::string& initial, std::vector<std::string> lines,
                 std::function<bool(const std::string&)> ok) {
  modal = Modal::Prompt;
  modalTitle = title;
  modalLines = std::move(lines);
  input = initial;
  onInput_ = std::move(ok);
  say(Level::Info, "");          // 入力画面は直前のメッセージを入力の誤りとして出すので、前の操作の分を残さない
  dirty |= D_ALL;
}

void App::closeModal() {
  modal = Modal::None;
  onYes_ = nullptr;
  onInput_ = nullptr;
  input.clear();
  dirty |= D_ALL;
}

void App::modalOk() {
  switch (modal) {
    case Modal::Confirm: {
      auto yes = onYes_;
      closeModal();
      if (yes) yes();
      break;
    }
    case Modal::Prompt: {
      auto fn = onInput_;
      const std::string s = input;
      const Modal before = modal;
      const std::string title = modalTitle;
      if (!fn) { closeModal(); break; }
      if (!fn(s)) { dirty |= D_MODAL | D_MSG; break; }
      if (modal == before && modalTitle == title) closeModal();   // 続けて確認ダイアログを開いたときは閉じない
      break;
    }
    case Modal::Files:
      fileTap(listIndex);
      break;
    default:
      closeModal();
  }
}

void App::modalCancel() { closeModal(); }

//==================== SD カード ====================
void App::openFiles() {
  if (!sd_.ready()) { say(Level::Error, "SD カードがありません"); return; }
  files = sd_.listCsv();
  if (files.empty()) { say(Level::Warn, "SD カードのルートに CSV がありません"); return; }
  modal = Modal::Files;
  modalTitle = "CSV を開く";
  listIndex = 0;
  dirty |= D_ALL;
}

void App::fileTap(int i) {
  if (modal != Modal::Files || i < 0 || i >= (int)files.size()) return;
  const std::string name = files[i];
  closeModal();
  loadFile(name);
}

void App::loadFile(const std::string& name) {
  if (structureLocked()) return;
  std::string text, err;
  Rows next;
  if (!sd_.read(name, text)) { say(Level::Error, name + " を読めませんでした"); return; }
  if (!parseCsv(text, next, err)) { say(Level::Error, name + ": " + err); return; }
  if (next.size() > (size_t)MAP_MAX_ENTRIES) { say(Level::Error, name + ": 行数が上限 24 を超えています"); return; }
  if (liveOn_) liveStop(Level::Info, "");   // 別の MAP を開いたとたんに送られるのを防ぐ
  sel = 0;
  edit(next);
  if (error != MapErr::None) say(Level::Error, name + " は転送できません: " + mapErrText(error));
  else say(Level::Ok, fmt("%s を開きました（%d 行、CRC %04X）。ECU へは T で転送", name.c_str(), (int)rows.size(), crc16(rows)));
}

void App::saveFile(const std::string& name) {
  if (sd_.write(name, formatCsv(rows))) say(Level::Ok, name + " に保存しました");
  else say(Level::Error, name + " に書き込めませんでした");
}

void App::toggleRecord() {
  if (recording_) {
    flushRecord(true);
    if (!recording_) return;   // 最後の書き込みに失敗した
    recording_ = false;
    say(Level::Ok, fmt("記録を止めました: %s（%u サンプル）", recName_.c_str(), (unsigned)recCount_));
    return;
  }
  if (!sd_.ready()) { say(Level::Error, "SD カードがありません"); return; }
  const std::string ts = timestamp ? timestamp() : "";
  recName_ = "telemetry_" + ts + ".csv";
  for (int i = 1; ts.empty() || sd_.exists(recName_); i++) {
    recName_ = "telemetry_" + (ts.empty() ? ts : ts + "_") + fmt("%03d", i) + ".csv";
    if (!sd_.exists(recName_)) break;
    if (i >= 999) { say(Level::Error, "記録ファイルの名前を決められません"); return; }
  }
  if (!sd_.write(recName_, TELEMETRY_CSV_HEADER)) { say(Level::Error, "SD カードに書き込めませんでした"); return; }
  recording_ = true;
  recCount_ = 0;
  recBuf_.clear();
  recFlushAt_ = now_ + 1000;
  say(Level::Ok, recName_ + " に記録しています（G で停止）");
}

void App::flushRecord(bool force) {
  if (!force && (int32_t)(now_ - recFlushAt_) < 0) return;
  recFlushAt_ = now_ + 1000;
  dirty |= D_MSG;
  if (recBuf_.empty()) return;
  if (!sd_.append(recName_, recBuf_)) {
    recording_ = false;
    say(Level::Error, "SD カードに書き込めないので、記録を止めました");
  }
  recBuf_.clear();
}

//==================== キー ====================
void App::key(const Key& k) {
  if (k.code == Key::None) return;

  //--- ダイアログ ---
  if (modal == Modal::Prompt) {
    if (k.code == Key::Esc) modalCancel();
    else if (k.code == Key::Enter && !k.repeat) modalOk();
    else if (k.code == Key::Backspace && !input.empty()) input.pop_back();
    else if (k.code == Key::Char && !k.ctrl && input.size() < 32) input += k.ch;
    dirty |= D_MODAL;
    return;
  }
  if (modal == Modal::Confirm) {
    if (k.repeat) return;
    if (k.code == Key::Esc || (k.code == Key::Char && k.ch == 'n')) modalCancel();
    else if (k.code == Key::Enter || (k.code == Key::Char && k.ch == 'y')) modalOk();
    return;
  }
  if (modal == Modal::Files || modal == Modal::Issues) {
    const int n = (int)(modal == Modal::Files ? files.size() : issues.size());
    if (k.code == Key::Esc) modalCancel();
    else if (k.code == Key::Enter && !k.repeat) modalOk();
    else if (k.code == Key::Up) listIndex = std::max(0, listIndex - 1);
    else if (k.code == Key::Down) listIndex = std::max(0, std::min(n - 1, listIndex + 1));
    dirty |= D_MODAL;
    return;
  }
  if (modal == Modal::Menu && (k.code == Key::Esc || (k.code == Key::Char && k.ch == 'm' && !k.ctrl))) {
    if (!k.repeat) modalCancel();
    return;
  }

  //--- セルへの直接入力 ---
  if (editing) {
    switch (k.code) {
      case Key::Char:
        if (!k.ctrl && ((k.ch >= '0' && k.ch <= '9') || k.ch == '.')) {
          if (input.size() < 6) input += k.ch;
          dirty |= D_TABLE | D_MSG;
        }
        return;
      case Key::Backspace:
        if (!input.empty()) input.pop_back();
        dirty |= D_TABLE | D_MSG;
        return;
      case Key::Esc:
        editing = false;
        dirty |= D_TABLE | D_MSG;
        return;
      case Key::Enter:
        if (!k.repeat && !k.ctrl && commitInput()) moveCursor(1, 0, false);
        return;
      case Key::Up: case Key::Down: case Key::Left: case Key::Right: case Key::Tab:
        if (!commitInput()) return;
        break;   // 確定してから通常の移動をする
      default:
        return;
    }
  }

  if (modal == Modal::None) {
    switch (k.code) {
      case Key::Up:    moveCursor(-1, 0, k.shift); return;
      case Key::Down:  moveCursor(1, 0, k.shift); return;
      case Key::Left:  moveCursor(0, -1, false); return;
      case Key::Right: moveCursor(0, 1, false); return;
      case Key::Tab:
        if (!rows.empty()) { curField = curField == F_END ? F_INJ : (Field)(curField + 1); dirty |= D_TABLE | D_CHART | D_MSG; }
        return;
      case Key::Esc:
        act(Act::SelectNone);
        return;
      default:
        break;
    }
    if (k.repeat && !(k.code == Key::Char && (k.ch == '+' || k.ch == '-' || k.ch == '[' || k.ch == ']'))) return;
    if (k.code == Key::Enter && !k.ctrl) {
      if (rows.empty()) return;
      if (curField == F_RPM && structureLocked()) return;
      editing = true;
      input = formatValue(curField, rows[curRow].v[curField]);
      dirty |= D_TABLE | D_MSG;
      return;
    }
    if (k.code == Key::Char && !k.ctrl && k.ch >= '0' && k.ch <= '9') {
      if (rows.empty() || (curField == F_RPM && structureLocked())) return;
      editing = true;
      input = std::string(1, k.ch);
      dirty |= D_TABLE | D_MSG;
      return;
    }
    if (k.code == Key::Char && !k.ctrl && k.ch == ' ') {
      if (!rows.empty()) sel ^= 1u << curRow;
      anchor_ = -1;
      dirty |= D_TABLE | D_CHART | D_MSG;
      return;
    }
    if (k.code == Key::Char && !k.ctrl && (k.ch == 'm' || k.ch == 'M' || k.ch == '?')) { act(Act::Menu); return; }
  }
  if (k.repeat && modal == Modal::Menu) return;

  if (k.code == Key::Delete) { act(Act::DeleteRows); return; }
  const char ch = k.code == Key::Enter ? '\n' : k.code == Key::Char ? (char)tolower((unsigned char)k.ch) : 0;
  if (!ch) return;
  for (int i = 0; i < ACTION_COUNT; i++)
    if (ACTIONS[i].key == ch && ACTIONS[i].ctrl == k.ctrl) { act(ACTIONS[i].act); return; }
}
