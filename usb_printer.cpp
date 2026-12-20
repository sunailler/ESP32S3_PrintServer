#include "usb_printer.h"
#include "esp_task_wdt.h"

static const char* TAG = "USB_PRINTER";

// ------------------------------------------------------------
// 构造函数
// ------------------------------------------------------------
UsbPrinter::UsbPrinter()
  : _state(PRINTER_DISCONNECTED), _model(nullptr),
    _clientHandle(nullptr), _deviceHandle(nullptr),
    _epOut(0), _epIn(0), _epOutMPS(64), _ifaceNum(0), _ifaceProto(0),
    _txTransfer(nullptr), _chunkSize(PRINT_CHUNK_SIZE),
    _txInFlight(false), _txStatus(USB_TRANSFER_STATUS_COMPLETED), _txActual(0),
    _jobActive(false),
    _portStatus(0), _portStatusValid(false),
    _ioErrors(0), _lastStatusPoll(0), _errorSince(0),
    _usbLock(nullptr) {}

bool UsbPrinter::begin() {
  // 事件泵互斥锁：loop 任务和 usb_host 任务都会调 client_handle_events，
  // 同一个 client 不能被两个任务并发驱动，必须串行化。
  if (_usbLock == nullptr) {
    _usbLock = xSemaphoreCreateMutex();
  }

  usb_host_config_t hostConfig = {
    .skip_phy_setup = false,
    .intr_flags = ESP_INTR_FLAG_LEVEL1,
  };

  esp_err_t err = usb_host_install(&hostConfig);
  if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {  // 重复 install 视为已就绪
    Serial.printf("[USB] Host install failed: %s\n", esp_err_to_name(err));
    return false;
  }

  usb_host_client_config_t clientConfig = {
    .is_synchronous = false,
    .max_num_event_msg = 10,
    .async = {
      .client_event_callback = _clientEventCallback,
      .callback_arg = this,
    }
  };

  err = usb_host_client_register(&clientConfig, &_clientHandle);
  if (err != ESP_OK) {
    Serial.printf("[USB] Client register failed: %s\n", esp_err_to_name(err));
    return false;
  }

  Serial.println("[USB] Host 初始化完成，等待打印机连接...");
  return true;
}

void UsbPrinter::task() {
  if (_clientHandle == nullptr) return;

  if (xSemaphoreTake(_usbLock, pdMS_TO_TICKS(5)) != pdTRUE) return;

  usb_host_lib_handle_events(0, NULL);
  usb_host_client_handle_events(_clientHandle, 0);

  xSemaphoreGive(_usbLock);

  // 打印中定期读状态端点（HP 双向接口会往 IN 端点塞状态字节）
  if (_jobActive && _model && _model->readStatus &&
      (millis() - _lastStatusPoll) > STATUS_POLL_INTERVAL_MS) {
    _lastStatusPoll = millis();
    _drainStatus();
  }

  // 错误自恢复：Bulk OUT 超时后若已没有挂起传输，尝试软复位一次
  if (_state == PRINTER_ERROR && _deviceHandle != nullptr && !_txInFlight) {
    if (_errorSince == 0) {
      _errorSince = millis();
    } else if (millis() - _errorSince > 3000) {
      _errorSince = 0;
      Serial.println("[USB] 尝试软复位恢复打印机...");
      if (softReset()) {
        Serial.println("[USB] ✓ 已恢复到就绪状态");
      }
    }
  } else if (_state != PRINTER_ERROR) {
    _errorSince = 0;
  }
}

// ------------------------------------------------------------
// 事件回调
// ------------------------------------------------------------
void UsbPrinter::_clientEventCallback(const usb_host_client_event_msg_t* eventMsg, void* arg) {
  UsbPrinter* self = (UsbPrinter*)arg;
  self->_handleClientEvent(eventMsg);
}

void UsbPrinter::_txCallback(usb_transfer_t* t) {
  UsbPrinter* self = (UsbPrinter*)t->context;
  if (self == nullptr) return;
  self->_txStatus = t->status;
  self->_txActual = (int)t->actual_num_bytes;
  self->_txInFlight = false;
}

