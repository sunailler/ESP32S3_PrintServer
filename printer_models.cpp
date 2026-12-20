#include "printer_models.h"

// 已知机型表
static const PrinterModelInfo kModels[] = {
  // ---- HP LaserJet Pro M1136 MFP（本次新增支持）----
  {
    HP_M1136_VID, HP_M1136_PID,
    "HP",
    "LaserJet Pro M1136 MFP",
    "Windows: HP 官方 M1130/M1210 驱动 + TCP/IP RAW 9100；macOS: 需 foo2zjs/foo2xqx 渲染",
    true,   // hostBased（ZJS）
    true,   // readStatus（Protocol 2 双向）
    false,  // zlpAtEndOfJob（ZJS 流自带结束包）
    16384   // chunkSize
  },
  // ---- Brother HL-1110（原项目机型）----
  {
    BROTHER_HL1110_VID, BROTHER_HL1110_PID,
    "Brother",
    "HL-1110 series",
    "Windows/macOS: Brother HL-1110 官方驱动 + TCP/IP RAW 9100",
    true,
    false,
    false,
    16384
  },
  {
    BROTHER_HL1110_VID, 0x0074,
    "Brother",
    "HL-1110 series",
    "Brother 官方驱动 + RAW 9100",
    true,
    false,
    false,
    16384
  },
  // 说明：M1132 / M1212nf / M1213 / M1216 与 M1136 共用 03F0:042A 这一族 PID，
  //       命中下面这条即按 M1130/M1210 系列处理。
};

const PrinterModelInfo* printerLookup(uint16_t vid, uint16_t pid) {
  for (size_t i = 0; i < sizeof(kModels) / sizeof(kModels[0]); i++) {
    if (kModels[i].vid == vid && kModels[i].pid == pid) {
      return &kModels[i];
    }
  }
  return nullptr;
}

const PrinterModelInfo* printerFallbackByVendor(uint16_t vid) {
  // HP：小尺寸 LaserJet 基本全是 ZJS 主机渲染，状态端点可选
  static PrinterModelInfo hpGeneric = {
    0x03F0, 0,
    "HP",
    "HP USB Printer (unknown PID)",
    "HP 官方驱动 + RAW 9100",
    true, true, false, 16384
  };
  if (vid == 0x03F0) return &hpGeneric;

  static PrinterModelInfo generic = {
    0, 0,
    "Unknown",
    "USB Printer",
    "使用机型自带驱动 + RAW 9100",
    false, false, false, 16384
  };
  return &generic;
}

String printerPortStatusText(uint8_t status) {
  // USB Printer Class 1.1 port status:
  //   bit0 保留 / bit1 Selected / bit2 Paper Empty / bit3 Not Error
  if (status == 0x00) return "未上报(0x00)";
  String s = "";
  s += (status & 0x02) ? "Selected" : "NotSelected";
  s += ",";
  s += (status & 0x04) ? "PaperEmpty" : "PaperOK";
  s += ",";
  s += (status & 0x08) ? "NoError" : "Error";
  char buf[10];
  snprintf(buf, sizeof(buf), " (0x%02X)", status);
  s += buf;
  return s;
}
