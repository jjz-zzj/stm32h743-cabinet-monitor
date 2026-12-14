#include "app_rtos.h"
#include "FreeRTOS.h"
#include "ili9341.h"
#include "w5500.h"
#include "w25q64.h"
#include "ota_service.h"
#include <stdio.h>

// ==================== 引用 main.c 中的外设句柄与共享数据 ====================
extern I2C_HandleTypeDef  hi2c1;
extern IWDG_HandleTypeDef hiwdg1;

extern uint16_t           mb_regs[];
extern volatile uint16_t  mb_rx_len;
extern volatile uint32_t  mb_last_rx_tick;
extern void               Modbus_Process(void);

#define MODBUS_REG_COUNT  5
#define SHT30_ADDR        (0x44 << 1)

// 声光执行器电平极性（与前期实测完全一致）
#define BUZZER_ON         GPIO_PIN_SET
#define BUZZER_OFF        GPIO_PIN_RESET
#define RELAY_ON          GPIO_PIN_RESET
#define RELAY_OFF         GPIO_PIN_SET

// ==================== 多任务健康心跳掩码（联合看门狗核心） ====================
#define HB_BIT_COMM       (1U << 0)
#define HB_BIT_SENSOR     (1U << 1)
#define HB_BIT_UI         (1U << 2)
#define HB_ALL_MASK       (HB_BIT_COMM | HB_BIT_SENSOR | HB_BIT_UI)

static volatile uint32_t g_hb_mask = 0;
static volatile uint32_t g_wdg_feeds = 0;

static osThreadId_t g_hComm   = NULL;
static osThreadId_t g_hSensor = NULL;
static osThreadId_t g_hUI     = NULL;
static osThreadId_t g_hSup    = NULL;

void CabinetRTOS_GetDiag(CabinetDiag_t *out)
{
  if (!out) return;
  out->uptime_s            = HAL_GetTick() / 1000U;
  out->wdg_feeds           = g_wdg_feeds;
  out->free_heap           = (uint32_t)xPortGetFreeHeapSize();
  out->min_free_heap       = (uint32_t)xPortGetMinimumEverFreeHeapSize();
  out->stack_free_bytes[0] = g_hComm   ? osThreadGetStackSpace(g_hComm)   : 0;
  out->stack_free_bytes[1] = g_hSensor ? osThreadGetStackSpace(g_hSensor) : 0;
  out->stack_free_bytes[2] = g_hUI     ? osThreadGetStackSpace(g_hUI)     : 0;
  out->stack_free_bytes[3] = g_hSup    ? osThreadGetStackSpace(g_hSup)    : 0;
}

// ==================== 互斥量保护的共享系统状态结构体 ====================
typedef struct {
  float    temp;
  float    humi;
  float    temp_hi;
  float    humi_hi;
  uint8_t  alarm_flag;
  uint8_t  sensor_valid;
} CabinetState_t;

static CabinetState_t g_state = { 0.0f, 0.0f, 32.0f, 65.0f, 0, 0 };

static osMutexId_t g_dataMutex = NULL; // 保护 g_state 与 mb_regs[5]
static osMutexId_t g_uartMutex = NULL; // 保护 USART1 printf 日志输出不交错

// ==================== RTOS 友好型 SHT30 读取（转换期 osDelay 让出 CPU） ====================
static uint8_t SHT30_Read_RTOS(float *temp, float *humi)
{
  uint8_t cmd[2] = {0x24, 0x00};
  uint8_t buf[6] = {0};

  if (HAL_I2C_Master_Transmit(&hi2c1, SHT30_ADDR, cmd, 2, 100) != HAL_OK)
  {
    return 1;
  }

  // 关键 RTOS 优化：用 osDelay(20) 替代 HAL_Delay(20)，转换期间立刻切去跑网络和告警任务！
  osDelay(20);

  if (HAL_I2C_Master_Receive(&hi2c1, SHT30_ADDR, buf, 6, 100) != HAL_OK)
  {
    return 2;
  }

  uint16_t rawTemp = ((uint16_t)buf[0] << 8) | buf[1];
  uint16_t rawHumi = ((uint16_t)buf[3] << 8) | buf[4];

  *temp = -45.0f + 175.0f * (float)rawTemp / 65535.0f;
  *humi = 100.0f * (float)rawHumi / 65535.0f;
  return 0;
}