void UsbPrinter::_handleClientEvent(const usb_host_client_event_msg_t* eventMsg) {
  switch (eventMsg->event) {
    case USB_HOST_CLIENT_EVENT_NEW_DEV:
      Serial.printf("[USB] 检测到新设备，地址: %d\n", eventMsg->new_dev.address);
      if (_state == PRINTER_DISCONNECTED) {
        _openDevice(eventMsg->new_dev.address);
      }
      break;

    case USB_HOST_CLIENT_EVENT_DEV_GONE:
      Serial.println("[USB] 设备已断开");
      _closeDevice();
      break;

    default:
      break;
  }
}

// ------------------------------------------------------------
// 打开设备
// ------------------------------------------------------------
bool UsbPrinter::_openDevice(uint8_t devAddr) {
  esp_err_t err = usb_host_device_open(_clientHandle, devAddr, &_deviceHandle);
  if (err != ESP_OK) {
    Serial.printf("[USB] 无法打开设备: %s\n", esp_err_to_name(err));
    return false;
  }

  _state = PRINTER_CONNECTED;
  _errorSince = 0;
  _jobActive = false;
  _txInFlight = false;
  _portStatusValid = false;

  // 取设备描述符（原版没判空，取失败会解引用空指针）
  const usb_device_desc_t* devDesc = nullptr;
  err = usb_host_get_device_descriptor(_deviceHandle, &devDesc);
  if (err != ESP_OK || devDesc == nullptr) {
    Serial.printf("[USB] 取得设备描述符失败: %s\n", esp_err_to_name(err));
    _closeDevice();
    return false;
  }

  uint16_t vid = devDesc->idVendor;
  uint16_t pid = devDesc->idProduct;
  Serial.printf("[USB] VID: 0x%04X, PID: 0x%04X\n", vid, pid);

  // 型号识别：先查表，查不到再按厂商兜底
  _model = printerLookup(vid, pid);
  if (_model == nullptr) {
    _model = printerFallbackByVendor(vid);
  }
  _manufacturer = _model->manufacturer;
  _product = _model->product;

  Serial.printf("[USB] 厂商: %s\n", _manufacturer.c_str());
  Serial.printf("[USB] 型号: %s   (%s)\n", _product.c_str(), _model->driverHint);
  if (_model->hostBased) {
    Serial.println("[USB] 提示: 该机型为主机渲染（ZJS/GDI），PC 端必须装对应驱动");
  }

  // 单次传输大小按机型取
  _chunkSize = _model->chunkSize ? _model->chunkSize : PRINT_CHUNK_SIZE;

  // 寻找 Printer 接口（M1136 是复合设备：扫描仪接口会被跳过）
  if (!_findPrinterInterface()) {
    Serial.println("[USB] 找不到可用的 Printer 接口，这不是打印机");
    _closeDevice();
    return false;
  }

  if (!_claimInterface()) {
    Serial.println("[USB] 无法占用打印机接口");
    _closeDevice();
    return false;
  }

  if (!_allocTxTransfer()) {
    Serial.println("[USB] Bulk OUT 传输缓冲区分配失败");
    _closeDevice();
    return false;
  }

  // 清一次端点 halt，避免上次异常残留
  _clearHalt(_epOut);
  if (_epIn) _clearHalt(_epIn);

  _getDeviceId();
  _readPortStatus();

  _state = PRINTER_READY;
  Serial.printf("[USB] ✓ 打印机就绪（%s，单次传输 %u 字节）\n",
                _product.c_str(), (unsigned)_chunkSize);
  return true;
}

