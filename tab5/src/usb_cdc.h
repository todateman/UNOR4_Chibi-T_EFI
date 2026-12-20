// USB-A につないだ ECU（UNO R4 の CDC-ACM）と話す USB ホスト。
//
// ESP-IDF の usb_host を直接使う最小限の実装（CDC-ACM の公式ドライバは Arduino 版に入っていないため）。
// 受信は専用タスクが常に読み続ける。読まないと ECU 側の Serial.write() が待ち続けてしまう。
#pragma once

#include <Arduino.h>
#include <atomic>
#include <freertos/stream_buffer.h>
#include <freertos/semphr.h>
#include <usb/usb_host.h>

#include "protocol.h"

class UsbCdcLink : public EcuLink {
public:
  bool begin();
  uint32_t session() const override { return session_.load(); }
  size_t   read(char* buf, size_t len) override;
  bool     write(const char* buf, size_t len) override;
  uint32_t deviceId() const { return vidPid_.load(); }      // (VID << 16) | PID。未接続は 0
  bool     unsupported() const { return unsupported_.load(); } // CDC ではない機器がつながっている

private:
  static constexpr int IN_COUNT = 2, IN_SIZE = 512, OUT_SIZE = 128;

  static void libTask(void* arg);
  static void clientTask(void* arg);
  static void onClientEvent(const usb_host_client_event_msg_t* msg, void* arg);
  static void onIn(usb_transfer_t* t);
  static void onOut(usb_transfer_t* t);
  static void onCtrl(usb_transfer_t* t);
  void openDevice(uint8_t addr);
  void closeDevice();
  bool control(uint8_t request, uint16_t value, const void* data, uint16_t len);
  bool findInterfaces(const usb_config_desc_t* cfg);

  usb_host_client_handle_t client_ = nullptr;
  usb_device_handle_t      dev_ = nullptr;
  usb_transfer_t*          in_[IN_COUNT] = {};
  usb_transfer_t*          out_ = nullptr;
  usb_transfer_t*          ctrl_ = nullptr;
  StreamBufferHandle_t     rx_ = nullptr;
  SemaphoreHandle_t        lock_ = nullptr;   // write() と closeDevice() の排他

  uint8_t  commIf_ = 0, dataIf_ = 0, epIn_ = 0, epOut_ = 0;
  uint16_t mpsIn_ = 64;
  bool     claimed_ = false;

  volatile uint8_t  newAddr_ = 0;
  volatile bool     gone_ = false, ioError_ = false;
  volatile bool     ctrlDone_ = false, ctrlOk_ = false;
  std::atomic<int>  inflight_{0};
  std::atomic<bool> outBusy_{false};
  std::atomic<uint32_t> session_{0}, vidPid_{0};
  std::atomic<bool> unsupported_{false};
  uint32_t nextSession_ = 1;
};
