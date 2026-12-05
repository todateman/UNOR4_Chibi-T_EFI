// bench/motordriver_bench/main.cpp
//
// Chibi-T MotorDriver 基板のベンチ試験用スケッチ(ECU 本体のファームウェアとは別のプログラム)
// 対象: Arduino UNO R4 Minima / RMC-RA4M1 + Chibi-T EFI RMC-RA4M1 Shield(Rev 2.03〜)
//
// ビルド・書き込み: PlatformIO の環境 motordriver_bench を選ぶ
//   pio run -e motordriver_bench -t upload
//   pio device monitor -e motordriver_bench
// 書き込んだあとは、ECU として使う前に uno_r4_minima 環境で本体のファームウェアを書き戻すこと。
//
// シリアルモニタ(115200bps、改行コードは「LF」か「CRLF」)からコマンドを送ると、
// INJ / IGN / STR に決まった長さのパルスを出し、V_MON(DC-DC 出力の 12V)を表示する。
//
// 接続(シールド → MotorDriver)
//   J4-2(INJ, A0) → J3-1 INJ_TRG
//   J1-2(IGN, A1) → J3-2 IGN_TRG
//   J5-2(STR, A2) → J3-3 STR_TRG
//   J21-2(A4)     → J3-4 V_MON   ※Rev 2.03/2.04 は J21 のピンヘッダを実装すること(シルクの「A5」は A4)
//   GND           → J3-5 GND
//
// シールドの出力は P-ch ハイサイドなので、マイコンのピンが LOW のとき出力 ON(MotorDriver の入力が 5V)。
// IGN は IGN_TRG が HIGH の間コイルに通電し、LOW に戻したところで点火する。
// D4(Rev 2.05 以前は 74HC14 の出力とつながっている)には触らない。

#include <Arduino.h>
#include <ctype.h>
#include <stdio.h>

// ===== 設定 =====
// 203: Rev 2.03 / 2.04(J21 は ADC に直結)
// 205: Rev 2.05 以降(R47 プルアップあり)
#define SHIELD_REV 203

const uint8_t PIN_INJ  = A0;
const uint8_t PIN_IGN  = A1;
const uint8_t PIN_STR  = A2;
const uint8_t PIN_RST  = A3;  // リセットランプ(常に OFF にしておく)
const uint8_t PIN_VMON = A4;

// 安全のための上限
const uint32_t INJ_MAX_MS    = 20;    // INJ パルス幅
const uint32_t IGN_MAX_MS    = 8;     // IGN ドウェル
const uint32_t STR_MAX_MS    = 3000;  // STR の ON 時間
const uint32_t TRAIN_MAX_HZ  = 50;    // 繰り返し周波数
const uint32_t TRAIN_MAX_CNT = 1000;  // 繰り返し回数
const uint32_t TRAIN_MAX_DUTY_PERCENT = 80;
const uint32_t STR_COUNTDOWN_MS = 2000;

const float ADC_REF  = 5.0f;
const float ADC_FULL = 16383.0f;  // 14bit

// ===== 出力 =====
// pinMode(pin, OUTPUT) は PFS レジスタをまるごと書き換え、出力データを 0(LOW)にする。
// シールドの出力は LOW で ON なので、HIGH を指定したうえで出力に切り替える。
static void initOutputOff(uint8_t pin) {
  R_IOPORT_PinCfg(NULL, g_pin_cfg[pin].pin,
                  (uint32_t)IOPORT_CFG_PORT_DIRECTION_OUTPUT | (uint32_t)IOPORT_CFG_PORT_OUTPUT_HIGH);
}

static inline void outOn(uint8_t pin)  { digitalWrite(pin, LOW); }
static inline void outOff(uint8_t pin) { digitalWrite(pin, HIGH); }

static void allOff() {
  outOff(PIN_INJ);
  outOff(PIN_IGN);
  outOff(PIN_STR);
  outOff(PIN_RST);
}

static void waitUs(uint32_t us) {
  uint32_t t0 = micros();
  while ((uint32_t)(micros() - t0) < us) {
  }
}

// コマンド行の残り(CR/LF)を捨てる
static void drainInput() {
  delay(20);
  while (Serial.available()) Serial.read();
}

