#ifndef CONFIG_H
#define CONFIG_H

// ============================================================
// ESP32-S3 WiFi Print Server — 配置文件
// 适用打印机：HP LaserJet Pro M1136 MFP（默认）/ Brother HL-1110
// 开发板：ESP32-S3-N16R8
//
// 说明：本机是 9100 端口 → USB Bulk 透传桥。
//       M1136 是 ZJS 主机渲染机型（无 PCL/PS），光栅化由 PC 端驱动完成，
//       设备只负责把驱动渲染好的字节流原样送到打印机。
// ============================================================

// --- WiFi 预设设定 ---
// 首次启动会进入 AP 模式让你设定，这里是备用默认值
#define DEFAULT_WIFI_SSID     ""
#define DEFAULT_WIFI_PASSWORD ""

// --- AP 模式设定（首次设定用）---
#define AP_SSID       "PrintServer-Setup"
#define AP_PASSWORD   "12345678"

// --- 打印服务器设定 ---
#define PRINTER_NAME       "HP_LaserJet_M1136_WiFi"
#define RAW_SOCKET_PORT    9100      // JetDirect/AppSocket 协议端口
#define WEB_SERVER_PORT    80        // Web 管理界面端口
#define MDNS_HOSTNAME      "hpm1136" // 可用 hpm1136.local 访问

// --- USB Host 设定 ---
#define USB_HOST_TASK_PRIORITY    5
#define USB_HOST_TASK_STACK_SIZE  4096

// 网络接收缓冲（PSRAM）。每轮最多读这么多再送 USB，不影响大作业
#define PRINT_BUFFER_SIZE         (32 * 1024)

// 单次 USB Bulk OUT 传输大小。HP/兄弟高速端点 MPS=512，16KB=32 个包
// 本版最关键改动：原版按 MPS(64B) 一个传输发，一份 ZJS 作业要几十万次
// 传输 + 每次 10ms 事件轮询，实测慢到几十分钟；改成 16KB 后是每页几百毫秒级。
#define PRINT_CHUNK_SIZE          (16 * 1024)

// 单次 USB 传输超时（打印机缓冲满时会 NAK，属于正常背压，给足时间）
#define USB_TX_TIMEOUT_MS         30000

// 作业结束等待打印机空闲的最长时间
#define USB_JOB_IDLE_TIMEOUT_MS   5000

// 作业结束后是否补一个零长度包（HP ZJS/兄弟都不需要，默认关闭）
#define USB_SEND_ZLP_AT_EOP       0

// 打印机不在线时，等待它上线的最长时间（超时才丢数据）
#define PRINTER_WAIT_TIMEOUT_MS   15000

// 打印中每隔多久读一次状态端点 / 端口状态
#define STATUS_POLL_INTERVAL_MS   2000

// --- 状态 LED（可选）---
#define LED_PIN           2       // 板载 LED（依你的板子调整）
#define LED_WIFI_OK       1       // WiFi 已连线
#define LED_PRINTING      2       // 打印中
#define LED_ERROR         3       // 错误

// --- OTA 更新 ---
#define OTA_HOSTNAME      "printserver"
#define OTA_PASSWORD      ""      // 留空表示不需密码

// --- 看门狗 ---
#define WDT_TIMEOUT_SEC   30      // 看门狗超时秒数

// --- NVS 存储键名 ---
#define NVS_NAMESPACE     "printsvr"
#define NVS_KEY_SSID      "wifi_ssid"
#define NVS_KEY_PASS      "wifi_pass"
#define NVS_KEY_HOSTNAME  "hostname"

#endif // CONFIG_H
