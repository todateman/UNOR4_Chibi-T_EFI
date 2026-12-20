#include "keyboard.h"

#include <Wire.h>

static constexpr uint8_t ADDR = 0x6D;
static constexpr int PIN_SDA = 0, PIN_SCL = 1, PIN_INT = 50;
static constexpr uint8_t REG_INT_CFG = 0x00, REG_INT_STAT = 0x01, REG_EVENT_NUM = 0x02,
                         REG_MODE = 0x10, REG_KEY_EVENT = 0x20, REG_FW = 0xFE;
static constexpr uint32_t REPEAT_DELAY_MS = 400, REPEAT_MS = 70;
static constexpr int COLS = 14, KEYS = 70;

// 刻印どおりの並び（5 行 x 14 列）。文字でないキーは制御コードで表す（意味は translate() を参照）
static const char BASE[KEYS + 1] =
    "\x01" "1234567890-+" "\x02"
    "`!@#$%^&*()[]\\"
    "\x03" "qwertyuiop;'" "\x04"
    "\x0F\x0F" "asdfghjkl" "\x05" "_" "\x06"
    "\x0F\x0F" "zxcvbnm." "\x07\x08\x09" " ";
static const char SYM[KEYS + 1] =
    "\x01" "1234567890-+" "\x02"
    "~?@#$%^&/<>{}|"
    "\x03" "qwertyuiop:\"" "\x04"
    "\x0F\x0F" "asdfghjkl" "\x05" "=" "\x06"
    "\x0F\x0F" "zxcvbnm," "\x07\x08\x09" " ";
static_assert(sizeof(BASE) == KEYS + 1 && sizeof(SYM) == KEYS + 1, "キー表は 70 個");

static constexpr int IDX_SYM = 3 * COLS, IDX_AA = 3 * COLS + 1, IDX_CTRL = 4 * COLS, IDX_ALT = 4 * COLS + 1;

bool Tab5Keyboard::readReg(uint8_t reg, uint8_t& v) {
  Wire.beginTransmission(ADDR);
  Wire.write(reg);
  if (Wire.endTransmission(false) != 0) return false;
  if (Wire.requestFrom(ADDR, (uint8_t)1) != 1) return false;
  v = Wire.read();
  return true;
}

bool Tab5Keyboard::writeReg(uint8_t reg, uint8_t v) {
  Wire.beginTransmission(ADDR);
  Wire.write(reg);
  Wire.write(v);
  return Wire.endTransmission() == 0;
}

void Tab5Keyboard::begin() {
  Wire.begin(PIN_SDA, PIN_SCL, 400000);
  Wire.setTimeOut(20);
  pinMode(PIN_INT, INPUT_PULLUP);
  present_ = probe();
}

bool Tab5Keyboard::probe() {
  if (!readReg(REG_FW, fw_)) return false;
  // Normal モード、割り込みは Normal だけ。たまっているイベントは捨てる
  return writeReg(REG_MODE, 0) && writeReg(REG_INT_CFG, 0x01) && writeReg(REG_EVENT_NUM, 0) && writeReg(REG_INT_STAT, 0);
}

Key Tab5Keyboard::translate(uint8_t idx) const {
  Key k;
  const char c = (sym_ ? SYM : BASE)[idx];
  k.ctrl = ctrl_;
  k.shift = aa_;
  switch (c) {
    case 0x01: k.code = Key::Esc; break;
    case 0x02: k.code = Key::Delete; break;
    case 0x03: k.code = Key::Tab; break;
    case 0x04: k.code = Key::Backspace; break;
    case 0x05: k.code = Key::Up; break;
    case 0x06: k.code = Key::Enter; break;
    case 0x07: k.code = Key::Left; break;
    case 0x08: k.code = Key::Down; break;
    case 0x09: k.code = Key::Right; break;
    case 0x0F: break;
    default:
      k.code = Key::Char;
      k.ch = (aa_ && !ctrl_ && c >= 'a' && c <= 'z') ? (char)(c - 32) : c;
  }
  return k;
}

void Tab5Keyboard::event(uint8_t raw, uint32_t now) {
  const bool down = raw & 0x80;
  const int idx = ((raw >> 4) & 7) * COLS + (raw & 0x0F);
  if (idx >= KEYS || (raw & 0x0F) >= COLS) return;
  if (idx == IDX_SYM)  { sym_ = down; return; }
  if (idx == IDX_AA)   { aa_ = down; return; }
  if (idx == IDX_CTRL) { ctrl_ = down; return; }
  if (idx == IDX_ALT)  return;
  if (!down) {
    if (held_ == idx) held_ = -1;
    return;
  }
  held_ = idx;
  repeatAt_ = now + REPEAT_DELAY_MS;
  const Key k = translate(idx);
  if (k.code != Key::None) queue_.push_back(k);
}

void Tab5Keyboard::poll(uint32_t now) {
  if (!present_) {
    if ((int32_t)(now - probeAt_) < 0) return;
    probeAt_ = now + 2000;         // あとから付けても使えるように探し続ける
    present_ = probe();
    errors_ = 0;
    return;
  }
  // INT が下がったら読む。取りこぼしに備えて 100ms ごとにも読む
  if (digitalRead(PIN_INT) == LOW || (int32_t)(now - pollAt_) >= 0) {
    pollAt_ = now + 100;
    uint8_t n = 0, raw = 0;
    bool ok = readReg(REG_EVENT_NUM, n);
    for (int i = 0; ok && i < 32 && n > 0 && n <= 32; i++) {
      ok = readReg(REG_KEY_EVENT, raw);
      if (!ok || raw == 0xFF) break;
      event(raw, now);
      ok = readReg(REG_EVENT_NUM, n);
    }
    if (ok) ok = writeReg(REG_INT_STAT, 0);
    errors_ = ok ? 0 : errors_ + 1;
    if (errors_ >= 5) {            // 外された。押しっぱなしの状態を残さない
      present_ = sym_ = aa_ = ctrl_ = false;
      held_ = -1;
      return;
    }
  }
  if (held_ >= 0 && (int32_t)(now - repeatAt_) >= 0) {
    repeatAt_ = now + REPEAT_MS;
    Key k = translate(held_);
    k.repeat = true;
    if (k.code != Key::None && queue_.empty()) queue_.push_back(k);
  }
}

bool Tab5Keyboard::next(Key& k) {
  if (queue_.empty()) return false;
  k = queue_.front();
  queue_.pop_front();
  return true;
}
