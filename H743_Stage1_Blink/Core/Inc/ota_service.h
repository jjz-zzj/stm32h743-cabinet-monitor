#ifndef __OTA_SERVICE_H
#define __OTA_SERVICE_H

#include "main.h"
#include "ota_shared.h"
#include <stdint.h>

// 编译期由 Keil Target 宏注入，缺省为 Slot A v1.0.0
#ifndef APP_SLOT_ADDR
#define APP_SLOT_ADDR  SLOT_A_ADDR
#endif

#ifndef APP_FW_VER
#define APP_FW_VER     "1.0.0"
#endif

#define APP_CUR_SLOT   ((APP_SLOT_ADDR == SLOT_B_ADDR) ? SLOT_ID_B : SLOT_ID_A)

// FreeRTOS 启动健康后调用：若当前处于 TRIAL 试跑态，确认升级成功并转正为 NORMAL 活动槽
void     OTA_ConfirmBootIfTrial(void);

// 处理一帧完整二进制 OTA 请求（TCP :6000 与 USART2 串口共用），返回需发送的响应帧字节数
uint16_t OTA_ProcessBinaryFrame(const uint8_t *rx, uint16_t rx_len, uint8_t *tx, uint16_t max_tx);

// 若收到 FINISH 且写入 TRIAL 元数据成功，由通信层发完 ACK 后调用此函数执行安全复位
uint8_t  OTA_IsRebootPending(void);
void     OTA_ExecuteReboot(void);

// 供 Web 与彩屏读取当前运行槽位 ('A'/'B')、版本与 OTA 统计
char        OTA_GetCurrentSlotChar(void);
const char *OTA_GetCurrentVersion(void);
void        OTA_GetStats(uint32_t *ota_cnt, uint32_t *rb_cnt, uint32_t *boot_state);

#endif /* __OTA_SERVICE_H */
