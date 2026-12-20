#include "print_server.h"
#include "esp_task_wdt.h"   // esp_task_wdt_reset()：大作业传输时喂狗

PrintServer::PrintServer(UsbPrinter& printer)
  : _printer(printer),
    _server(RAW_SOCKET_PORT),
    _totalJobs(0), _totalBytes(0), _failedJobs(0),
    _buffer(nullptr), _bufferSize(0),
    _jobStarted(false), _waitStart(0), _lastReport(0) {
  _currentJob = {false, 0, 0, 0, ""};
}

bool PrintServer::begin() {
  // 在 PSRAM 中分配接收缓冲
  _bufferSize = PRINT_BUFFER_SIZE;
  _buffer = (uint8_t*)ps_malloc(_bufferSize);

  if (_buffer == nullptr) {
    _bufferSize = 8192;
    _buffer = (uint8_t*)malloc(_bufferSize);
    Serial.println("[Print] ⚠ PSRAM 不可用，使用 8KB 缓冲");
  } else {
    Serial.printf("[Print] ✓ 已在 PSRAM 分配 %dKB 缓冲\n", _bufferSize / 1024);
  }

  if (_buffer == nullptr) {
    Serial.println("[Print] ✗ 无法分配缓冲！");
    return false;
  }

  _server.begin();
  _server.setNoDelay(true);
  Serial.printf("[Print] ✓ Raw Socket 服务器已启动，端口: %d\n", RAW_SOCKET_PORT);
  return true;
}

void PrintServer::task() {
  _acceptClient();

  if (_client && _client.connected()) {
    _handleClient();
  } else if (_currentJob.active) {
    _finishJob();
  }
}

void PrintServer::_acceptClient() {
  if (!_server.hasClient()) return;

  WiFiClient incoming = _server.accept();
  if (!incoming) return;

  if (_client && _client.connected()) {
    Serial.printf("[Print] 拒绝来自 %s 的连接（打印中）\n",
                  incoming.remoteIP().toString().c_str());
    incoming.stop();
    return;
  }

  // 上一个连接残留的对象先清掉
  if (_client) _client.stop();

  _client = incoming;
  _client.setNoDelay(true);
  _client.setTimeout(10);   // 秒级读超时，防止死等

  _currentJob = {true, 0, 0, millis(), _client.remoteIP().toString()};
  _jobStarted = false;
  _waitStart = millis();
  _lastReport = 0;

  Serial.printf("[Print] ← 新打印作业，来自 %s\n", _currentJob.clientIP.c_str());
}

void PrintServer::_handleClient() {
  // 1. 打印机没就绪：先不读数据（TCP 窗口自然背压），等它上线
  if (!_printer.isReady()) {
    if (!_jobStarted && (millis() - _waitStart) > PRINTER_WAIT_TIMEOUT_MS) {
      _abortJob("打印机未就绪，等待超时");
    }
    return;
  }

  // 2. 作业开始（检查端口状态 / 清理状态端点）
  if (!_jobStarted) {
    if (_currentJob.bytesReceived == 0 && !_client.available()) {
      return;   // 客户端刚连上还没发数据，先不打扰打印机
    }
    if (!_printer.beginJob()) {
      _abortJob("beginJob 失败（USB 忙或未就绪）");
      return;
    }
    _jobStarted = true;
    Serial.printf("[Print] 开始转发到 %s\n", _printer.getProduct().c_str());
  }

  // 3. 读一块送一块（流式，不做整包缓存，再大的作业也不爆内存）
  while (_client.available()) {
    size_t avail = _client.available();
    size_t toRead = avail < _bufferSize ? avail : _bufferSize;

    int n = _client.read(_buffer, toRead);
    if (n <= 0) break;

    _currentJob.bytesReceived += n;

    int sent = _printer.sendData(_buffer, n);
    if (sent != n) {
      char msg[96];
      snprintf(msg, sizeof(msg), "USB 传输中断（已送 %u / %u 字节，IO 错误 %u 次）",
               (unsigned)(sent > 0 ? sent : 0), (unsigned)n,
               (unsigned)_printer.getIoErrors());
      _abortJob(String(msg));
      return;
    }
    _currentJob.bytesSent += sent;

    // 每 100KB 报一次进度
    if (_currentJob.bytesSent - _lastReport >= (100 * 1024)) {
      _lastReport = _currentJob.bytesSent;
      Serial.printf("[Print] 进度: %u KB\n", (unsigned)(_currentJob.bytesSent / 1024));
    }

    esp_task_wdt_reset();
    yield();
  }
}

void PrintServer::_finishJob() {
  bool wasStarted = _jobStarted;
  _jobStarted = false;

  if (wasStarted) {
    _printer.endJob();
  }

  unsigned long elapsed = millis() - _currentJob.startTime;

  // 空连接（驱动探测端口、telnet 测试）不算作业
  if (_currentJob.bytesReceived > 0) {
    _totalJobs++;
    _totalBytes += _currentJob.bytesReceived;
    Serial.printf("[Print] ✓ 作业完成: %u 字节, 耗时 %lums\n",
                  (unsigned)_currentJob.bytesReceived, elapsed);
  } else {
    Serial.printf("[Print] 空连接结束（%s）\n", _currentJob.clientIP.c_str());
  }

  _currentJob.active = false;
  _client.stop();
}

void PrintServer::_abortJob(const String& reason) {
  _failedJobs++;
  _lastError = reason;
  Serial.printf("[Print] ✗ 作业失败: %s\n", reason.c_str());

  if (_jobStarted) {
    _printer.endJob();
    _jobStarted = false;
  }

  _currentJob.active = false;
  _client.stop();
}
