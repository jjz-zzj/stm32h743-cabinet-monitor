#ifndef __APP_RTOS_H
#define __APP_RTOS_H

#include "main.h"
#include "cmsis_os2.h"
#include <stdint.h>

// 在 StartDefaultTask 中调用此函数：
// 1. 创建 g_dataMutex 与 g_uartMutex 互斥量
// 2. 创建 3 个解耦工业实时任务：Task_Comm / Task_Sensor / Task_UI
// 3. 当前线程接管为 Task_Supervisor：驱动声光告警 + 多任务联合心跳喂狗 (IWDG1)
void CabinetRTOS_StartAndSupervise(void);

#endif /* __APP_RTOS_H */