// ------------------------------------------------------------
// 寻找 Printer 接口
// 复合设备（HP M1136 = 打印 + 扫描）里可能有多个接口，
// 也可能同时存在 1284.4 data/cmd 接口，必须挑选真正的打印通道。
// ------------------------------------------------------------
bool UsbPrinter::_findPrinterInterface() {
  const usb_config_desc_t* configDesc = nullptr;
  esp_err_t err = usb_host_get_active_config_descriptor(_deviceHandle, &configDesc);
  if (err != ESP_OK || configDesc == nullptr) {
    Serial.printf("[USB] 取得配置描述符失败: %s\n", esp_err_to_name(err));
    return false;
  }

  const uint8_t* p = (const uint8_t*)configDesc;
  int total = configDesc->wTotalLength;
  int offset = 0;

  // 当前正在解析的接口
  bool haveIface = false;
  uint8_t curNum = 0, curAlt = 0, curClass = 0, curSub = 0, curProto = 0;
  uint8_t curEpOut = 0, curEpIn = 0;
  uint16_t curMPS = 0;

  // 最优候选
  int bestScore = -1;
  uint8_t bestNum = 0, bestProto = 0, bestEpOut = 0, bestEpIn = 0;
  uint16_t bestMPS = 0;

  auto considerIface = [&]() {
    if (!haveIface) return;
    if (curClass != USB_CLASS_PRINTER || curEpOut == 0) return;

    bool isPrintChannel = (curSub == USB_SUBCLASS_PRINTER) &&
                          (curProto == USB_PROTOCOL_UNIDIR || curProto == USB_PROTOCOL_BIDIR);
    int score = 0;
    if (isPrintChannel) score += 100;                 // 标准打印通道
    if (curProto == USB_PROTOCOL_BIDIR) score += 10;  // 双向（HP M1136）
    if (curAlt == 0) score += 5;                      // 优先默认备用设置
    if (curMPS >= 512) score += 2;                    // 高速批量端点

    if (score > bestScore) {
      bestScore = score;
      bestNum = curNum; bestProto = curProto;
      bestEpOut = curEpOut; bestEpIn = curEpIn; bestMPS = curMPS;
    }
  };

  while (offset + 2 <= total) {
    const usb_standard_desc_t* desc = (const usb_standard_desc_t*)(p + offset);
    if (desc->bLength == 0) break;

    if (desc->bDescriptorType == USB_B_DESCRIPTOR_TYPE_INTERFACE) {
      considerIface();  // 结算上一个接口

      const usb_intf_desc_t* i = (const usb_intf_desc_t*)desc;
      curNum   = i->bInterfaceNumber;
      curAlt   = i->bAlternateSetting;
      curClass = i->bInterfaceClass;
      curSub   = i->bInterfaceSubClass;
      curProto = i->bInterfaceProtocol;
      curEpOut = 0; curEpIn = 0; curMPS = 0;
      haveIface = true;

      Serial.printf("[USB] 接口 #%u alt=%u class=0x%02X sub=0x%02X proto=0x%02X 端点数=%u\n",
                    curNum, curAlt, curClass, curSub, curProto, i->bNumEndpoints);
    } else if (desc->bDescriptorType == USB_B_DESCRIPTOR_TYPE_ENDPOINT && haveIface) {
      const usb_ep_desc_t* e = (const usb_ep_desc_t*)desc;
      if ((e->bmAttributes & 0x03) == USB_BM_ATTRIBUTES_XFER_BULK) {
        if (e->bEndpointAddress & 0x80) {
          if (curEpIn == 0) curEpIn = e->bEndpointAddress;
        } else {
          if (curEpOut == 0) {
            curEpOut = e->bEndpointAddress;
            curMPS = e->wMaxPacketSize;
          }
        }
      }
    }
    offset += desc->bLength;
  }
  considerIface();

  if (bestScore < 0) return false;

  _ifaceNum   = bestNum;
  _ifaceProto = bestProto;
  _epOut      = bestEpOut;
  _epIn       = bestEpIn;
  _epOutMPS   = bestMPS ? bestMPS : 64;

  Serial.printf("[USB] 选用打印接口 #%u（proto=%u），Bulk OUT=0x%02X MPS=%u",
                _ifaceNum, _ifaceProto, _epOut, _epOutMPS);
  if (_epIn) Serial.printf("，Bulk IN=0x%02X", _epIn);
  Serial.println();
  return true;
}

bool UsbPrinter::_claimInterface() {
  esp_err_t err = usb_host_interface_claim(_clientHandle, _deviceHandle, _ifaceNum, 0);
  if (err != ESP_OK) {
    Serial.printf("[USB] 占用接口失败: %s\n", esp_err_to_name(err));
    return false;
  }
  Serial.printf("[USB] 已占用接口 #%u\n", _ifaceNum);
  return true;
}

