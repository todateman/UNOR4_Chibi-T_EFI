// MAP テーブルの検証・CRC・差分・編集操作。
//
// Arduino にも画面にも依存しない純粋な関数だけを置く（tab5/test/run.sh で PC 上でテストする）。
// 規則は次と一致させること:
//   - 検証と CRC ........ src/map_store.cpp の validateTable() / mapCrc16()
//   - 編集とリンター .... webgui/js/model/maptable.js
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

constexpr int MAP_MAX_ENTRIES    = 24;
constexpr int MAP_RPM_MAX        = 20000;
constexpr int MAP_INJ_MAX        = 255;
constexpr int MAP_IGN_CA_MAX     = 90;
constexpr int MAP_INJ_END_CA_MAX = 720;
constexpr int TACHO_RPM_MAX      = 6000;   // src/main.cpp のレブリミット
constexpr int CYCLE_CA           = 720;    // 噴射終了角はこの周期で巡る
constexpr int END_JUMP_WARN_CA   = 90;

enum Field : uint8_t { F_RPM = 0, F_INJ, F_IGN, F_END, FIELD_COUNT };

// 噴射時間は ECU と同じ x0.1ms の整数のまま持つ（表示のときだけ小数にする）
struct Row {
  int v[FIELD_COUNT];
  int rpm() const { return v[F_RPM]; }
  int inj() const { return v[F_INJ]; }
  int ign() const { return v[F_IGN]; }
  int end() const { return v[F_END]; }
  bool operator==(const Row& o) const {
    return v[0] == o.v[0] && v[1] == o.v[1] && v[2] == o.v[2] && v[3] == o.v[3];
  }
};
using Rows = std::vector<Row>;

struct FieldMeta {
  const char* header;     // 表の見出し
  const char* name;       // 文中で使う名前
  const char* unit;
  int min, max;
  int digits;             // 表示の小数桁（1 なら内部値は 10 倍の整数）
  int cyclic;             // 周回する角度なら周期、しないなら 0
  int liveMaxStep;        // ライブ適用 1 回で許す変化量（内部値）
  int yTicks;             // グラフの縦目盛の数
};
const FieldMeta& fieldMeta(Field f);

enum class MapErr : uint8_t {
  None, NoRows, TooManyRows, RpmRange, InjRange, IgnRange, EndRange, RpmOrder
};
const char* mapErrText(MapErr e);

MapErr   validate(const Rows& rows);
bool     cellInvalid(const Rows& rows, int row, Field f);
uint16_t crc16(const Rows& rows);
int      rowForRpm(const Rows& rows, int rpm);   // 範囲外は -1（噴射・点火が止まる）

int angleDelta(int a, int b);                    // b から a への差を ±360 に畳む
int fieldDelta(Field f, int a, int b);

std::string formatValue(Field f, int v);         // 表示用（噴射は "4.4"）
std::string formatDelta(Field f, int d);         // 符号付き
// 表示単位の文字列を内部値にする。書式か範囲が不正なら false（黙って丸めない）
bool parseValue(Field f, const std::string& text, int& out);

struct InjectionWindow { double start, duration; };
InjectionWindow injectionWindow(const Row& r);

//--- 差分 ---
struct Diff {
  bool breakpointsMatch = false;   // true なら MAP SET の差分転送ができる
  std::vector<int> changed;        // 値が違う行（breakpointsMatch のときだけ）
  bool clean() const { return breakpointsMatch && changed.empty(); }
};
Diff diffRows(const Rows& device, const Rows& edit);

struct StepViolation { int row = -1; Field field = F_INJ; int delta = 0; };
StepViolation liveStepViolation(const Rows& device, const Rows& edit, const std::vector<int>& changed);

//--- 編集（mask は行番号のビット集合。bit i = i 行目）---
int  clampField(Field f, double v);
Rows trimRatio(const Rows& rows, uint32_t mask, Field f, double ratio);
Rows trimDelta(const Rows& rows, uint32_t mask, Field f, int delta);
Rows interpolate(const Rows& rows, uint32_t mask, Field f);
Rows smooth(const Rows& rows, uint32_t mask, Field f);
Rows insertRow(const Rows& rows, const Row& r);   // 満杯か重複なら変えない
Rows removeRows(const Rows& rows, uint32_t mask); // 0 行にはしない

//--- リンター ---
struct Issue { bool error; int row; std::string text; };
std::vector<Issue> lint(const Rows& rows);

//--- CSV（microSD/RPM_*.CSV と同じ書式。4 列必須）---
extern const char* const CSV_HEADER;
bool        parseCsv(const std::string& text, Rows& rows, std::string& error);
std::string formatCsv(const Rows& rows);

//--- Undo / Redo ---
class History {
public:
  void commit(const Rows& before);
  bool undo(Rows& current);
  bool redo(Rows& current);
  void dropLast() { if (!undo_.empty()) undo_.pop_back(); }
  void clear() { undo_.clear(); redo_.clear(); }
  bool canUndo() const { return !undo_.empty(); }
  bool canRedo() const { return !redo_.empty(); }
private:
  static constexpr size_t LIMIT = 100;
  std::vector<Rows> undo_, redo_;
};
