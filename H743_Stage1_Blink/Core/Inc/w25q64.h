#ifndef __W25Q64_H
#define __W25Q64_H

#include "main.h"
#include <stdint.h>

// 32 字节严格对齐的告警黑匣子日志条目（256 字节页内整除 8 条，绝不跨页编程）
typedef struct {
  uint32_t magic;      // 有效标记: 0x414C4D31 ("ALM1")
  uint32_t seq;        // 递增序号（跨断电保持）
  uint32_t uptime_s;   // 触发时的系统运行秒数
  int16_t  temp_10;    // 温度 x10
  uint16_t humi_10;    // 湿度 x10
  uint16_t t_lim_10;   // 当时温度阈值 x10
  uint16_t h_lim_10;   // 当时湿度阈值 x10
  uint8_t  event_type; // 1=触发告警, 0=解除恢复
  uint8_t  reserved[11];
} AlarmLogEntry_t;     // sizeof == 32 bytes

typedef struct {
  uint8_t  ready;      // 1=W25Q64 自检通过
  uint8_t  jedec[3];   // Winbond W25Q64JV: EF 40 17
  uint32_t save_count; // 掉电保存阈值累计次数
  uint16_t log_count;  // 当前黑匣子有效日志条数 (0~128)
} W25Q64_Info_t;

// 初始化并自检板载 W25Q64JV（读 JEDEC ID + 扫描黑匣子现有条数），返回 0 成功
uint8_t  W25Q64_Init(QSPI_HandleTypeDef *hqspi);

// 从 Flash 扇区 0x7F0000 读取掉电保存的报警阈值（CRC-16 校验通过返回 1，否则返回 0）
uint8_t  W25Q64_LoadConfig(uint16_t *temp_hi_10, uint16_t *humi_hi_10);

// 将报警阈值持久化写入 Flash（仅值变化时擦写，保护 Flash 寿命），返回 0 成功
uint8_t  W25Q64_SaveConfig(uint16_t temp_hi_10, uint16_t humi_hi_10);

// 追加一条告警/恢复事件到黑匣子扇区 0x7F1000（免擦除直接追加，满 128 条自动回绕）
uint8_t  W25Q64_AppendLog(uint8_t event_type, int16_t temp_10, uint16_t humi_10,
                          uint16_t t_lim_10, uint16_t h_lim_10);

// 读取最近 max_cnt 条黑匣子日志（倒序：最新在前），返回实际读取条数
uint8_t  W25Q64_GetRecentLogs(AlarmLogEntry_t *out, uint8_t max_cnt);

// 清空黑匣子扇区日志
uint8_t  W25Q64_ClearLogs(void);

// 获取 Flash 健康与统计信息
void     W25Q64_GetInfo(W25Q64_Info_t *info);

#endif /* __W25Q64_H */