// ------------------------------------------------------------
// 传输缓冲区
// ------------------------------------------------------------
bool UsbPrinter::_allocTxTransfer() {
  _freeTxTransfer();

  uint16_t mps = _epOutMPS ? _epOutMPS : 64;
  size_t allocSize = ((size_t)_chunkSize + mps - 1) / mps * mps;

  esp_err_t err = usb_host_transfer_alloc(allocSize, 0, &_txTransfer);
  if (err != ESP_OK || _txTransfer == nullptr) {
    _txTransfer = nullptr;
    Serial.printf("[USB] transfer_alloc(%u) 失败: %s\n", (unsigned)allocSize, esp_err_to_name(err));
    return false;
  }

  _txTransfer->device_handle    = _deviceHandle;
  _txTransfer->bEndpointAddress = _epOut;
  _txTransfer->timeout_ms       = USB_TX_TIMEOUT_MS;
  _txTransfer->callback         = _txCallback;
  _txTransfer->context          = this;
  _txTransfer->num_bytes        = 0;

  Serial.printf("[USB] Bulk OUT 缓冲区: %u 字节\n", (unsigned)_txTransfer->data_buffer_size);
  return true;
}

void UsbPrinter::_freeTxTransfer() {
  if (_txTransfer != nullptr) {
    usb_host_transfer_free(_txTransfer);
    _txTransfer = nullptr;
  }
}

// ------------------------------------------------------------
// 关闭设备
// ------------------------------------------------------------
void UsbPrinter::_closeDevice() {
  _freeTxTransfer();

  if (_deviceHandle != nullptr) {
    usb_host_interface_release(_clientHandle, _deviceHandle, _ifaceNum);
    usb_host_device_close(_clientHandle, _deviceHandle);
    _deviceHandle = nullptr;
  }

  _state = PRINTER_DISCONNECTED;
  _epOut = 0;
  _epIn = 0;
  _ifaceNum = 0;
  _ifaceProto = 0;
  _jobActive = false;
  _txInFlight = false;
  _portStatusValid = false;
  _errorSince = 0;
  _deviceId = "";
  _manufacturer = "";
  _product = "";
  _model = nullptr;
  Serial.println("[USB] 设备已关闭");
}

// ------------------------------------------------------------
// 取得 IEEE 1284 Device ID
// ------------------------------------------------------------
bool UsbPrinter::_getDeviceId() {
  if (_deviceHandle == nullptr) return false;

  const int idLen = 512;   // HP 的 Device ID 比 256 长，原版取不全
  usb_transfer_t* transfer = nullptr;
  esp_err_t err = usb_host_transfer_alloc(idLen + sizeof(usb_setup_packet_t), 0, &transfer);
  if (err != ESP_OK || transfer == nullptr) return false;

  volatile bool done = false;
  transfer->device_handle    = _deviceHandle;
  transfer->bEndpointAddress = 0;
  transfer->timeout_ms       = 1500;
  transfer->context          = (void*)&done;
  transfer->callback = [](usb_transfer_t* t) {
    *(volatile bool*)t->context = true;
  };

  usb_setup_packet_t* setup = (usb_setup_packet_t*)transfer->data_buffer;
  setup->bmRequestType = USB_BM_REQUEST_TYPE_DIR_IN |
                         USB_BM_REQUEST_TYPE_TYPE_CLASS |
                         USB_BM_REQUEST_TYPE_RECIP_INTERFACE;
  setup->bRequest = USB_PRINTER_GET_DEVICE_ID;
  setup->wValue   = 0;
  setup->wIndex   = _ifaceNum;
  setup->wLength  = idLen;
  transfer->num_bytes = idLen + sizeof(usb_setup_packet_t);

  err = usb_host_transfer_submit_control(_clientHandle, transfer);
  if (err == ESP_OK) {
    unsigned long start = millis();
    while (!done && (millis() - start) < 2000) {
      if (xSemaphoreTake(_usbLock, pdMS_TO_TICKS(20)) == pdTRUE) {
        usb_host_client_handle_events(_clientHandle, 10);
        xSemaphoreGive(_usbLock);
      }
      delay(1);
    }

    if (done && transfer->status == USB_TRANSFER_STATUS_COMPLETED) {
      uint8_t* data = transfer->data_buffer + sizeof(usb_setup_packet_t);
      int len = (data[0] << 8) | data[1];
      if (len > 2 && len <= idLen) {
        _deviceId = String((char*)(data + 2), len - 2);
        Serial.printf("[USB] Device ID: %s\n", _deviceId.c_str());
      }
    } else {
      Serial.println("[USB] Device ID 读取失败（部分惠普主机渲染机型不实现该请求，可忽略）");
    }
  }

  usb_host_transfer_free(transfer);
  return _deviceId.length() > 0;
}