// 実行中に何か受信したら中止
static bool abortRequested() {
  if (!Serial.available()) return false;
  while (Serial.available()) Serial.read();
  return true;
}

// ===== V_MON =====
static float readVadc() {
  uint32_t sum = 0;
  for (int i = 0; i < 8; i++) sum += analogRead(PIN_VMON);
  return (sum / 8.0f) * ADC_REF / ADC_FULL;
}

static float toV12(float vadc) {
#if SHIELD_REV >= 205
  return 4.63f * vadc - 1.65f;  // 33k/10k 分圧 + R47 プルアップ
#else
  return vadc * 43.0f / 10.0f;  // 33k/10k 分圧のみ
#endif
}

static void printVmon() {
  float vadc = readVadc();
  Serial.print(F("V_MON: ADC "));
  Serial.print(vadc, 3);
  Serial.print(F(" V -> 12V系 "));
  Serial.print(toV12(vadc), 2);
  Serial.println(F(" V"));
}

// ===== パルス列 =====
// widthUs の ON パルスを hz で count 回出す。何か受信したら中止。
static void pulseTrain(uint8_t pin, const __FlashStringHelper *name,
                       uint32_t widthUs, uint32_t hz, uint32_t count) {
  uint32_t periodUs = 1000000UL / hz;
  if (count > 1 && widthUs * 100UL > periodUs * TRAIN_MAX_DUTY_PERCENT) {
    Serial.print(F("NG: デューティが "));
    Serial.print(TRAIN_MAX_DUTY_PERCENT);
    Serial.println(F("% を超える"));
    return;
  }

  Serial.print(name);
  Serial.print(F(": "));
  Serial.print(widthUs / 1000.0f, 2);
  Serial.print(F(" ms x "));
  Serial.print(count);
  if (count > 1) {
    Serial.print(F(" 回 @ "));
    Serial.print(hz);
    Serial.print(F(" Hz(何か送ると中止)"));
  } else {
    Serial.print(F(" 回"));
  }
  Serial.println();

  drainInput();
  uint32_t done = 0;
  uint32_t t0 = micros();
  for (uint32_t n = 0; n < count; n++) {
    uint32_t start = t0 + n * periodUs;
    bool aborted = false;
    while ((int32_t)(micros() - start) < 0) {
      if (abortRequested()) {
        aborted = true;
        break;
      }
    }
    if (aborted) break;
    outOn(pin);
    waitUs(widthUs);
    outOff(pin);
    done++;
  }
  allOff();
  Serial.print(F("完了: "));
  Serial.print(done);
  Serial.print(F(" / "));
  Serial.println(count);
}

// ===== STR =====
static void strRun(uint32_t ms) {
  Serial.print(F("STR: "));
  Serial.print(ms);
  Serial.print(F(" ms ON。"));
  Serial.print(STR_COUNTDOWN_MS / 1000);
  Serial.println(F(" 秒後に開始(何か送ると中止)"));

  drainInput();
  uint32_t t0 = millis();
  while (millis() - t0 < STR_COUNTDOWN_MS) {
    if (abortRequested()) {
      Serial.println(F("中止"));
      return;
    }
  }

  float vmin = 99.0f;
  bool aborted = false;
  t0 = millis();
  outOn(PIN_STR);
  while (millis() - t0 < ms) {
    if (abortRequested()) {
      aborted = true;
      break;
    }
    float v = toV12(readVadc());
    if (v < vmin) vmin = v;
  }
  outOff(PIN_STR);
  uint32_t elapsed = millis() - t0;

  Serial.print(aborted ? F("中止: ") : F("完了: "));
  Serial.print(elapsed);
  Serial.print(F(" ms ON。ON 中の V_MON 最小 "));
  Serial.print(vmin, 2);
  Serial.println(F(" V"));
}

// ===== コマンド =====
static void printHelp() {
  Serial.println(F("---- MotorDriver ベンチ試験 ----"));
  Serial.println(F("i [ms] [Hz] [回数]  INJ パルス(既定 5ms x1、最大 20ms)"));
  Serial.println(F("g [ms] [Hz] [回数]  IGN ドウェル→点火(既定 3ms x1、最大 8ms)"));
  Serial.println(F("s [ms]              STR を ON(既定 500ms、最大 3000ms、2秒前に予告)"));
  Serial.println(F("v                   V_MON を 1 回表示"));
  Serial.println(F("m                   V_MON の連続表示 ON/OFF(0.5秒ごと)"));
  Serial.println(F("x                   全出力 OFF"));
  Serial.println(F("?                   このヘルプ"));
  Serial.println(F("例: i 5 20 100 → INJ 5ms を 20Hz で 100 回"));
  Serial.println(F("    g 3 10 20  → IGN 3ms ドウェルを 10Hz で 20 回"));
  Serial.println(F("実行中は何か送信すると中止します"));
}

