// 画面（1280x720 横向き）。状態は App が持ち、ここは描画と、タッチ位置→操作の変換だけを行う。
#pragma once

#include <M5Unified.h>
#include "app.h"

struct UiStatus {                 // App の外にある表示項目
  bool keyboard = false, sd = false, unsupportedUsb = false;
  int battery = -1;
  uint32_t usbId = 0;
  bool operator==(const UiStatus& o) const {
    return keyboard == o.keyboard && sd == o.sd && unsupportedUsb == o.unsupportedUsb && battery == o.battery && usbId == o.usbId;
  }
};

class Ui {
public:
  bool begin();
  void render(App& app, const UiStatus& st);   // app.dirty の領域だけ描く
  void touch(App& app, const m5::touch_detail_t& t);
  void down(App& app, int x, int y);
  void move(App& app, int x, int y);
  void up(App& app, int x, int y);
  M5Canvas& canvas() { return cv_; }
  int verifyScreen();                          // 表示中の内容と canvas の違う画素数（転送の確認用）
  void noteInput() { inputMs_ = millis(); }    // キーやタッチの操作があった
  uint32_t pushUs = 0;                         // 画面への転送にかかった時間の累計（性能の確認用）

private:
  struct Rect {
    int x, y, w, h;
    bool has(int px, int py) const { return px >= x && px < x + w && py >= y && py < y + h; }
  };
  void push(const Rect& r);
  void text(const std::string& s, int x, int y, const lgfx::IFont* f, uint32_t c, textdatum_t d = textdatum_t::middle_left);
  std::string fit(const std::string& s, int w, const lgfx::IFont* f);
  void pill(const Rect& r, const std::string& s, uint32_t fill, uint32_t fg);
  void button(const Rect& r, const char* label, const char* key, bool enabled, bool active);

  void drawTop(const App& a, const UiStatus& st);
  void drawLive(const App& a);
  void drawChart(const App& a, const Rect& r, Field f);
  void drawTable(const App& a);
  void drawMessage(const App& a);
  void drawButtons(const App& a);
  void drawModal(const App& a);
  Field secondField(const App& a) const { return a.curField == F_END ? F_END : F_IGN; }

  struct Plot { int x0, x1, y0, y1; double rpmMax; int vMax; };
  Plot plot(const App& a, const Rect& r, Field f) const;
  int  tableTop(const App& a) const;

  M5Canvas cv_;
  UiStatus shown_;
  uint32_t inputMs_ = 0, chartMs_ = 0;
  mutable int scroll_ = 0;
  std::vector<std::pair<Rect, Act>> menuHits_;
  Rect okRect_{}, cancelRect_{}, listRect_{};
  int listFirst_ = 0;

  // ドラッグ（触れた点からの相対移動で値を変える。触れただけでは値は動かない）
  bool pressed_ = false, dragging_ = false;
  int  downY_ = 0, downX_ = 0, dragStart_ = 0;
  Field dragField_ = F_INJ;
  int  dragRow_ = -1, dragH_ = 1, dragVMax_ = 1;
};