// ------------------------------------------------------------
// 端口状态（USB Printer Class GET_PORT_STATUS）
// ------------------------------------------------------------
bool UsbPrinter::_readPortStatus() {
  if (_deviceHandle == nullptr) return false;

  usb_transfer_t* transfer = nullptr;
  esp_err_t err = usb_host_transfer_alloc(sizeof(usb_setup_packet_t) + 8, 0, &transfer);
  if (err != ESP_OK || transfer == nullptr) return false;

  volatile bool done = false;
  transfer->device_handle    = _deviceHandle;
  transfer->bEndpointAddress = 0;
  transfer->timeout_ms       = 1000;
  transfer->context          = (void*)&done;
  transfer->callback = [](usb_transfer_t* t) {
    *(volatile bool*)t->context = true;
  };

  usb_setup_packet_t* setup = (usb_setup_packet_t*)transfer->data_buffer;
  setup->bmRequestType = USB_BM_REQUEST_TYPE_DIR_IN |
                         USB_BM_REQUEST_TYPE_TYPE_CLASS |
                         USB_BM_REQUEST_TYPE_RECIP_INTERFACE;
  setup->bRequest = USB_PRINTER_GET_PORT_STATUS;
  setup->wValue   = 0;
  setup->wIndex   = _ifaceNum;
  setup->wLength  = 1;
  transfer->num_bytes = sizeof(usb_setup_packet_t) + 1;

  bool ok = false;
  err = usb_host_transfer_submit_control(_clientHandle, transfer);
  if (err == ESP_OK) {
    unsigned long start = millis();
    while (!done && (millis() - start) < 1200) {
      if (xSemaphoreTake(_usbLock, pdMS_TO_TICKS(20)) == pdTRUE) {
        usb_host_client_handle_events(_clientHandle, 10);
        xSemaphoreGive(_usbLock);
      }
      delay(1);
    }
    if (done && transfer->status == USB_TRANSFER_STATUS_COMPLETED &&
        transfer->actual_num_bytes >= 1) {
      _portStatus = transfer->data_buffer[sizeof(usb_setup_packet_t)];
      _portStatusValid = true;
      ok = true;
    }
  }

  usb_host_transfer_free(transfer);
  return ok;
}

String UsbPrinter::getPortStatusText() const {
  if (!_portStatusValid) return "未上报";
  return printerPortStatusText(_portStatus);
}

// ------------------------------------------------------------
// 清端点 halt（STALL 后必须清，否则后续传输全部失败）
// ------------------------------------------------------------
bool UsbPrinter::_clearHalt(uint8_t epAddr) {
  if (_deviceHandle == nullptr || epAddr == 0) return false;
  esp_err_t err = usb_host_endpoint_clear(_deviceHandle, epAddr);
  if (err != ESP_OK) {
    // 端点本来就没 halt 时也会返回错误，属正常
    return false;
  }
  Serial.printf("[USB] 已清除端点 0x%02X 的 halt\n", epAddr);
  return true;
}

// ------------------------------------------------------------
// 读掉状态端点上的状态字节
// ------------------------------------------------------------
void UsbPrinter::_drainStatus() {
  if (_deviceHandle == nullptr || _epIn == 0) return;
  if (_model != nullptr && !_model->readStatus) return;

  usb_transfer_t* transfer = nullptr;
  if (usb_host_transfer_alloc(64, 0, &transfer) != ESP_OK || transfer == nullptr) return;

  volatile bool done = false;
  transfer->device_handle    = _deviceHandle;
  transfer->bEndpointAddress = _epIn;
  transfer->timeout_ms       = 200;
  transfer->num_bytes        = 64;
  transfer->context          = (void*)&done;
  transfer->callback = [](usb_transfer_t* t) {
    *(volatile bool*)t->context = true;
  };

  esp_err_t err = usb_host_transfer_submit(transfer);
  if (err == ESP_OK) {
    unsigned long start = millis();
    while (!done && (millis() - start) < 400) {
      if (xSemaphoreTake(_usbLock, pdMS_TO_TICKS(10)) == pdTRUE) {
        usb_host_client_handle_events(_clientHandle, 5);
        xSemaphoreGive(_usbLock);
      }
      delay(1);
    }
    if (done && transfer->status == USB_TRANSFER_STATUS_COMPLETED &&
        transfer->actual_num_bytes > 0) {
      Serial.printf("[USB] 状态字节 %u 个:", transfer->actual_num_bytes);
      for (int i = 0; i < transfer->actual_num_bytes && i < 16; i++) {
        Serial.printf(" %02X", transfer->data_buffer[i]);
      }
      Serial.println();
    } else if (done && transfer->status == USB_TRANSFER_STATUS_STALL) {
      _clearHalt(_epIn);
    }
  }

  usb_host_transfer_free(transfer);
}

