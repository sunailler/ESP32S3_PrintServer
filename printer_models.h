#ifndef PRINTER_MODELS_H
#define PRINTER_MODELS_H

#include <Arduino.h>

// ============================================================
// 打印机型号表
// 作用：按 VID/PID 识别机型，并给出该机型在本桥接器上的“怪癖参数”
// 说明：本设备只做 9100 端口 → USB Bulk 透传，
//       主机（PC）用什么驱动渲染，设备就转发什么数据。
// ============================================================

struct PrinterModelInfo {
  uint16_t    vid;
  uint16_t    pid;
  const char* manufacturer;
  const char* product;
  const char* driverHint;     // 主机端驱动提示（打印到串口日志用）
  bool        hostBased;      // true = 主机渲染型（ZJS/GDI），设备端无 PCL/PS
  bool        readStatus;     // true = 需要读 Bulk IN 状态端点（双向机型）
  bool        zlpAtEndOfJob;  // true = 作业结束时补一个零长度包
  uint16_t    chunkSize;      // 单次 Bulk OUT 传输大小（字节）
};

// HP LaserJet M1136 MFP（中国型号，与 M1132/M1213/M1216 同族）
//   USB VID:PID = 03F0:042A，复合设备（含扫描仪接口），打印接口为 Printer Class
//   打印语言：ZJS（Zenographics ZjStream，主机渲染），无 PCL / 无 PostScript
#define HP_M1136_VID  0x03F0
#define HP_M1136_PID  0x042A

// Brother HL-1110（原项目默认机型）
#define BROTHER_HL1110_VID 0x04F9
#define BROTHER_HL1110_PID 0x002D

// 查表：返回匹配的型号信息；未知名型返回 nullptr
const PrinterModelInfo* printerLookup(uint16_t vid, uint16_t pid);

// 按 VID 做厂商兜底（HP 小机器基本都是主机渲染型）
const PrinterModelInfo* printerFallbackByVendor(uint16_t vid);

// HP 端口状态字节解码（USB Printer Class GET_PORT_STATUS）
String printerPortStatusText(uint8_t status);

#endif // PRINTER_MODELS_H
