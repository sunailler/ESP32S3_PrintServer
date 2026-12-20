# ESP32-S3 WiFi 打印服务器 — 完整指南（HP M1136 版）

> 用一块 ESP32-S3，把只有 USB 的 **HP LaserJet Pro M1136 MFP**（或 Brother HL-1110）变成 WiFi 网络打印机。
> 原理一句话：**电脑上的驱动负责渲染，ESP32 只负责把字节流 1:1 送到 USB 口**（9100 → USB Bulk 透传）。

---

## 0. 先看懂这张图（决定你能不能打出来）

```
┌──────────────┐    WiFi/9100    ┌──────────────┐    USB    ┌──────────────┐
│  电脑(驱动)   │ ─── 原始字节流 ─►│  ESP32-S3    │ ────────► │  M1136       │
│ 渲染成 ZJS    │                 │ 透传，不解析  │   Bulk    │ 只会说 ZJS    │
└──────────────┘                 └──────────────┘           └──────────────┘
```

- **渲染在电脑上**：M1136 没有 PCL/PostScript，驱动把它渲染成 ZJS（ZjStream）字节流。
- **ESP32 不参与排版**：收到什么发什么，所以驱动选错 → 出白纸/乱码，跟板子无关。
- **iPhone/iPad 直连不行**：AirPrint 发的是 PDF/URF，没有驱动就没有 ZJS。要手机打印，见第 6 节“Mac 共享队列”。

---

## 1. 硬件

| 项目 | 规格 | 备注 |
|---|---|---|
| 开发板 | ESP32-S3-N16R8（双 Type-C，16MB Flash / 8MB PSRAM） | 8MB PSRAM 是硬要求 |
| 打印机 | HP LaserJet Pro M1136 MFP（USB `03F0:042A`） | 也兼容 Brother HL-1110 |
| OTG 转接头 | Type-C 公 → USB-A 母，**必须支持 Host/OTG** | 普通充电头不能用 |
| 带供电 USB HUB | 5V/2A 独立供电 | **强烈建议**，M1136 启动电流大 |
| USB 打印机线 | A 公 → B 公 | 打印机原装线即可 |
| 5V 电源 | 手机充电器 + Type-C 线 | 给 ESP32 供电 |

### 接线

```
ESP32-S3（标 USB 的口）── OTG 转接头 ── 带供电 HUB ── USB 打印机线 ── M1136
ESP32-S3（标 UART/COM 的口）── 5V 电源（烧录时接电脑）
```

> ⚠️ 两个口别接反：**USB 口做 Host（接打印机）**，**UART 口供电/烧录**。
> ⚠️ 不加供电 HUB 的典型症状：串口里反复 `[USB] 检测到新设备` / `[USB] 设备已断开`。

---

## 2. 软件与烧录

### 2.1 装 Arduino IDE + ESP32 支持