// ------------------------------------------------------------
// 作业边界
// ------------------------------------------------------------
bool UsbPrinter::beginJob() {
  if (_deviceHandle == nullptr || _txTransfer == nullptr) return false;
  if (_txInFlight) {
    Serial.println("[USB] ✗ 上一次传输仍挂起，请拔插打印机 USB");
    return false;
  }

  if (_state != PRINTER_READY && _state != PRINTER_BUSY) {
    Serial.println("[USB] 打印机未就绪，忽略本次作业");
    return false;
  }

  _readPortStatus();
  if (_portStatusValid) {
    Serial.printf("[USB] 作业开始，端口状态: %s\n", getPortStatusText().c_str());
  }

  // 清掉上一次作业残留的状态字节
  _drainStatus();

  _jobActive = true;
  _lastStatusPoll = millis();
  return true;
}

bool UsbPrinter::endJob() {
  if (_deviceHandle == nullptr) return false;

  _jobActive = false;

#if USB_SEND_ZLP_AT_EOP
  if (_txTransfer != nullptr && !_txInFlight) {
    _txTransfer->device_handle    = _deviceHandle;
    _txTransfer->bEndpointAddress = _epOut;
    _txTransfer->num_bytes        = 0;
    _txTransfer->timeout_ms       = 1000;
    _txInFlight = true;
    if (usb_host_transfer_submit(_txTransfer) == ESP_OK) {
      unsigned long start = millis();
      while (_txInFlight && (millis() - start) < 1500) {
        if (xSemaphoreTake(_usbLock, pdMS_TO_TICKS(10)) == pdTRUE) {
          usb_host_client_handle_events(_clientHandle, 5);
          xSemaphoreGive(_usbLock);
        }
      }
    } else {
      _txInFlight = false;
    }
  }
#endif

  // 收一下打印机回的状态，判断是否卡纸/缺纸
  _drainStatus();
  _readPortStatus();
  Serial.printf("[USB] 作业结束，端口状态: %s\n", getPortStatusText().c_str());
  return true;
}

// ------------------------------------------------------------
// 数据发送
// ------------------------------------------------------------
int UsbPrinter::_writeChunk(const uint8_t* data, size_t length) {
  if (_txTransfer == nullptr || _deviceHandle == nullptr) return -1;
  if (_txInFlight) return -1;
  if (length > _txTransfer->data_buffer_size) {
    length = _txTransfer->data_buffer_size;
  }
  if (length == 0) return 0;

  memcpy(_txTransfer->data_buffer, data, length);
  _txTransfer->device_handle    = _deviceHandle;
  _txTransfer->bEndpointAddress = _epOut;
  _txTransfer->num_bytes        = length;
  _txTransfer->timeout_ms       = USB_TX_TIMEOUT_MS;

  _txStatus = USB_TRANSFER_STATUS_COMPLETED;
  _txActual = 0;
  _txInFlight = true;

  esp_err_t err = usb_host_transfer_submit(_txTransfer);
  if (err != ESP_OK) {
    _txInFlight = false;
    _ioErrors++;
    Serial.printf("[USB] 提交传输失败: %s\n", esp_err_to_name(err));
    return -1;
  }

  unsigned long start = millis();
  while (_txInFlight && (millis() - start) < (unsigned long)(USB_TX_TIMEOUT_MS + 1000)) {
    if (xSemaphoreTake(_usbLock, pdMS_TO_TICKS(20)) == pdTRUE) {
      usb_host_client_handle_events(_clientHandle, 10);
      xSemaphoreGive(_usbLock);
    }
    esp_task_wdt_reset();   // 大作业别让看门狗开火
    delay(1);
  }

  if (_txInFlight) {
    // 传输仍被 USB 库持有：不能 free，也不能复用该缓冲区
    _ioErrors++;
    _state = PRINTER_ERROR;
    Serial.println("[USB] ✗ Bulk OUT 超时（打印机离线/卡纸/线材问题），请断电重插");
    return -1;
  }

  if (_txStatus == USB_TRANSFER_STATUS_COMPLETED) {
    return _txActual;
  }

  if (_txStatus == USB_TRANSFER_STATUS_STALL) {
    Serial.println("[USB] 端点 STALL，清除 halt 后中止本次作业");
    _clearHalt(_epOut);
    _ioErrors++;
    return -1;
  }

  _ioErrors++;
  Serial.printf("[USB] 传输失败，status=%d\n", (int)_txStatus);
  return -1;
}

