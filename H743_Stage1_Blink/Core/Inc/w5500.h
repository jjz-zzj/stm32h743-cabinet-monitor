#ifndef __W5500_H
#define __W5500_H

#include "main.h"
#include <stdint.h>

// 反客 FK743M2-IIT6 专属无冲突 W5500 控制引脚映射
// SPI2: PB13(SCK), PB14(MISO), PB15(MOSI)
// 控制脚: PB12(SCS), PD3(RST), PD4(INT)
#define W5500_CS_LOW()    HAL_GPIO_WritePin(GPIOB, GPIO_PIN_12, GPIO_PIN_RESET)
#define W5500_CS_HIGH()   HAL_GPIO_WritePin(GPIOB, GPIO_PIN_12, GPIO_PIN_SET)
#define W5500_RST_LOW()   HAL_GPIO_WritePin(GPIOD, GPIO_PIN_3,  GPIO_PIN_RESET)
#define W5500_RST_HIGH()  HAL_GPIO_WritePin(GPIOD, GPIO_PIN_3,  GPIO_PIN_SET)

// 固定工业局域网静态 IP 配置（独立网段，不与校园网/WiFi冲突）
#define W5500_IP_0        192
#define W5500_IP_1        168
#define W5500_IP_2        10
#define W5500_IP_3        100

#define W5500_MODBUS_PORT 502   // Socket 0: 工业标准 Modbus-TCP 端口
#define W5500_HTTP_PORT   80    // Socket 1: 嵌入式实时 Web 监控端口

// 初始化 W5500（硬件复位 + 校验 VERSIONR==0x04 + 写入 MAC/IP/掩码/网关）
// 返回 0 表示成功；非 0 表示 SPI 通信失败（返回读到的版本字节）
uint8_t W5500_Init(SPI_HandleTypeDef *hspi);

// 查询物理网线是否连通（1=已插网线 Link Up，0=未连接 Link Down）
uint8_t W5500_IsLinkUp(void);

// 非阻塞轮询服务（放入 while(1) 主循环即可）：
// 同时服务 Socket 0 (Modbus-TCP :502) 与 Socket 1 (Web :80)
// 共享 main.c 中的 mb_regs[5] 保持寄存器数组
void W5500_PollServices(uint16_t *mb_regs, uint16_t reg_count);

#endif /* __W5500_H */