1. 安装 [Arduino IDE 2.x](https://www.arduino.cc/en/software)
2. `File → Preferences → Additional Board Manager URLs` 加：
   ```
   https://espressif.github.io/arduino-esp32/package_esp32_index.json
   ```
3. `Tools → Board → Boards Manager` 搜 `esp32`，安装 **esp32 by Espressif Systems**（3.3.x 实测可用）

### 2.2 开发板选项（照抄，别改）

| 选项 | 值 |
|---|---|
| Board | ESP32S3 Dev Module |
| **USB Mode** | **USB-OTG (TinyUSB)** ← 不选这个 USB Host 起不来 |
| USB CDC On Boot | Disabled |
| PSRAM | OPI PSRAM |
| Flash Size | 16MB (128Mb) |
| Partition Scheme | 16M Flash (3MB APP/9.9MB FATFS) |
| Upload Mode | UART0 / Hardware CDC |

### 2.3 打开工程

用 Arduino IDE 打开 `ESP32S3_PrintServer.ino`，同目录文件会自动作为分页载入，确认这些都在：

`config.h` / `usb_printer.*` / `printer_models.*` / `print_server.*` / `web_ui.*` / `wifi_manager.*`

> `printer_models.h/.cpp` 是 v1.1 新增的型号表（VID/PID → 机型与怪癖），少了它编译会报找不到头文件。

### 2.4 烧录

1. Type-C 线接 **UART 口**
2. 点 `Upload`
3. 失败时：按住 **BOOT** → 按一下 **RST** → 松开 RST → 等 2 秒 → 松开 BOOT，再点 Upload

---

## 3. 首次上电

### 3.1 确认打印机被识别

串口监视器 115200，插入打印机后应看到（M1136 实测形态）：

```
[USB] 检测到新设备，地址: 1
[USB] VID: 0x03F0, PID: 0x042A
[USB] 厂商: HP
[USB] 型号: LaserJet Pro M1136 MFP   (Windows: HP 官方 M1130/M1210 驱动 + TCP/IP RAW 9100...)
[USB] 提示: 该机型为主机渲染（ZJS/GDI），PC 端必须装对应驱动
[USB] 接口 #0 alt=0 class=0x07 sub=0x01 proto=0x02 端点数=2
[USB] 接口 #1 alt=0 class=0xFF sub=0x00 proto=0x00 端点数=0
[USB] 接口 #2 alt=0 class=0x07 sub=0x01 proto=0x02 端点数=2
[USB] 选用打印接口 #2（proto=2），Bulk OUT=0x02 MPS=512，Bulk IN=0x81
[USB] Bulk OUT 缓冲区: 16384 字节
[USB] ✓ 打印机就绪（LaserJet Pro M1136 MFP，单次传输 16384 字节）
```

**看三件事**：有没有 `VID/PID`、选的接口有没有 `Bulk OUT`、最后有没有 `✓ 打印机就绪`。
接口编号因机器而异（有的只有 1 个打印接口），只要最后一行选了带 **OUT** 的那个就对了。

### 3.2 配 WiFi

1. 手机/电脑连 WiFi **`PrintServer-Setup`**，密码 **`12345678`**
2. 浏览器开 `http://192.168.4.1`
3. `Scan` 扫网络 → 选你的 2.4G WiFi → 输密码 → `Connect`
4. 页面会给出新 IP，同时有了 `http://hpm1136.local`

---

## 4. Windows 打印设置（推荐路线）

1. **先装驱动**：HP 官方 `LaserJet_M1130_M1210` 完整驱动包（HP 官网 → 支持 → 软件与驱动），USB 直连装一次最省心，装完可以拔掉 USB。
2. **关掉 HP Smart Install**：M1136 插 USB 时会把自己伪装成 U 盘推销驱动；`控制面板 → 程序和功能` 里如有 `HP Smart Install` 就卸载，否则会跟网络端口抢设备。
3. 加端口与打印机：
   - `控制面板 → 设备和打印机 → 添加打印机 → 我需要的打印机不在列表中`
   - 选 `通过 TCP/IP 地址或主机名添加打印机`
   - 设备类型 `TCP/IP Device`
   - 主机名/IP：`hpm1136.local` 或 ESP32 的 IP
   - 端口：`自定义 → Raw → 9100`（**不要选 LPR**）
   - 驱动：`HP` → `HP LaserJet Professional M1130/M1210 MFP Series`
     （**别选** Generic / MS Publisher Imagesetter / HP LaserJet 通用 PCL —— 这台机器听不懂 PCL）
4. 打印测试页。

### 只验证通道（不验证打印内容）

```powershell
Test-NetConnection 192.168.1.50 -Port 9100     # TcpTestSucceeded : True 即通道 OK
```

> 用 `telnet`/`nc` 敲一行字**不会出纸**，因为 M1136 只认 ZJS 流。别拿这个判断故障。

### Windows 的常见误报

HP 主机渲染驱动通过 DOT4 取状态，走 RAW 端口取不到，可能弹“打印机无响应/无法获取状态”，**但纸照样出**。
判断标准看 Web 管理页的 `Last Error` 和 `IO Errors`，不看 Windows 弹窗。

---

## 5. Linux 打印设置

```bash
# 方案 A：HPLIP（需要 HP 专有插件）
sudo apt install hplip
hp-setup -i            # 选 Network，hostname 填 ESP32 IP，端口 9100
sudo hp-plugin -i      # 提示需要插件时执行

# 方案 B：foo2zjs（免插件，同族 ZJS 渲染）
sudo apt install printer-driver-foo2zjs
lpadmin -p M1136WiFi -E -v socket://192.168.1.50:9100 -m HP-LaserJet_Pro_P1102.ppd
lp -d M1136WiFi /etc/hosts
```

---

## 6. macOS 打印设置（必须多一步渲染）

macOS **没有** M1136 驱动（HP 只为这台机器出了 Windows 驱动），必须让 Mac 自己把页面渲染成 ZJS：

```bash
brew install foo2zjs
ls /opt/homebrew/share/cups/model/ | grep -i 'P1102\|M1120\|M1132'

lpadmin -p M1136WiFi -E \
        -v socket://192.168.1.50:9100 \
        -P /opt/homebrew/share/cups/model/HP-LaserJet_Pro_P1102.ppd
lpoptions -d M1136WiFi
lp -d M1136WiFi /etc/hosts
```

- PPD 先用 `HP-LaserJet_Pro_P1102.ppd`（同族 ZJS 机型，M1132/M1136 社区验证可用），不行换 `HP-LaserJet_M1120_MFP.ppd`。
- 质量选 600 dpi；1200 dpi 是驱动插值，慢很多。

**想让 iPhone/iPad 也能打**：在这台 Mac 上开 `系统设置 → 通用 → 共享 → 打印机共享`，手机走 AirPrint 打到 Mac 队列，由 Mac 渲染成 ZJS 再转发给 ESP32。
（瓶颈永远在"谁渲染"，不在桥本身。）

---

## 7. Web 管理界面

浏览器开 `http://hpm1136.local`（或 IP）：

| 区块 | 内容 |
|---|---|
| Printer | 连接/就绪状态、机型、**端口状态**（PaperOK/PaperEmpty/Error）、USB 分片大小、IO 错误数 |
| Print Job | 当前作业来源 IP、已接收字节、进度条 |
| WiFi | 状态、SSID、IP、信号强度、扫描与连接 |
| System | 运行时间、空闲 RAM/PSRAM、成功作业数、**失败作业数**、**最后错误**、重启按钮 |
| 驱动设置 | M1136 的 Windows / macOS 设置要点（可直接照做） |

---

## 8. 排错表

| 现象 | 原因 | 处理 |
|---|---|---|
| 串口一直“等待打印机连接” | OTG 头不是 Host 型 / 供电不足 | 换真 OTG 头，中间加带供电 HUB |
| 反复 `新设备 / 已断开` | M1136 启动电流大，5V 掉压 | 带供电 HUB，ESP32 用 UART 口独立供电 |
| 有 `✓ 打印机就绪` 但打印无反应 | 驱动选成 PCL/PS/通用驱动 | 必须 HP M1130/M1210 驱动（ZJS） |
| 出白纸 / 打半页停住 | USB 传输中断（IO Errors 增长） | 看 `Last Error`；换短线、换 HUB 口、查供电 |
| 串口 `Bulk OUT 超时` | 打印机休眠 / 卡纸 / 被拔线 | 断电重插打印机；`USB_TX_TIMEOUT_MS` 可加大 |
| Web 显示 `PaperEmpty` | 缺纸 | 装纸重打；有机器不上报状态，显示“未上报”属正常 |
| macOS 队列一直“正在打印” | PPD 选成 PS/PCL | 换 `HP-LaserJet_Pro_P1102.ppd`，确认 filter 是 foo2xqx |
| iPhone 搜不到打印机 | 桥不提供 AirPrint/IPP | Mac 上共享队列，见第 6 节 |
| 打完 Web 一直显示作业中 | 客户端没关连接 | 驱动关连接即结束；卡住点 Restart |
| 上传固件失败 | BOOT/RST 时序 | 按住 BOOT → 点 RST → 松 RST → 2 秒后松 BOOT |

---

## 9. 参数调整（`config.h`）

| 宏 | 默认 | 作用 |
|---|---|---|
| `PRINT_CHUNK_SIZE` | 16384 | 单次 USB 传输大小；白页/超时可试 8192 |
| `PRINT_BUFFER_SIZE` | 32768 | 网络接收缓冲（PSRAM） |
| `USB_TX_TIMEOUT_MS` | 30000 | 单次传输超时；慢速大图页可加到 60000 |
| `USB_JOB_IDLE_TIMEOUT_MS` | 5000 | 作业结束等空闲时间 |
| `PRINTER_WAIT_TIMEOUT_MS` | 15000 | 打印机没就绪时等它上线 |
| `STATUS_POLL_INTERVAL_MS` | 2000 | 打印中读状态端点间隔 |
| `USB_SEND_ZLP_AT_EOP` | 0 | 作业末尾补零长度包（ZJS 不需要，别开） |
| `MDNS_HOSTNAME` | `hpm1136` | 访问地址 `hpm1136.local` |
| `AP_SSID` / `AP_PASSWORD` | `PrintServer-Setup` / `12345678` | 配网 AP |
| `RAW_SOCKET_PORT` | 9100 | 打印端口 |

---

## 10. 日常维护

- **OTA**：Arduino IDE 的 Port 列表里会出现 `printserver`（网络），可无线更新固件。
- **重启**：Web 页 `Restart Device`，或拔插 UART 电源。
- **换环境**：换 WiFi 就在 Web 页重新 Scan + Connect；只要 SSID 密码变了才需要重配。

---

## 附录：Brother HL-1110

同一份固件直接支持（型号表自动识别 `04F9:002D`），设置流程相同，区别只有两点：

1. Windows 驱动选 Brother HL-1110 官方驱动；macOS 有官方驱动，不需要 foo2zjs。
2. 端口同样用 Raw 9100。

---

*原始版本：2026-05-20（Brother HL-1110）*
*本版：2026-12，新增 HP LaserJet Pro M1136 支持（v1.1）*
