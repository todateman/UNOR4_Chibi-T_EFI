#include "usb_cdc.h"

#include <usb/usb_helpers.h>
#include <esp_intr_alloc.h>
#include <cstring>

// CDC クラス要求（bmRequestType = 0x21: ホスト→機器 / クラス / インターフェース）
static constexpr uint8_t REQ_SET_LINE_CODING        = 0x20;
static constexpr uint8_t REQ_SET_CONTROL_LINE_STATE = 0x22;

bool UsbCdcLink::begin() {
  rx_ = xStreamBufferCreate(16384, 1);
  lock_ = xSemaphoreCreateMutex();
  if (!rx_ || !lock_) return false;
  usb_host_config_t cfg = {};
  cfg.intr_flags = ESP_INTR_FLAG_LEVEL1;
  const esp_err_t err = usb_host_install(&cfg);   // 既定の USB 2.0 OTG = Tab5 の USB-A
  if (err != ESP_OK) { log_e("usb_host_install: %s", esp_err_to_name(err)); return false; }
  // 画面を描くループ（コア 1）に邪魔されないよう、コア 0 で動かす
  return xTaskCreatePinnedToCore(libTask, "usb_lib", 4096, this, 10, nullptr, 0) == pdPASS &&
         xTaskCreatePinnedToCore(clientTask, "usb_cdc", 6144, this, 9, nullptr, 0) == pdPASS;
}

size_t UsbCdcLink::read(char* buf, size_t len) { return xStreamBufferReceive(rx_, buf, len, 0); }

bool UsbCdcLink::write(const char* buf, size_t len) {
  if (len > OUT_SIZE || xSemaphoreTake(lock_, 0) != pdTRUE) return false;
  bool ok = false;
  if (session_.load() && out_ && !outBusy_.exchange(true)) {
    memcpy(out_->data_buffer, buf, len);
    out_->num_bytes = len;
    inflight_++;
    ok = usb_host_transfer_submit(out_) == ESP_OK;
    if (!ok) { inflight_--; outBusy_ = false; }
  }
  xSemaphoreGive(lock_);
  return ok;
}

void UsbCdcLink::libTask(void*) {
  for (;;) {
    uint32_t flags;
    usb_host_lib_handle_events(portMAX_DELAY, &flags);
    if (flags & USB_HOST_LIB_EVENT_FLAGS_NO_CLIENTS) usb_host_device_free_all();
  }
}

void UsbCdcLink::onClientEvent(const usb_host_client_event_msg_t* m, void* arg) {
  auto* self = static_cast<UsbCdcLink*>(arg);
  if (m->event == USB_HOST_CLIENT_EVENT_NEW_DEV) self->newAddr_ = m->new_dev.address;
  else if (m->event == USB_HOST_CLIENT_EVENT_DEV_GONE && m->dev_gone.dev_hdl == self->dev_) self->gone_ = true;
}

void UsbCdcLink::clientTask(void* arg) {
  auto* self = static_cast<UsbCdcLink*>(arg);
  usb_host_client_config_t cfg = {};
  cfg.max_num_event_msg = 5;
  cfg.async.client_event_callback = onClientEvent;
  cfg.async.callback_arg = self;
  ESP_ERROR_CHECK(usb_host_client_register(&cfg, &self->client_));
  for (;;) {
    usb_host_client_handle_events(self->client_, pdMS_TO_TICKS(100));
    if (self->gone_) self->closeDevice();
    if (self->ioError_ && self->dev_) {
      // 通信エラーで受信が止まった。いったん閉じて開き直す
      uint8_t addr = 0;
      usb_device_info_t info;
      if (usb_host_device_info(self->dev_, &info) == ESP_OK) addr = info.dev_addr;
      self->closeDevice();
      vTaskDelay(pdMS_TO_TICKS(200));
      if (addr && !self->newAddr_) self->newAddr_ = addr;
    }
    if (self->newAddr_ && !self->dev_) {
      const uint8_t addr = self->newAddr_;
      self->newAddr_ = 0;
      self->openDevice(addr);
    }
  }
}