int UsbPrinter::sendData(const uint8_t* data, size_t length) {
  if (_deviceHandle == nullptr || _epOut == 0 || _txTransfer == nullptr) return -1;
  if (_state == PRINTER_ERROR) return -1;

  size_t chunkLimit = _txTransfer->data_buffer_size;
  size_t total = 0;

  while (total < length) {
    size_t chunk = length - total;
    if (chunk > chunkLimit) chunk = chunkLimit;

    int sent = _writeChunk(data + total, chunk);
    if (sent <= 0) {
      if (total == 0) return -1;
      Serial.printf("[USB] ⚠ 中途失败，已送 %u / %u 字节\n",
                    (unsigned)total, (unsigned)length);
      return (int)total;
    }
    total += sent;
  }

  return (int)total;
}

// ------------------------------------------------------------
// 软件重置
// ------------------------------------------------------------
bool UsbPrinter::softReset() {
  if (_deviceHandle == nullptr) return false;

  usb_transfer_t* transfer = nullptr;
  esp_err_t err = usb_host_transfer_alloc(sizeof(usb_setup_packet_t) + 8, 0, &transfer);
  if (err != ESP_OK || transfer == nullptr) return false;

  volatile bool done = false;
  transfer->device_handle    = _deviceHandle;
  transfer->bEndpointAddress = 0;
  transfer->timeout_ms       = 1000;
  transfer->context          = (void*)&done;
  transfer->callback = [](usb_transfer_t* t) {
    *(volatile bool*)t->context = true;
  };

  usb_setup_packet_t* setup = (usb_setup_packet_t*)transfer->data_buffer;
  setup->bmRequestType = USB_BM_REQUEST_TYPE_DIR_OUT |
                         USB_BM_REQUEST_TYPE_TYPE_CLASS |
                         USB_BM_REQUEST_TYPE_RECIP_INTERFACE;
  setup->bRequest = USB_PRINTER_SOFT_RESET;
  setup->wValue   = 0;
  setup->wIndex   = _ifaceNum;
  setup->wLength  = 0;
  transfer->num_bytes = sizeof(usb_setup_packet_t);

  err = usb_host_transfer_submit_control(_clientHandle, transfer);
  if (err == ESP_OK) {
    unsigned long start = millis();
    while (!done && (millis() - start) < 1200) {
      if (xSemaphoreTake(_usbLock, pdMS_TO_TICKS(20)) == pdTRUE) {
        usb_host_client_handle_events(_clientHandle, 10);
        xSemaphoreGive(_usbLock);
      }
      delay(1);
    }
  }

  bool success = done && transfer->status == USB_TRANSFER_STATUS_COMPLETED;
  usb_host_transfer_free(transfer);

  if (success) {
    Serial.println("[USB] 打印机已重置");
    _state = PRINTER_READY;
  }
  return success;
}

// ------------------------------------------------------------
// 型号相关查询
// ------------------------------------------------------------
String UsbPrinter::getDriverHint() const {
  return _model ? String(_model->driverHint) : String("");
}

bool UsbPrinter::isHostBased() const {
  return _model ? _model->hostBased : false;
}
