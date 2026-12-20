// MAP チューナの状態と操作。画面（ui.cpp）と入力（main.cpp）からここだけを呼ぶ。
//
// 実機に依存しない（通信路と SD は interface 越し）。安全ガードはすべてここに置く:
//   - EEPROM 保存はエンジン停止中だけ
//   - 稼働中は RPM 列・行構成を変えられない（MAP SET は該当 RPM が無いと行を挿入するため）
//   - ライブ適用は明示的に有効にしたときだけ動き、60 秒無操作で解除。1 回の変化量に上限がある
//   - 送信前に ECU と同じ規則で検証し、送信後は CRC で突き合わせる
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "map_model.h"
#include "protocol.h"

struct Key {
  enum Code : uint8_t { None, Char, Up, Down, Left, Right, Enter, Esc, Backspace, Delete, Tab };
  Code code = None;
  char ch = 0;              // Char のとき。Ctrl 併用時は小文字
  bool ctrl = false, shift = false, repeat = false;
};

enum class Act : uint8_t {
  Menu, Read, Push, Upload, Save, Load, Default,
  Undo, Redo, Revert, Live, Plus, Minus, Plus10, Minus10, RatioUp, RatioDown,
  Interp, Smooth, SelectAll, SelectNone, InsertRow, DeleteRows,
  OpenCsv, SaveCsv, Record, DwellReset, ToggleHeat, Issues, None
};
struct ActInfo { Act act; const char* label; const char* keyLabel; char key; bool ctrl; };
extern const ActInfo ACTIONS[];
extern const int ACTION_COUNT;

// SD カード
class Storage {
public:
  virtual ~Storage() = default;
  virtual bool ready() = 0;
  virtual std::vector<std::string> listCsv() = 0;
  virtual bool read(const std::string& name, std::string& out) = 0;
  virtual bool write(const std::string& name, const std::string& data) = 0;
  virtual bool append(const std::string& name, const std::string& data) = 0;
  virtual bool exists(const std::string& name) = 0;
};

enum class Conn : uint8_t { NoUsb, Handshake, Ready, NoAnswer, OldFirmware };
enum class Level : uint8_t { Info, Ok, Warn, Error };
enum class Modal : uint8_t { None, Confirm, Menu, Issues, Files, Prompt };

// 描き直しが必要な領域
enum : uint32_t {
  D_TOP = 1, D_LIVE = 2, D_CHART = 4, D_TABLE = 8, D_MSG = 16, D_BTN = 32, D_MODAL = 64, D_ALL = 127,
};

class App {
public:
  App(EcuLink& link, Storage& sd);

  void tick(uint32_t now);             // 毎ループ呼ぶ
  void key(const Key& k);
  void act(Act a);

  //--- タッチ ---
  void tapCell(int row, Field f);
  void dragBegin(int row, Field f);    // グラフの点を上下に動かす
  void dragTo(int value);
  void dragEnd();
  void modalOk();
  void modalCancel();
  void fileTap(int index);
  bool dragging() const { return dragRow_ >= 0; }

  //--- 画面が読む状態 ---
  Rows device, rows;
  Diff diff;
  std::vector<Issue> issues;
  MapErr error = MapErr::NoRows;
  EcuInfo info;
  EcuVersion version;
  Conn conn = Conn::NoUsb;
  int curRow = 0;
  Field curField = F_INJ;
  uint32_t sel = 0;
  Dwell dwell;
  bool showHeat = true;
  bool busy = false;

  Modal modal = Modal::None;
  std::string modalTitle;
  std::vector<std::string> modalLines;
  std::vector<std::string> files;
  int listIndex = 0;                   // Files / Issues の選択・先頭位置

  bool editing = false;                // セルに直接入力中
  std::string input;                   // セル入力と Prompt の入力文字列

  std::string message;
  Level messageLevel = Level::Info;

  const Telemetry* live() const { return liveFresh_ ? &live_ : nullptr; }
  int  activeRow() const;              // ECU が今採用している行（不明・MAP 外は -1）
  bool running() const;
  bool ready() const { return conn == Conn::Ready; }
  bool enabled(Act a) const;
  bool liveApply() const { return liveOn_; }
  int  liveSecondsLeft() const;
  bool recording() const { return recording_; }
  uint32_t recordCount() const { return recCount_; }
  bool canUndo() const { return history_.canUndo(); }
  bool canRedo() const { return history_.canRedo(); }
  bool selected(int i) const { return (sel >> i) & 1u; }
  EcuClient& client() { return client_; }

  std::function<std::string()> timestamp;   // "20261220_203800"。時計が無効なら空文字

  uint32_t dirty = D_ALL;

private:
  void say(Level l, const std::string& text);
  void refresh(uint32_t extra = 0);    // rows / device が変わったあとに派生状態を作り直す
  uint32_t target() const;             // 編集の対象（選択が無ければカーソル行）
  void edit(const Rows& next);         // 履歴に積んで反映し、ライブ適用を起こす
  void moveCursor(int dRow, int dCol, bool extend);
  void clampCursor();
  bool structureLocked();              // 稼働中なら理由を表示して true

  bool canStart();
  void handshake();
  void readDevice(bool syncEdit, std::function<void()> then = nullptr);
  void verifyCrc(uint16_t expect, bool quiet, std::function<void(bool)> then);
  void push();
  void upload();
  void save(int attempt);
  void simple(const char* line, const char* label);
  void liveKick();
  void liveStep();
  void liveStop(Level l, const std::string& why);

  void confirm(const std::string& title, std::vector<std::string> lines, std::function<void()> yes);
  void prompt(const std::string& title, const std::string& initial, std::vector<std::string> lines,
              std::function<bool(const std::string&)> ok);
  void closeModal();
  bool commitInput();
  void openFiles();
  void loadFile(const std::string& name);
  void saveFile(const std::string& name);
  void toggleRecord();
  void flushRecord(bool force);
  void onTelemetry(const Telemetry& t);

  EcuLink&  link_;
  Storage&  sd_;
  EcuClient client_;
  History   history_;
  uint32_t  now_ = 0;

  uint32_t session_ = 0;
  uint32_t retryAt_ = 0;
  uint32_t lastRxMs_ = 0;

  Telemetry live_;
  bool      liveFresh_ = false;
  uint32_t  heatAt_ = 0;

  bool      liveOn_ = false, liveBusy_ = false, livePending_ = false;
  uint32_t  liveUntil_ = 0;

  struct Later { uint32_t at; std::function<void()> fn; };
  std::vector<Later> later_;

  std::function<void()> onYes_;
  std::function<bool(const std::string&)> onInput_;

  int  dragRow_ = -1;
  Field dragField_ = F_INJ;
  Rows dragBefore_;
  int  anchor_ = -1;                   // Aa+↑↓ の範囲選択の起点

  bool recording_ = false;
  std::string recName_, recBuf_;
  uint32_t recCount_ = 0, recFlushAt_ = 0;
};
