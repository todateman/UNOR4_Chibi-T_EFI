// ECU の MAP コンソール（src/map_console.cpp）と話す行プロトコル。
//
// 契約: 空でない 1 行を送るごとに "OK ..." / "ERR ..." が 1 行だけ返る。応答の前に本文行が付くことがある。
// テレメトリ（タブを含む行）は応答と同じ流れに混ざって届く。
// 規則は webgui/js/protocol/lines.js と tools/map_protocol.py と一致させること。
#pragma once

#include <deque>
#include <functional>
#include <string>
#include <vector>

#include "map_model.h"

constexpr int TELEMETRY_MIN_PROTO = 5;   // T 行の列順が変わった版。これ未満へ TELEM ON しない
constexpr int MAP4_MIN_PROTO      = 3;   // MAP が 4 列になった版。これ未満へは書き込まない

// ベンチではクランク角センサの入力がノイズを拾い、止まっていても 15 rpm などが出る。
// ECU は ENG_ON でない限り噴射も点火もせず、クランキング中は ENG_ON になるので、低い回転数だけでは
// 「稼働中」とみなさない。EEPROM 保存の可否は、最後は ECU 側のガード（rpm != 0 で拒否）が決める。
constexpr int RUNNING_RPM_MIN = 100;

struct Telemetry {
  uint32_t seq = 0, ms = 0;
  int rpm = 0, inj01 = 0, ign = 0, end = -1, spd01 = 0, ne = 0;   // end = -1 は「持っていない」
  int row = 255;                                                 // 255 = MAP 未使用
  int flags = 0;
  bool legacy = false;                                           // 旧 2Hz 書式
  bool engOn() const      { return flags & 0x01; }
  bool cranking() const   { return flags & 0x04; }
  bool outOfRange() const { return flags & 0x08; }
  bool running() const    { return engOn() || rpm >= RUNNING_RPM_MIN; }
};
bool parseTelemetry(const std::string& line, Telemetry& out);

enum class LineKind { Telemetry, AckOk, AckErr, Body };
LineKind classifyLine(const std::string& line);

struct EcuInfo {
  bool valid = false;
  std::string src = "-", eeprom = "-", eng;
  int rows = 0, rpm = 0;
  uint16_t crc = 0;
};
EcuInfo parseInfo(const std::vector<std::string>& body);
Rows    parseDump(const std::vector<std::string>& body);

struct EcuVersion { std::string fw = "unknown"; int proto = 1; };
EcuVersion parseVersion(const std::string& ack);

// 行ごとの滞在時間。取りこぼし・途切れ・MAP 未使用の区間は足さない。
class Dwell {
public:
  void  add(const Telemetry& t);
  void  reset() { *this = Dwell(); }
  float normalized(int row) const;   // 0..1（偏りが極端なので対数で潰す）
private:
  double ms_[MAP_MAX_ENTRIES] = {};
  Telemetry prev_;
  bool hasPrev_ = false;
};

extern const char* const TELEMETRY_CSV_HEADER;
std::string telemetryCsvLine(const Telemetry& t);   // Web GUI の記録・再生と同じ列

// 通信路。実機では USB ホスト、テストでは偽物を入れる
class EcuLink {
public:
  virtual ~EcuLink() = default;
  virtual uint32_t session() const = 0;                     // 0 = 未接続。つながるたびに違う値になる
  virtual size_t   read(char* buf, size_t len) = 0;
  virtual bool     write(const char* buf, size_t len) = 0;  // 今は送れないなら false（後で再試行する）
};

struct Reply {
  bool ok = false;
  bool lost = false;                // 応答なし・切断
  std::string ack;                  // "OK ..." / "ERR ..." または理由
  std::vector<std::string> body;
};

// 同時に 1 コマンドだけ走らせ、届いた順で応答を対応付ける。すべて poll() の中で動き、待たない。
class EcuClient {
public:
  using Done = std::function<void(const Reply&)>;
  explicit EcuClient(EcuLink& link) : link_(link) {}

  std::function<void(const Telemetry&)>   onTelemetry;
  std::function<void(const std::string&)> onNotice;   // コマンドを待っていないときに届いた行

  void send(const std::string& line, Done done);
  // 順に送り、ERR か応答なしで止まる。sent は成功した行数
  using SeqDone = std::function<void(bool ok, size_t sent, const Reply& last)>;
  void sendAll(std::vector<std::string> lines, SeqDone done);

  void poll(uint32_t now);
  void reset(const char* reason);   // 待っているコマンドをすべて失敗にする
  bool idle() const { return !active_ && queue_.empty(); }

private:
  struct Cmd { std::string line; Done done; };
  void dispatch(const std::string& line);
  void finish(Reply r);

  EcuLink& link_;
  std::deque<Cmd> queue_;
  Cmd      cur_;
  bool     active_ = false, written_ = false, skipLine_ = false;
  uint32_t startMs_ = 0, now_ = 0, quietUntil_ = 0;
  bool     quiet_ = false;
  std::vector<std::string> body_;
  std::string rx_;
};
uint32_t commandTimeout(const std::string& line);