// ==================== 任务 1：通信任务（高优先级，5ms 周期） ====================
// 负责 W5500 以太网 (Modbus-TCP :502 + Web :80) 与 USART2 串口 Modbus-RTU
static void Task_Comm(void *argument)
{
  (void)argument;
  for (;;)
  {
    if (osMutexAcquire(g_dataMutex, 30) == osOK)
    {
      // 1. 服务 W5500 Socket 0 (Modbus-TCP) 与 Socket 1 (Web)
      W5500_PollServices(mb_regs, MODBUS_REG_COUNT);

      // 2. 服务 USART2 Modbus-RTU（15ms 静默判帧）
      if (mb_rx_len > 0 && (HAL_GetTick() - mb_last_rx_tick) >= 15)
      {
        Modbus_Process();
      }
      osMutexRelease(g_dataMutex);
    }

    g_hb_mask |= HB_BIT_COMM; // 上报通信任务存活心跳
    osDelay(5);
  }
}

// ==================== 任务 2：传感器采集与滞回判警任务（中高优先级，200ms 周期） ====================
static void Task_Sensor(void *argument)
{
  (void)argument;
  float t = 0.0f, h = 0.0f;

  for (;;)
  {
    if (SHT30_Read_RTOS(&t, &h) == 0)
    {
      uint8_t cur_alarm = 0;

      if (osMutexAcquire(g_dataMutex, 50) == osOK)
      {
        float t_hi = mb_regs[3] / 10.0f;
        float t_lo = t_hi - 1.5f;
        float h_hi = mb_regs[4] / 10.0f;
        float h_lo = h_hi - 5.0f;

        // 独立双通道工业滞回判警（Bit0=温度超限, Bit1=湿度超限, 0x03=双超限）
        uint8_t new_mask = g_state.alarm_flag;

        // 温度独立滞回判断
        if (!(new_mask & 0x01U) && (t > t_hi))       new_mask |=  0x01U;
        else if ((new_mask & 0x01U) && (t < t_lo))   new_mask &= (uint8_t)(~0x01U);

        // 湿度独立滞回判断
        if (!(new_mask & 0x02U) && (h > h_hi))       new_mask |=  0x02U;
        else if ((new_mask & 0x02U) && (h < h_lo))   new_mask &= (uint8_t)(~0x02U);

        if (new_mask != g_state.alarm_flag)
        {
          g_state.alarm_flag = new_mask;
          if (new_mask)
          {
            HAL_GPIO_WritePin(GPIOE, GPIO_PIN_4, RELAY_ON);
          }
          else
          {
            HAL_GPIO_WritePin(GPIOE, GPIO_PIN_4, RELAY_OFF);
            HAL_GPIO_WritePin(GPIOE, GPIO_PIN_3, BUZZER_OFF);
          }
          // 精确记录故障位图到 W25Q64 掉电黑匣子 (0=恢复, 1=温度超限, 2=湿度超限, 3=双超限)
          W25Q64_AppendLog(new_mask, (int16_t)(t * 10.0f), (uint16_t)(h * 10.0f), mb_regs[3], mb_regs[4]);
        }

        // 原子更新共享状态与 Modbus 保持寄存器
        g_state.temp         = t;
        g_state.humi         = h;
        g_state.temp_hi      = t_hi;
        g_state.humi_hi      = h_hi;
        g_state.sensor_valid = 1;

        mb_regs[0] = (uint16_t)((int16_t)(t * 10.0f));
        mb_regs[1] = (uint16_t)(h * 10.0f);
        mb_regs[2] = g_state.alarm_flag;

        cur_alarm = g_state.alarm_flag;
        osMutexRelease(g_dataMutex);
      }

      // 互斥保护 VOFA+ 三通道遥测打印
      if (osMutexAcquire(g_uartMutex, 50) == osOK)
      {
        printf("SHT30:%.2f,%.2f,%d\r\n", t, h, cur_alarm ? 100 : 0);
        osMutexRelease(g_uartMutex);
      }
    }
    else
    {
      if (osMutexAcquire(g_uartMutex, 50) == osOK)
      {
        printf("SHT30 Read Error!\r\n");
        osMutexRelease(g_uartMutex);
      }
    }

    g_hb_mask |= HB_BIT_SENSOR; // 上报传感器任务存活心跳
    osDelay(180); // 180ms + 内部 20ms 转换延时 = 精准 200ms 采样周期
  }
}

// ==================== 任务 3：2.8 寸彩屏 UI 独立刷新任务（中优先级，250ms 周期） ====================
static void Task_UI(void *argument)
{
  (void)argument;
  CabinetState_t snap;
  char rtos_tag[24];

  for (;;)
  {
    uint8_t valid = 0;
    if (osMutexAcquire(g_dataMutex, 50) == osOK)
    {
      snap  = g_state;
      valid = g_state.sensor_valid;
      osMutexRelease(g_dataMutex);
    }

    // 释放锁后再刷 SPI1 屏幕：彻底避免刷屏耗时阻塞网络与采集！
    if (valid)
    {
      CabinetUI_UpdateData(snap.temp, snap.humi, snap.alarm_flag, snap.temp_hi, snap.humi_hi);
    }

    // 在信息栏右侧实时显示 FreeRTOS 运行秒数与看门狗存活标识
    uint32_t uptime_s = HAL_GetTick() / 1000U;
    snprintf(rtos_tag, sizeof(rtos_tag), "RTOS:%05lus WDG", (unsigned long)uptime_s);
    ILI9341_DrawString(196, 148, rtos_tag, COLOR_GREEN, COLOR_DARKGREY, 1);

    g_hb_mask |= HB_BIT_UI; // 上报 UI 刷新任务存活心跳
    osDelay(250);
  }
}

