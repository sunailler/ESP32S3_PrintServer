#ifndef PRINT_SERVER_H
#define PRINT_SERVER_H

#include <Arduino.h>
#include <WiFi.h>
#include "usb_printer.h"
#include "config.h"

// 打印工作状态
struct PrintJob {
  bool active;
  size_t bytesReceived;
  size_t bytesSent;
  unsigned long startTime;
  String clientIP;
};

class PrintServer {
public:
  PrintServer(UsbPrinter& printer);

  // 启动 Raw Socket 服务器（Port 9100）
  bool begin();

  // 主循环处理
  void task();

  // 取得目前打印工作信息
  PrintJob getCurrentJob() const { return _currentJob; }
  uint32_t getTotalJobs() const { return _totalJobs; }
  uint32_t getTotalBytes() const { return _totalBytes; }
  uint32_t getFailedJobs() const { return _failedJobs; }
  String   getLastError() const { return _lastError; }

private:
  UsbPrinter& _printer;
  WiFiServer _server;
  WiFiClient _client;
  PrintJob _currentJob;

  uint32_t _totalJobs;
  uint32_t _totalBytes;
  uint32_t _failedJobs;
  String   _lastError;

  // PSRAM 缓冲区
  uint8_t* _buffer;
  size_t _bufferSize;

  // 作业状态
  bool _jobStarted;           // 已调用 beginJob()
  unsigned long _waitStart;   // 等待打印机就绪的起点
  size_t _lastReport;         // 上次进度的字节数

  void _acceptClient();
  void _handleClient();
  void _finishJob();
  void _abortJob(const String& reason);
};

#endif // PRINT_SERVER_H
