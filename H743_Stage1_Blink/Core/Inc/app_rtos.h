#ifndef __APP_RTOS_H
#define __APP_RTOS_H

#include "main.h"
#include "cmsis_os2.h"
#include <stdint.h>

// FreeRTOS 与看门狗在线诊断数据结构（供 Web 控制台实时展示）
typedef struct {
  uint32_t uptime_s;
  uint32_t wdg_feeds;
  uint32_t free_heap;
  uint32_t min_free_heap;
  uint32_t stack_free_bytes[4]; // [0]Comm, [1]Sensor, [2]UI, [3]Supervisor
} CabinetDiag_t;

// 在 StartDefaultTask 中调用此函数：
// 1. 创建 g_dataMutex 与 g_uartMutex 互斥量
// 2. 创建 3 个解耦工业实时任务：Task_Comm / Task_Sensor / Task_UI
// 3. 当前线程接管为 Task_Supervisor：驱动声光告警 + 多任务联合心跳喂狗 (IWDG1)
void CabinetRTOS_StartAndSupervise(void);

// 获取 FreeRTOS 运行时堆余量、各任务栈高水位与联合看门狗喂狗计数
void CabinetRTOS_GetDiag(CabinetDiag_t *out);

#endif /* __APP_RTOS_H */