void UsbCdcLink::onIn(usb_transfer_t* t) {
  auto* self = static_cast<UsbCdcLink*>(t->context);
  self->inflight_--;
  if (t->status == USB_TRANSFER_STATUS_COMPLETED) {
    if (t->actual_num_bytes > 0) xStreamBufferSend(self->rx_, t->data_buffer, t->actual_num_bytes, 0);
    if (!self->gone_ && self->claimed_) {
      self->inflight_++;
      if (usb_host_transfer_submit(t) == ESP_OK) return;
      self->inflight_--;
      self->ioError_ = true;
    }
  } else if (t->status != USB_TRANSFER_STATUS_NO_DEVICE && t->status != USB_TRANSFER_STATUS_CANCELED) {
    self->ioError_ = true;
  }
}

void UsbCdcLink::onOut(usb_transfer_t* t) {
  auto* self = static_cast<UsbCdcLink*>(t->context);
  if (t->status != USB_TRANSFER_STATUS_COMPLETED && t->status != USB_TRANSFER_STATUS_NO_DEVICE &&
      t->status != USB_TRANSFER_STATUS_CANCELED) self->ioError_ = true;
  self->outBusy_ = false;
  self->inflight_--;
}

void UsbCdcLink::onCtrl(usb_transfer_t* t) {
  auto* self = static_cast<UsbCdcLink*>(t->context);
  self->ctrlOk_ = t->status == USB_TRANSFER_STATUS_COMPLETED;
  self->ctrlDone_ = true;
  self->inflight_--;
}

bool UsbCdcLink::control(uint8_t request, uint16_t value, const void* data, uint16_t len) {
  auto* s = reinterpret_cast<usb_setup_packet_t*>(ctrl_->data_buffer);
  s->bmRequestType = 0x21;
  s->bRequest = request;
  s->wValue = value;
  s->wIndex = commIf_;
  s->wLength = len;
  if (len) memcpy(ctrl_->data_buffer + sizeof(*s), data, len);
  ctrl_->num_bytes = sizeof(*s) + len;
  ctrl_->device_handle = dev_;
  ctrl_->bEndpointAddress = 0;
  ctrl_->callback = onCtrl;
  ctrl_->context = this;
  ctrl_->timeout_ms = 1000;
  ctrlDone_ = false;
  inflight_++;
  if (usb_host_transfer_submit_control(client_, ctrl_) != ESP_OK) { inflight_--; return false; }
  for (uint32_t t0 = millis(); !ctrlDone_ && !gone_ && millis() - t0 < 1500;)
    usb_host_client_handle_events(client_, pdMS_TO_TICKS(50));
  return ctrlDone_ && ctrlOk_;
}

bool UsbCdcLink::findInterfaces(const usb_config_desc_t* cfg) {
  bool comm = false;
  epIn_ = epOut_ = 0;
  for (int n = 0; n < cfg->bNumInterfaces; n++) {
    int off = 0;
    const usb_intf_desc_t* itf = usb_parse_interface_descriptor(cfg, n, 0, &off);
    if (!itf) continue;
    if (itf->bInterfaceClass == USB_CLASS_COMM && !comm) { commIf_ = itf->bInterfaceNumber; comm = true; }
    if (itf->bInterfaceClass != USB_CLASS_CDC_DATA || epIn_) continue;
    dataIf_ = itf->bInterfaceNumber;
    for (int e = 0; e < itf->bNumEndpoints; e++) {
      int eo = off;
      const usb_ep_desc_t* ep = usb_parse_endpoint_descriptor_by_index(itf, e, cfg->wTotalLength, &eo);
      if (!ep || USB_EP_DESC_GET_XFERTYPE(ep) != USB_TRANSFER_TYPE_BULK) continue;
      if (USB_EP_DESC_GET_EP_DIR(ep)) { epIn_ = ep->bEndpointAddress; mpsIn_ = USB_EP_DESC_GET_MPS(ep); }
      else epOut_ = ep->bEndpointAddress;
    }
  }
  return comm && epIn_ && epOut_;
}

