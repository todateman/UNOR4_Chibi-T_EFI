// PC 上で動くテスト。tab5/test/run.sh から実行する。
#include <cstdio>
#include <fstream>
#include <sstream>
#include "fake_ecu.h"

static int fails = 0, checks = 0;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("NG %s:%d  %s\n", __FILE__, __LINE__, #c); } } while (0)

static std::string repo;
static Rows readMap(const char* name) {
  std::ifstream f(repo + "/microSD/" + name);
  std::stringstream ss; ss << f.rdbuf();
  Rows r; std::string e;
  if (!parseCsv(ss.str(), r, e)) printf("%s: %s\n", name, e.c_str());
  return r;
}
static bool hasIssue(const Rows& r, const char* t) { for (auto& i : lint(r)) if (i.text.find(t) != std::string::npos) return true; return false; }

//==================== モデル（webgui/test/model.test.mjs と同じ期待値）====================
static void testModel() {
  const Rows m = readMap("RPM_2026SUZUKA.CSV");
  CHECK(m.size() == 15);
  CHECK(crc16(m) == 0x7418);                         // 実機の既知値
  CHECK(validate(m) == MapErr::None);
  CHECK(validate({}) == MapErr::NoRows);
  CHECK(validate({{{0, 40, 15, 680}}}) == MapErr::RpmRange);
  CHECK(validate({{{20001, 40, 15, 680}}}) == MapErr::RpmRange);
  CHECK(validate({{{400, 256, 15, 680}}}) == MapErr::InjRange);
  CHECK(validate({{{400, 40, 91, 680}}}) == MapErr::IgnRange);
  CHECK(validate({{{400, 40, 15, 721}}}) == MapErr::EndRange);
  CHECK(validate({{{400, 40, 15, 680}}, {{400, 40, 15, 680}}}) == MapErr::RpmOrder);
  Rows many; for (int i = 1; i <= 25; i++) many.push_back({{i * 10, 40, 15, 680}});
  CHECK(validate(many) == MapErr::TooManyRows);

  CHECK(rowForRpm(m, 399) == 0);
  CHECK(rowForRpm(m, 400) == 1);
  CHECK(rowForRpm(m, 5999) == 14);
  CHECK(rowForRpm(m, 6000) == -1);

  CHECK(angleDelta(680, 20) == -60);
  CHECK(angleDelta(20, 680) == 60);
  CHECK(angleDelta(400, 0) == -320);

  const Rows one{{{400, 250, 88, 700}}};
  CHECK(trimRatio(one, 1, F_INJ, 0.5)[0].inj() == 255);
  CHECK(trimDelta(one, 1, F_IGN, 10)[0].ign() == 90);
  CHECK(trimDelta(one, 1, F_END, 100)[0].end() == 720);

  const Rows tri{{{1000, 10, 0, 680}}, {{2000, 99, 99, 0}}, {{3000, 30, 40, 20}}};
  CHECK(interpolate(tri, 7, F_INJ)[1].inj() == 20);
  CHECK(interpolate(tri, 7, F_IGN)[1].ign() == 20);
  CHECK(interpolate(tri, 7, F_END)[1].end() == 710);   // 0CA 跨ぎは近い方の回り
  const Rows bump{{{1000, 40, 0, 680}}, {{2000, 80, 0, 680}}, {{3000, 40, 0, 680}}};
  CHECK(smooth(bump, 7, F_INJ)[1].inj() == 60);
  CHECK(smooth(bump, 7, F_INJ)[0].inj() == 40);

  CHECK(insertRow(m, {{2200, 50, 22, 680}}).size() == 16);
  CHECK(insertRow(m, {{2200, 50, 22, 680}})[5].rpm() == 2200);
  CHECK(insertRow(m, {{2000, 50, 22, 680}}).size() == 15);
  CHECK(removeRows(m, 3).size() == 13);
  CHECK(removeRows(one, 1).size() == 1);

  const InjectionWindow w = injectionWindow({{2000, 44, 21, 680}});
  CHECK(std::abs(w.duration - 52.8) < 1e-9 && std::abs(w.start - 627.2) < 1e-9);

  CHECK(hasIssue(Rows(m.begin(), m.begin() + 10), "レブリミット"));
  CHECK(!hasIssue(m, "レブリミット"));
  CHECK(hasIssue({{{3000, 40, 10, 680}}, {{6000, 100, 30, 400}}}, "360CAを跨ぎ"));
  CHECK(hasIssue({{{6000, 255, 30, 680}}}, "噴射が閉じません"));
  for (const char* n : { "RPM.CSV", "RPM_2026SUZUKA.CSV" }) {
    CHECK(!hasIssue(readMap(n), "噴射終了角"));
    CHECK(!hasIssue(readMap(n), "360CA"));
  }

  int v;
  CHECK(parseValue(F_INJ, "4.4", v) && v == 44);
  CHECK(parseValue(F_INJ, "8", v) && v == 80);
  CHECK(!parseValue(F_INJ, "44", v));                  // 44ms は範囲外。黙って丸めない
  CHECK(!parseValue(F_INJ, "4.44", v));
  CHECK(!parseValue(F_IGN, "2.5", v));
  CHECK(!parseValue(F_IGN, "", v) && !parseValue(F_INJ, ".", v));
  CHECK(formatValue(F_INJ, 44) == "4.4" && formatDelta(F_INJ, -3) == "-0.3");

  Rows r; std::string e;
  CHECK(parseCsv(formatCsv(m), r, e) && r == m);
  CHECK(parseCsv("\xEF\xBB\xBFRPM,INJ\r\n400, 0, 0, 0\r\n# x\r\n\r\n800,80,0,20\r\n", r, e) && r.size() == 2);
  CHECK(!parseCsv("400,0,0\n", r, e) && e.find("4列目") != std::string::npos);
  CHECK(!parseCsv("400,0,0,0,x\n", r, e));
  CHECK(!parseCsv("# only\n", r, e));
}

static void testProtocol() {
  Telemetry t;
  CHECK(parseTelemetry("T\t7\t1234\t3100\t36\t28\t680\t251\t90\t10\t1", t));
  CHECK(t.seq == 7 && t.rpm == 3100 && t.end == 680 && t.row == 10 && t.running() && !t.legacy);
  CHECK(telemetryCsvLine(t) == "7,1234,3100,3.6,28,25.1,90,10,1,0,680\n");
  CHECK(!parseTelemetry("T\t7\t1234", t));
  CHECK(parseTelemetry("0\t8.0\t0\t0.0\t0\t0.0\t0.0\t0.0\t12", t) && t.legacy && t.inj01 == 80 && t.end == -1);
  const EcuInfo i = parseInfo({ "INFO src=EEPROM rows=15 crc=0xA3 eeprom=VALID rpm=0 eng=OFF" });
  CHECK(i.valid && i.crc == 0xA3 && i.rows == 15 && i.eng == "OFF");
  CHECK(parseVersion("OK VER 1.4.0 proto=5").proto == 5);

  Dwell d;
  auto s = [](uint32_t q, uint32_t ms, int row) { Telemetry x; x.seq = q; x.ms = ms; x.row = row; return x; };
  d.add(s(1, 100, 3)); d.add(s(2, 200, 3)); CHECK(d.normalized(3) == 1.0f);
  d.add(s(9, 300, 4)); CHECK(d.normalized(4) == 0);      // 取りこぼし
  d.add(s(10, 2000, 4)); CHECK(d.normalized(4) == 0);    // 途切れ
}

//==================== アプリ全体（偽の ECU と）====================
struct Rig {
  FakeEcu ecu; FakeSd sd; App app; uint32_t now = 1000;
  Rig() : app(ecu, sd) { ecu.map = ecu.eeprom = readMap("RPM.CSV"); }
  void run(uint32_t ms) { for (uint32_t e = now + ms; now < e; now += 10) { if (now % 100 == 0) ecu.step(now); app.tick(now); } }
  void ch(char c, bool ctrl = false) { Key k; k.code = Key::Char; k.ch = c; k.ctrl = ctrl; app.key(k); }
  void k(Key::Code c, bool ctrl = false, bool shift = false) { Key x; x.code = c; x.ctrl = ctrl; x.shift = shift; app.key(x); }
  bool says(const char* s) { return app.message.find(s) != std::string::npos; }
};

static void testApp() {
  { // 接続 → 読み出し → 編集 → 差分送信 → 保存
    Rig r; r.run(1000);
    CHECK(r.app.ready() && r.app.device.size() == 22 && r.app.rows == r.app.device);
    CHECK(r.ecu.log[0] == "MAP ABORT" && r.app.live());
    for (int i = 0; i < 4; i++) r.k(Key::Down);
    CHECK(r.app.curRow == 4 && r.app.curField == F_INJ);
    r.ch('+'); r.ch('+');
    CHECK(r.app.rows[4].inj() == 46 && r.ecu.count("MAP SET") == 0);   // 送るまで ECU は変わらない
    r.k(Key::Enter, true); r.run(1000);
    CHECK(r.ecu.count("MAP SET") == 1 && r.ecu.map[4].inj() == 46 && r.app.diff.clean());
    r.ch('s', true); CHECK(r.app.modal == Modal::Confirm);
    CHECK(r.ecu.count("MAP SAVE") == 0);
    r.ecu.engineRunningReplies = 2;                                    // ノイズでの拒否は再試行する
    r.k(Key::Enter); r.run(3000);
    CHECK(r.ecu.count("MAP SAVE") == 3 && r.ecu.eeprom[4].inj() == 46 && r.says("保存しました"));
    r.ch('z', true); r.ch('z', true); CHECK(r.app.rows[4].inj() == 44);
    r.ch('y', true); CHECK(r.app.rows[4].inj() == 45);
  }
  { // 直接入力・範囲外・取り消し
    Rig r; r.run(1000);
    r.k(Key::Down); r.ch('7'); r.ch('.'); r.ch('5'); r.k(Key::Enter);
    CHECK(r.app.rows[1].inj() == 75 && r.app.curRow == 2);
    r.ch('9'); r.ch('9'); r.k(Key::Enter);
    CHECK(r.app.rows[2].inj() == 80 && r.app.messageLevel == Level::Error);
    r.ch('5'); r.k(Key::Esc); CHECK(r.app.rows[2].inj() == 80);
    // Aa+↓ で範囲選択して 1 列だけ変える
    r.k(Key::Down, false, true); r.k(Key::Down, false, true);
    CHECK(__builtin_popcount(r.app.sel) == 3);
    r.k(Key::Right); r.ch('+');
    CHECK(r.app.rows[2].ign() == 1 && r.app.rows[4].ign() == 22 && r.app.rows[5].ign() == 22);
  }
  { // 行の追加 → 全転送
    Rig r; r.run(1000);
    r.ch('n'); for (char c : std::string("2100")) r.ch(c); r.k(Key::Enter);
    CHECK(r.app.modal == Modal::None && r.app.rows.size() == 23 && r.app.rows[5].rpm() == 2100);
    CHECK(r.app.rows[5].inj() == r.app.rows[6].inj() && r.app.rows[5].ign() == 22);
    r.k(Key::Enter, true); CHECK(r.says("T で全行"));
    r.ch('t'); r.k(Key::Enter); r.run(3000);
    CHECK(r.ecu.map.size() == 23 && r.app.diff.clean() && r.says("転送しました"));
    r.k(Key::Delete); r.ch('t'); r.k(Key::Esc); r.run(500);
    CHECK(r.ecu.map.size() == 23);                                     // 確認で取り消せば送らない
  }
  { // 稼働中のガード
    Rig r; r.ecu.eng = true; r.ecu.rpm = 3100; r.run(1000);
    CHECK(r.app.running() && r.app.activeRow() == 10);
    r.ch('s', true); CHECK(r.app.modal == Modal::None && r.says("停止中"));
    r.ch('n'); CHECK(r.app.modal == Modal::None);
    r.k(Key::Delete); CHECK(r.app.rows.size() == 22);
    r.k(Key::Left); r.ch('5'); CHECK(!r.app.editing);
    r.ecu.rpm = 6100; r.run(300);
    CHECK(r.app.activeRow() == -1 && r.app.live()->outOfRange());
  }
  { // ベンチのノイズ（ENG_ON でないのに 15rpm）では編集を止めない。保存を断るかどうかは ECU が決める
    Rig r; r.ecu.rpm = 15; r.run(1000);
    CHECK(!r.app.running() && r.app.enabled(Act::Save) && r.app.enabled(Act::InsertRow));
    r.ch('s', true); r.k(Key::Enter); r.run(4000);
    CHECK(r.ecu.count("MAP SAVE") == 5 && r.says("断りました") && !r.app.busy);
  }
  { // ライブ適用
    Rig r; r.ecu.eng = true; r.ecu.rpm = 3100; r.run(1000);
    r.k(Key::Down); r.ch('+'); r.ch('l'); CHECK(!r.app.liveApply());   // 未送信の編集が残っていたら有効にしない
    r.ch('v'); r.ch('l'); CHECK(r.app.liveApply());
    for (int i = 0; i < 5; i++) { r.ch('+'); r.run(10); }              // 連打しても取りこぼさない
    r.run(500);
    CHECK(r.ecu.map[1].inj() == 85 && r.app.diff.clean() && r.app.info.crc == crc16(r.ecu.map));
    const int n = r.ecu.count("MAP SET");
    r.ch(']'); r.ch(']'); r.run(500);                                  // 先の +10 を送信中に次が来る
    r.ch('2'); r.ch('0'); r.k(Key::Enter); r.run(500);
    CHECK(r.ecu.map[1].inj() < 200 && r.says("大きすぎる"));
    CHECK(r.ecu.count("MAP SET") >= n);
    r.run(61000); CHECK(!r.app.liveApply());
  }
  { // ライブ適用中に ECU の内容が食い違ったら止める
    Rig r; r.run(1000); r.ch('l'); r.ecu.corrupt = true; r.ch('+'); r.run(500);
    CHECK(!r.app.liveApply() && r.app.messageLevel == Level::Error);
  }
  { // 差分送信が途中で失敗 → 残りは差分として残る
    Rig r; r.run(1000); r.ch('a', true); r.k(Key::Right); r.ch('+');
    r.ecu.failSetAfter = 3; r.k(Key::Enter, true); r.run(1500);
    CHECK(r.app.messageLevel == Level::Error && !r.app.busy && (int)r.app.diff.changed.size() == 19);
  }
  { // 応答なし → 遅れた応答を次のコマンドに対応付けない
    Rig r; r.run(1000); r.ecu.mute = true; r.ch('r'); r.run(3500);
    CHECK(!r.app.busy && r.app.messageLevel == Level::Error);
    r.ecu.mute = false; r.ecu.out += "OK SET\r\n"; r.run(8000);
    CHECK(r.app.ready() && r.app.live());
  }
  { // 切断 → 再接続。編集は残り、実機の MAP だけ読み直す
    Rig r; r.run(1000); r.ch('+');
    r.ecu.id = 0; r.run(100); CHECK(r.app.conn == Conn::NoUsb && !r.app.live());
    r.ecu.map[2].v[F_INJ] = 70; r.ecu.telem = false; r.ecu.id = 2; r.run(1000);
    CHECK(r.app.ready() && r.app.rows[0].inj() == 1 && r.app.device[2].inj() == 70);
  }
  { // 転送の途中で切断しても固まらない
    Rig r; r.run(1000); r.ch('t'); r.k(Key::Enter); r.run(50); r.ecu.id = 0; r.run(50);
    CHECK(!r.app.busy && r.app.client().idle());
    r.ecu.id = 3; r.run(2000); CHECK(r.app.ready());
  }
  { // 送信路が詰まったとき
    Rig r; r.ecu.stuck = true; r.run(8000); CHECK(r.app.conn == Conn::NoAnswer || r.app.conn == Conn::Handshake);
    r.ecu.stuck = false; r.run(8000); CHECK(r.app.ready());
  }
  { // 古いファームへは書き込まない。proto 4 へは TELEM ON しない
    Rig r; r.ecu.proto = 1; r.run(1000); CHECK(r.app.conn == Conn::OldFirmware && !r.app.enabled(Act::Upload));
    Rig s; s.ecu.proto = 4; s.run(1000); CHECK(s.app.ready() && s.ecu.count("TELEM ON") == 0);
  }
  { // SD: 開く・上書き確認・記録
    Rig r; r.run(1000);
    r.sd.f["A.CSV"] = formatCsv(readMap("RPM_2026SUZUKA.CSV"));
    r.sd.f["B.CSV"] = "400,0,0\n";
    r.ch('f'); r.k(Key::Enter);
    CHECK(r.app.rows.size() == 15 && r.app.device.size() == 22);
    r.ch('f'); r.k(Key::Down); r.k(Key::Enter); CHECK(r.app.rows.size() == 15 && r.says("4列目"));
    r.ch('w'); r.k(Key::Enter); CHECK(r.sd.f.count("RPM_EDIT.CSV"));
    r.ch('+'); r.ch('w'); CHECK(r.app.modal == Modal::Prompt && r.app.message.empty());   // 前のエラーを入力の誤りに見せない
    r.k(Key::Enter); CHECK(r.app.modal == Modal::Confirm);
    const std::string before = r.sd.f["RPM_EDIT.CSV"];
    r.k(Key::Esc); CHECK(r.sd.f["RPM_EDIT.CSV"] == before);
    r.ch('g'); r.run(2500); r.ch('g');
    CHECK(r.sd.f.count("telemetry_001.csv"));
    const std::string& log = r.sd.f["telemetry_001.csv"];
    CHECK(std::count(log.begin(), log.end(), '\n') >= 25);
    r.ch('g'); r.sd.full = true; r.run(1500); CHECK(!r.app.recording());
    r.sd.present = false; r.ch('f'); CHECK(r.app.modal == Modal::None && r.says("SD カード"));
  }
  { // ドラッグは 1 回の編集として履歴に入る
    Rig r; r.run(1000); r.app.dragBegin(4, F_IGN); r.app.dragTo(25); r.app.dragTo(28); r.app.dragEnd();
    CHECK(r.app.rows[4].ign() == 28); r.ch('z', true); CHECK(r.app.rows[4].ign() == 21 && !r.app.canUndo());
  }
}

int main(int argc, char** argv) {
  repo = argc > 1 ? argv[1] : "../..";
  testModel(); testProtocol(); testApp();
  printf("%d 件中 %d 件失敗\n", checks, fails);
  return fails ? 1 : 0;
}
