// Tab5 Keyboard（SKU A164、Ext.Port1 の I2C、70 キー）。
//
// キーを離したことも分かる Normal モードで使い、長押しの連続入力はこちらで作る。
// レジスタは M5Stack の M5Unit-KEYBOARD（unit_Tab5Keyboard.hpp）による。
#pragma once

#include <Arduino.h>
#include <deque>

#include "app.h"

class Tab5Keyboard {
public:
  void begin();
  void poll(uint32_t now);
  bool next(Key& k);
  bool present() const { return present_; }
  uint8_t firmware() const { return fw_; }

private:
  bool readReg(uint8_t reg, uint8_t& v);
  bool writeReg(uint8_t reg, uint8_t v);
  bool probe();
  void event(uint8_t raw, uint32_t now);
  Key  translate(uint8_t idx) const;

  bool     present_ = false;
  uint8_t  fw_ = 0, errors_ = 0;
  bool     sym_ = false, aa_ = false, ctrl_ = false;
  int      held_ = -1;             // 連続入力の対象（最後に押したキー）
  uint32_t repeatAt_ = 0, probeAt_ = 0, pollAt_ = 0;
  std::deque<Key> queue_;
};