void UsbCdcLink::openDevice(uint8_t addr) {
  gone_ = false;
  ioError_ = false;
  if (usb_host_device_open(client_, addr, &dev_) != ESP_OK) { dev_ = nullptr; return; }

  const usb_device_desc_t* dd;
  const usb_config_desc_t* cd;
  if (usb_host_get_device_descriptor(dev_, &dd) != ESP_OK ||
      usb_host_get_active_config_descriptor(dev_, &cd) != ESP_OK) { closeDevice(); return; }
  vidPid_ = ((uint32_t)dd->idVendor << 16) | dd->idProduct;
  if (!findInterfaces(cd)) {
    log_w("USB %04x:%04x は CDC ではありません", dd->idVendor, dd->idProduct);
    unsupported_ = true;   // 抜かれるまで開いたまま待つ
    return;
  }

  bool ok = usb_host_interface_claim(client_, dev_, dataIf_, 0) == ESP_OK;
  claimed_ = ok;
  ok = ok && usb_host_transfer_alloc(64, 0, &ctrl_) == ESP_OK;
  ok = ok && usb_host_transfer_alloc(OUT_SIZE, 0, &out_) == ESP_OK;
  for (auto& t : in_) ok = ok && usb_host_transfer_alloc(IN_SIZE, 0, &t) == ESP_OK;
  if (ok) {
    out_->device_handle = dev_;
    out_->bEndpointAddress = epOut_;
    out_->callback = onOut;
    out_->context = this;
    for (auto& t : in_) {
      t->device_handle = dev_;
      t->bEndpointAddress = epIn_;
      t->callback = onIn;
      t->context = this;
      t->num_bytes = usb_round_up_to_mps(IN_SIZE, mpsIn_);
      inflight_++;
      if (usb_host_transfer_submit(t) != ESP_OK) { inflight_--; ok = false; }
    }
  }
  // 115200 8N1。1200bps は UNO R4 をブートローダへ落とす合図なので、絶対に使わない。
  // UNO R4 は DTR が立っていないと送信も受信もしない（SerialUSB.cpp）。
  const uint8_t coding[7] = { 0x00, 0xC2, 0x01, 0x00, 0, 0, 8 };
  ok = ok && control(REQ_SET_LINE_CODING, 0, coding, sizeof(coding));
  ok = ok && control(REQ_SET_CONTROL_LINE_STATE, 0x0003, nullptr, 0);
  if (!ok) {
    log_e("CDC を開けませんでした");
    if (!gone_) ioError_ = true;   // 開き直す
    return;
  }
  outBusy_ = false;
  session_ = nextSession_++;
}

void UsbCdcLink::closeDevice() {
  xSemaphoreTake(lock_, portMAX_DELAY);
  session_ = 0;
  xSemaphoreGive(lock_);
  if (dev_) {
    if (claimed_) {
      for (uint8_t ep : { epIn_, epOut_ }) {
        usb_host_endpoint_halt(dev_, ep);
        usb_host_endpoint_flush(dev_, ep);
      }
    }
    for (uint32_t t0 = millis(); inflight_ > 0 && millis() - t0 < 2000;)
      usb_host_client_handle_events(client_, pdMS_TO_TICKS(20));
    if (claimed_) {
      for (uint8_t ep : { epIn_, epOut_ }) usb_host_endpoint_clear(dev_, ep);
      usb_host_interface_release(client_, dev_, dataIf_);
    }
    usb_host_device_close(client_, dev_);
  }
  if (inflight_ == 0) {
    for (auto& t : in_) if (t) { usb_host_transfer_free(t); t = nullptr; }
    if (out_) { usb_host_transfer_free(out_); out_ = nullptr; }
    if (ctrl_) { usb_host_transfer_free(ctrl_); ctrl_ = nullptr; }
  } else {
    log_e("完了しない転送が %d 件残りました", inflight_.load());
    for (auto& t : in_) t = nullptr;   // 使用中かもしれないので解放しない
    out_ = ctrl_ = nullptr;
    inflight_ = 0;
  }
  dev_ = nullptr;
  claimed_ = false;
  gone_ = false;
  ioError_ = false;
  unsupported_ = false;
  vidPid_ = 0;
}
