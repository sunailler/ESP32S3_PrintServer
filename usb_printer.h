#ifndef USB_PRINTER_H
#define USB_PRINTER_H

#include <Arduino.h>
#include "usb/usb_host.h"
#include "printer_models.h"
#include "config.h"

// USB Printer Class 定义
#define USB_CLASS_PRINTER       0x07
#define USB_SUBCLASS_PRINTER    0x01
#define USB_PROTOCOL_UNIDIR     0x01  // 单向
#define USB_PROTOCOL_BIDIR      0x02  // 双向
#define USB_PROTOCOL_1284_DATA  0x03  // IEEE 1284.4 数据（不是打印通道）
#define USB_PROTOCOL_1284_CMD   0x04  // IEEE 1284.4 命令

// USB Printer Class 请求
#define USB_PRINTER_GET_DEVICE_ID   0x00
#define USB_PRINTER_GET_PORT_STATUS 0x01
#define USB_PRINTER_SOFT_RESET      0x02

// 打印机状态
enum PrinterState {
  PRINTER_DISCONNECTED,
  PRINTER_CONNECTED,
  PRINTER_READY,
  PRINTER_BUSY,
  PRINTER_ERROR
};

class UsbPrinter {
public:
  UsbPrinter();

  // 初始化 USB Host
  bool begin();

  // 主循环处理（需在 task 中持续呼叫）
  void task();

  // ---- 打印作业边界 ----
  // 作业开始：检查端口状态、清理上一次残留的端点 halt / 状态字节
  bool beginJob();
  // 作业结束：清空状态端点、等待打印机回到空闲
  bool endJob();

  // 传送数据到打印机（阻塞直到送完或出错；返回实际送出字节数，-1 表示未就绪）
  int sendData(const uint8_t* data, size_t length);

  // 打印机状态
  PrinterState getState() const { return _state; }
  bool isConnected() const { return _state >= PRINTER_CONNECTED; }
  bool isReady() const { return _state == PRINTER_READY; }
  bool isJobActive() const { return _jobActive; }

  // 打印机信息
  String getDeviceId() const { return _deviceId; }
  String getManufacturer() const { return _manufacturer; }
  String getProduct() const { return _product; }
  String getDriverHint() const;
  bool   isHostBased() const;
  String getPortStatusText() const;
  uint32_t getIoErrors() const { return _ioErrors; }
  uint16_t getChunkSize() const { return _chunkSize; }

  // 软件重置
  bool softReset();

private:
  PrinterState _state;
  String _deviceId;
  String _manufacturer;
  String _product;
  const PrinterModelInfo* _model;

  // USB Host 相关
  usb_host_client_handle_t _clientHandle;
  usb_device_handle_t _deviceHandle;
  uint8_t  _epOut;       // Bulk OUT 端点地址
  uint8_t  _epIn;        // Bulk IN 端点地址（双向机型才有）
  uint16_t _epOutMPS;    // Bulk OUT 最大封包大小
  uint8_t  _ifaceNum;    // 接口编号
  uint8_t  _ifaceProto;  // 接口协议（1=单向 2=双向）

  // 传输与作业状态
  usb_transfer_t* _txTransfer;  // 复用的 Bulk OUT 传输（避免每包 malloc）
  uint16_t _chunkSize;
  volatile bool _txInFlight;    // 传输已提交、回调未到
  volatile usb_transfer_status_t _txStatus;
  volatile int  _txActual;
  bool     _jobActive;
  uint8_t  _portStatus;
  bool     _portStatusValid;
  uint32_t _ioErrors;
  unsigned long _lastStatusPoll;
  unsigned long _errorSince;   // 进入 ERROR 态的时间（0=未计时）
  SemaphoreHandle_t _usbLock;   // client_handle_events 串行化

  // 内部方法
  static void _clientEventCallback(const usb_host_client_event_msg_t* eventMsg, void* arg);
  static void _txCallback(usb_transfer_t* transfer);
  void _handleClientEvent(const usb_host_client_event_msg_t* eventMsg);
  bool _openDevice(uint8_t devAddr);
  bool _findPrinterInterface();
  bool _claimInterface();
  bool _allocTxTransfer();
  void _freeTxTransfer();
  void _closeDevice();
  bool _getDeviceId();
  int  _writeChunk(const uint8_t* data, size_t length);
  void _drainStatus();
  bool _readPortStatus();
  bool _clearHalt(uint8_t epAddr);
};

#endif // USB_PRINTER_H