static bool monitorOn = false;

static void handleTrain(uint8_t pin, const __FlashStringHelper *name, int n,
                        long a, long b, long c, uint32_t defMs, uint32_t maxMs) {
  uint32_t ms = (n >= 1) ? (uint32_t)a : defMs;
  uint32_t hz = (n >= 2) ? (uint32_t)b : 1;
  uint32_t cnt = (n >= 3) ? (uint32_t)c : 1;
  if (n >= 1 && (a <= 0 || (uint32_t)a > maxMs)) {
    Serial.print(F("NG: ms は 1〜"));
    Serial.println(maxMs);
    return;
  }
  if (n >= 2 && (b <= 0 || (uint32_t)b > TRAIN_MAX_HZ)) {
    Serial.print(F("NG: Hz は 1〜"));
    Serial.println(TRAIN_MAX_HZ);
    return;
  }
  if (n >= 3 && (c <= 0 || (uint32_t)c > TRAIN_MAX_CNT)) {
    Serial.print(F("NG: 回数は 1〜"));
    Serial.println(TRAIN_MAX_CNT);
    return;
  }
  pulseTrain(pin, name, ms * 1000UL, hz, cnt);
}

static void handleLine(char *line) {
  while (*line == ' ') line++;
  if (*line == '\0') return;
  char cmd = (char)tolower((unsigned char)line[0]);
  long a = 0, b = 0, c = 0;
  int n = sscanf(line + 1, "%ld %ld %ld", &a, &b, &c);
  if (n < 0) n = 0;

  switch (cmd) {
    case 'i':
      handleTrain(PIN_INJ, F("INJ"), n, a, b, c, 5, INJ_MAX_MS);
      break;
    case 'g':
      handleTrain(PIN_IGN, F("IGN"), n, a, b, c, 3, IGN_MAX_MS);
      break;
    case 's': {
      uint32_t ms = (n >= 1) ? (uint32_t)a : 500;
      if (n >= 1 && (a <= 0 || (uint32_t)a > STR_MAX_MS)) {
        Serial.print(F("NG: ms は 1〜"));
        Serial.println(STR_MAX_MS);
        break;
      }
      strRun(ms);
      break;
    }
    case 'v':
      printVmon();
      break;
    case 'm':
      monitorOn = !monitorOn;
      Serial.println(monitorOn ? F("V_MON 連続表示 ON") : F("V_MON 連続表示 OFF"));
      break;
    case 'x':
      allOff();
      monitorOn = false;
      Serial.println(F("全出力 OFF"));
      break;
    case '?':
    case 'h':
      printHelp();
      break;
    default:
      Serial.println(F("不明なコマンド(? でヘルプ)"));
      break;
  }
}

void setup() {
  // 最初に出力を OFF で確定させる
  initOutputOff(PIN_INJ);
  initOutputOff(PIN_IGN);
  initOutputOff(PIN_STR);
  initOutputOff(PIN_RST);

  analogReadResolution(14);

  Serial.begin(115200);
  uint32_t t0 = millis();
  while (!Serial && millis() - t0 < 3000) {
  }
  Serial.print(F("Shield Rev 設定: "));
  Serial.println(SHIELD_REV);
  printHelp();
  printVmon();
}

void loop() {
  static char line[48];
  static size_t len = 0;
  static uint32_t lastMon = 0;

  while (Serial.available()) {
    char ch = (char)Serial.read();
    if (ch == '\r' || ch == '\n') {
      if (len > 0) {
        line[len] = '\0';
        handleLine(line);
        len = 0;
      }
    } else if (len < sizeof(line) - 1) {
      line[len++] = ch;
    }
  }

  if (monitorOn && millis() - lastMon >= 500) {
    lastMon = millis();
    printVmon();
  }
}