// ==================== 任务 4（监督主任务）：声光告警驱动 + 多任务联合看门狗喂狗 ====================
void CabinetRTOS_StartAndSupervise(void)
{
  // 1. 创建两把互斥量（优先级继承防优先级反转）
  const osMutexAttr_t data_mtx_attr = {
    .name      = "dataMutex",
    .attr_bits = osMutexPrioInherit
  };
  const osMutexAttr_t uart_mtx_attr = {
    .name      = "uartMutex",
    .attr_bits = osMutexPrioInherit
  };
  g_dataMutex = osMutexNew(&data_mtx_attr);
  g_uartMutex = osMutexNew(&uart_mtx_attr);

  // 2. 创建 3 个解耦工作线程（各配 2048 字节栈，充裕支持浮点格式化与 SPI/I2C）
  const osThreadAttr_t comm_attr = {
    .name       = "Task_Comm",
    .stack_size = 512 * 4,
    .priority   = osPriorityHigh
  };
  const osThreadAttr_t sensor_attr = {
    .name       = "Task_Sensor",
    .stack_size = 512 * 4,
    .priority   = osPriorityAboveNormal
  };
  const osThreadAttr_t ui_attr = {
    .name       = "Task_UI",
    .stack_size = 512 * 4,
    .priority   = osPriorityNormal
  };

  g_hSup    = osThreadGetId();
  g_hComm   = osThreadNew(Task_Comm,   NULL, &comm_attr);
  g_hSensor = osThreadNew(Task_Sensor, NULL, &sensor_attr);
  g_hUI     = osThreadNew(Task_UI,     NULL, &ui_attr);

  if (osMutexAcquire(g_uartMutex, 50) == osOK)
  {
    printf("[FreeRTOS] 4 Tasks + 2 Mutexes + Joint IWDG1(4.0s) Started!\r\n");
    osMutexRelease(g_uartMutex);
  }

  // FreeRTOS 4 任务全部创建成功 -> 若处于 OTA 试跑态，正式确认升级成功并转正！
  OTA_ConfirmBootIfTrial();

  // 启动瞬间先喂一次狗
  HAL_IWDG_Refresh(&hiwdg1);

  uint32_t last_alarm_tick = HAL_GetTick();
  uint8_t  beep_phase = 0;

  // 3. 当前 defaultTask 接管为监督与声光告警任务（50ms 周期）
  for (;;)
  {
    uint32_t now = HAL_GetTick();
    uint8_t  alarm_flag = 0;

    if (osMutexAcquire(g_dataMutex, 20) == osOK)
    {
      alarm_flag = g_state.alarm_flag;
      osMutexRelease(g_dataMutex);
    }

    // 声光告警节奏驱动
    if (alarm_flag)
    {
      uint32_t interval = beep_phase ? 100U : 400U;
      if ((now - last_alarm_tick) >= interval)
      {
        last_alarm_tick = now;
        beep_phase = !beep_phase;
        HAL_GPIO_WritePin(GPIOE, GPIO_PIN_3, beep_phase ? BUZZER_ON : BUZZER_OFF);
        HAL_GPIO_WritePin(GPIOH, GPIO_PIN_7, beep_phase ? GPIO_PIN_RESET : GPIO_PIN_SET);
      }
    }
    else
    {
      if ((now - last_alarm_tick) >= 1000U)
      {
        last_alarm_tick = now;
        HAL_GPIO_TogglePin(GPIOH, GPIO_PIN_7);
        HAL_GPIO_WritePin(GPIOE, GPIO_PIN_3, BUZZER_OFF);
      }
    }

    // 核心工业加固：只有当 Comm + Sensor + UI 三个任务全部上报存活心跳，才执行硬件喂狗！
    // 若任意一个任务死锁或跑飞超过 4.0 秒，IWDG1 自动硬件复位系统自恢复！
    if ((g_hb_mask & HB_ALL_MASK) == HB_ALL_MASK)
    {
      g_hb_mask = 0;
      g_wdg_feeds++;
      HAL_IWDG_Refresh(&hiwdg1);
    }

    osDelay(50);
  }
}
