// M5Stack Tab5 用 MAP チューナ。UNO R4 の ECU を USB-A につなぎ、PC の代わりに MAP を見て直す。
#include <Arduino.h>
#include <M5Unified.h>

#include "app.h"
#include "keyboard.h"
#include "storage.h"
#include "ui.h"
#include "usb_cdc.h"

static UsbCdcLink   ecu;
static SdStorage    sd;
static App          app(ecu, sd);
static Tab5Keyboard keyboard;
static Ui           ui;
static UiStatus     status;

static std::string timestamp() {
  if (!M5.Rtc.isEnabled()) return "";
  const auto d = M5.Rtc.getDateTime();
  if (d.date.year < 2026) return "";   // 時計が合っていない
  char b[40];
  snprintf(b, sizeof(b), "%04d%02d%02d_%02d%02d%02d", d.date.year, d.date.month, d.date.date,
           d.time.hours, d.time.minutes, d.time.seconds);
  return b;
}

//==================== PC からの確認用コマンド（USB-C のシリアル。tools/tab5_remote.py）====================
static void sendScreenshot() {
  size_t len = 0;
  void* png = ui.canvas().createPng(&len, 0, 0, 1280, 720);
  if (!png) { Serial.println("ERR png"); return; }
  Serial.setTxTimeoutMs(2000);
  Serial.printf("PNG %u\n", (unsigned)len);
  for (size_t i = 0; i < len;) {
    const size_t n = Serial.write((const uint8_t*)png + i, std::min<size_t>(1024, len - i));
    if (!n) break;
    i += n;
  }
  Serial.flush();
  Serial.setTxTimeoutMs(0);
  free(png);
}

static bool parseKey(String s, Key& k) {
  if (s.startsWith("ctrl+")) { k.ctrl = true; s = s.substring(5); }
  if (s.startsWith("aa+")) { k.shift = true; s = s.substring(3); }
  static const struct { const char* n; Key::Code c; } NAMES[] = {
    { "up", Key::Up }, { "down", Key::Down }, { "left", Key::Left }, { "right", Key::Right }, { "enter", Key::Enter },
    { "esc", Key::Esc }, { "bs", Key::Backspace }, { "del", Key::Delete }, { "tab", Key::Tab },
  };
  for (const auto& n : NAMES) if (s == n.n) { k.code = n.c; return true; }
  if (s == "space") s = " ";
  if (s.length() != 1) return false;
  k.code = Key::Char;
  k.ch = s[0];
  return true;
}

static uint32_t loopMaxUs = 0, loopPushUs = 0;

// 電池を外して USB 給電だけで使っているときは、残量ではなく「なし」(-1) にする
static int batteryLevel() {
  return M5.Power.getBatteryVoltage() < 5000 ? -1 : M5.Power.getBatteryLevel();   // 2 セルなので 6V 以上あるはず
}

static void console() {
  static String line;
  while (Serial.available()) {
    const char c = Serial.read();
    if (c != '\n' && c != '\r') { if (line.length() < 64) line += c; continue; }
    int x, y, y2;
    Key k;
    if (line == "screenshot") {
      sendScreenshot();
    } else if (line == "verify") {
      Serial.printf("OK %d\n", ui.verifyScreen());
    } else if (line == "status") {
      const Telemetry* t = app.live();
      Serial.printf("conn=%d usb=%08X kbd=%d fw=%02X sd=%d proto=%d rows=%u/%u diff=%u busy=%d live=%d rpm=%d seq=%lu loopmax=%luus(push %luus) bat=%dmV heap=%u\n",
                    (int)app.conn, (unsigned)ecu.deviceId(), keyboard.present(), keyboard.firmware(), status.sd,
                    app.version.proto, (unsigned)app.rows.size(), (unsigned)app.device.size(),
                    (unsigned)app.diff.changed.size(), app.busy, app.liveApply(), t ? t->rpm : -1,
                    t ? (unsigned long)t->seq : 0UL, (unsigned long)loopMaxUs, (unsigned long)loopPushUs,
                    (int)M5.Power.getBatteryVoltage(), (unsigned)ESP.getFreeHeap());
      Serial.printf("msg=%s\n", app.message.c_str());
      loopMaxUs = 0;
    } else if (line.startsWith("key ") && parseKey(line.substring(4), k)) {
      app.key(k);
      ui.noteInput();
      Serial.println("OK");
    } else if (sscanf(line.c_str(), "tap %d %d", &x, &y) == 2) {
      ui.down(app, x, y);
      ui.up(app, x, y);
      Serial.println("OK");
    } else if (sscanf(line.c_str(), "drag %d %d %d", &x, &y, &y2) == 3) {
      ui.down(app, x, y);
      ui.move(app, x, y + (y2 > y ? 12 : -12));
      ui.move(app, x, y2);
      ui.up(app, x, y2);
      Serial.println("OK");
    } else if (line.length()) {
      Serial.println("ERR");
    }
    line = "";
  }
}

void setup() {
  Serial.begin(115200);
  Serial.setTxTimeoutMs(0);        // PC がつながっていなくても待たない
  auto cfg = M5.config();
  cfg.output_power = true;         // USB-A へ 5V を出す
  M5.begin(cfg);
  if (!ui.begin()) { M5.Display.drawString("PSRAM error", 20, 20); for (;;) delay(1000); }
  keyboard.begin();
  app.timestamp = timestamp;
  status.sd = sd.ready();
  status.keyboard = keyboard.present();
  status.battery = batteryLevel();
  if (!ecu.begin()) app.message = "USB ホストを開始できませんでした";
  ui.render(app, status);
}

void loop() {
  const uint32_t t0 = micros(), p0 = ui.pushUs;
  const uint32_t now = millis();
  M5.update();
  keyboard.poll(now);
  Key k;
  while (keyboard.next(k)) { app.key(k); ui.noteInput(); }
  ui.touch(app, M5.Touch.getDetail());
  console();
  app.tick(now);

  static uint32_t slowAt = 0;
  if ((int32_t)(now - slowAt) >= 0) {
    slowAt = now + 1000;
    static int n = 0;
    if (++n % 10 == 0) status.battery = batteryLevel();
    if (n % 5 == 0 && !app.recording()) status.sd = sd.ready();
    if (app.liveApply()) app.dirty |= D_BTN;   // 残り秒数
  }
  status.keyboard = keyboard.present();
  status.usbId = ecu.deviceId();
  status.unsupportedUsb = ecu.unsupported();
  ui.render(app, status);
  const uint32_t us = micros() - t0;
  if (us > loopMaxUs) { loopMaxUs = us; loopPushUs = ui.pushUs - p0; }
  delay(1);
}
