#include "stm32h7xx_hal.h"
#include "ota_shared.h"
#include <stdio.h>
#include <string.h>

static UART_HandleTypeDef huart1;
static IWDG_HandleTypeDef hiwdg1;

int fputc(int ch, FILE *f)
{
  (void)f;
  HAL_UART_Transmit(&huart1, (uint8_t *)&ch, 1, 50);
  return ch;
}

static void Boot_InitPeripherals(void)
{
  // 1. LED PH7 (低电平点亮)
  __HAL_RCC_GPIOH_CLK_ENABLE();
  GPIO_InitTypeDef gpio = {0};
  gpio.Pin   = GPIO_PIN_7;
  gpio.Mode  = GPIO_MODE_OUTPUT_PP;
  gpio.Pull  = GPIO_NOPULL;
  gpio.Speed = GPIO_SPEED_FREQ_LOW;
  HAL_GPIO_Init(GPIOH, &gpio);
  HAL_GPIO_WritePin(GPIOH, GPIO_PIN_7, GPIO_PIN_SET);

  // 2. USART1 (PA9 TX / PA10 RX, 115200-8-N-1) 用于输出 Bootloader 启动与回滚日志
  __HAL_RCC_GPIOA_CLK_ENABLE();
  __HAL_RCC_USART1_CLK_ENABLE();
  gpio.Pin       = GPIO_PIN_9 | GPIO_PIN_10;
  gpio.Mode      = GPIO_MODE_AF_PP;
  gpio.Pull      = GPIO_NOPULL;
  gpio.Speed     = GPIO_SPEED_FREQ_HIGH;
  gpio.Alternate = GPIO_AF7_USART1;
  HAL_GPIO_Init(GPIOA, &gpio);

  huart1.Instance          = USART1;
  huart1.Init.BaudRate     = 115200;
  huart1.Init.WordLength   = UART_WORDLENGTH_8B;
  huart1.Init.StopBits     = UART_STOPBITS_1;
  huart1.Init.Parity       = UART_PARITY_NONE;
  huart1.Init.Mode         = UART_MODE_TX_RX;
  huart1.Init.HwFlowCtl    = UART_HWCONTROL_NONE;
  huart1.Init.OverSampling = UART_OVERSAMPLING_16;
  HAL_UART_Init(&huart1);

  // 蓝灯快闪 2 下标识进入 Bootloader
  for (int i = 0; i < 2; i++)
  {
    HAL_GPIO_WritePin(GPIOH, GPIO_PIN_7, GPIO_PIN_RESET);
    HAL_Delay(40);
    HAL_GPIO_WritePin(GPIOH, GPIO_PIN_7, GPIO_PIN_SET);
    HAL_Delay(40);
  }
}

static void Boot_StartTrialWatchdog(void)
{
  // 试跑阶段由 Bootloader 提前开启 8 秒硬件看门狗：
  // 即使新固件在进入 main/FreeRTOS 之前就 HardFault 死机，也能 8 秒自动复位并计数回滚！
  hiwdg1.Instance       = IWDG1;
  hiwdg1.Init.Prescaler = IWDG_PRESCALER_128; // 32kHz / 128 = 250Hz
  hiwdg1.Init.Window    = 4095;
  hiwdg1.Init.Reload    = 2000;               // 2000 / 250Hz = 8.0 秒
  HAL_IWDG_Init(&hiwdg1);
}

static uint8_t Boot_WriteMeta(const BootMeta_t *m)
{
  BootMeta_t tmp __attribute__((aligned(32)));
  memcpy(&tmp, m, sizeof(BootMeta_t));
  tmp.magic      = BOOT_META_MAGIC;
  tmp.meta_crc32 = OTA_CalcCRC32((const uint8_t *)&tmp, sizeof(BootMeta_t) - 4U);

  HAL_FLASH_Unlock();
  __HAL_FLASH_CLEAR_FLAG(FLASH_FLAG_ALL_ERRORS_BANK1 | FLASH_FLAG_ALL_ERRORS_BANK2);

  FLASH_EraseInitTypeDef erase = {0};
  uint32_t sector_err = 0;
  erase.TypeErase    = FLASH_TYPEERASE_SECTORS;
  erase.Banks        = FLASH_BANK_1;
  erase.Sector       = FLASH_SECTOR_1; // 0x08020000 (BootMeta 扇区)
  erase.NbSectors    = 1;
  erase.VoltageRange = FLASH_VOLTAGE_RANGE_3;

  if (HAL_FLASHEx_Erase(&erase, &sector_err) != HAL_OK)
  {
    HAL_FLASH_Lock();
    return 1;
  }

  // 写入 2 个 32 字节 FlashWord (共 64 字节)
  const uint8_t *src = (const uint8_t *)&tmp;
  for (uint32_t off = 0; off < sizeof(BootMeta_t); off += 32U)
  {
    if (HAL_FLASH_Program(FLASH_TYPEPROGRAM_FLASHWORD, BOOT_META_ADDR + off, (uint32_t)(src + off)) != HAL_OK)
    {
      HAL_FLASH_Lock();
      return 2;
    }
  }

  HAL_FLASH_Lock();
  return 0;
}

static uint8_t Boot_VerifySlot(uint32_t slot, const BootMeta_t *meta, uint8_t force_crc)
{
  uint32_t base = OTA_SlotBaseAddr(slot);
  uint32_t msp  = *(volatile uint32_t *)(base);
  uint32_t rst  = *(volatile uint32_t *)(base + 4U);

  if (!OTA_IsVectorValid(base, msp, rst))
  {
    printf("[BOOT] Slot %c invalid vector (MSP=0x%08lX RST=0x%08lX)\r\n",
           slot == SLOT_ID_B ? 'B' : 'A', (unsigned long)msp, (unsigned long)rst);
    return 0;
  }

  uint32_t img_size = (slot == SLOT_ID_B) ? meta->slot_b_size  : meta->slot_a_size;
  uint32_t img_crc  = (slot == SLOT_ID_B) ? meta->slot_b_crc32 : meta->slot_a_crc32;

  if (force_crc || (img_size > 0U && img_size <= SLOT_MAX_SIZE))
  {
    if (img_size == 0U || img_size > SLOT_MAX_SIZE)
    {
      printf("[BOOT] Slot %c invalid size=%lu\r\n", slot == SLOT_ID_B ? 'B' : 'A', (unsigned long)img_size);
      return 0;
    }
    uint32_t calc = OTA_CalcCRC32((const uint8_t *)base, img_size);
    if (calc != img_crc)
    {
      printf("[BOOT] Slot %c CRC32 mismatch! calc=0x%08lX exp=0x%08lX\r\n",
             slot == SLOT_ID_B ? 'B' : 'A', (unsigned long)calc, (unsigned long)img_crc);
      return 0;
    }
  }
  return 1;
}

static void Boot_JumpToApp(uint32_t app_addr)
{
  uint32_t msp       = *(volatile uint32_t *)(app_addr);
  uint32_t reset_vec = *(volatile uint32_t *)(app_addr + 4U);

  printf("[BOOT] Jumping to 0x%08lX (MSP=0x%08lX RST=0x%08lX)...\r\n\r\n",
         (unsigned long)app_addr, (unsigned long)msp, (unsigned long)reset_vec);

  // 等待串口最后一个字节发送完毕
  while (__HAL_UART_GET_FLAG(&huart1, UART_FLAG_TC) == RESET) {}

  // 彻底关闭中断、SysTick 与 NVIC 挂起标志，确保 App 在干净环境下启动
  __disable_irq();
  SysTick->CTRL = 0;
  SysTick->LOAD = 0;
  SysTick->VAL  = 0;

  for (uint32_t i = 0; i < 8U; i++)
  {
    NVIC->ICER[i] = 0xFFFFFFFFUL;
    NVIC->ICPR[i] = 0xFFFFFFFFUL;
  }

  HAL_UART_DeInit(&huart1);
  HAL_DeInit();

  // 重映射中断向量表至目标 App 槽首地址
  SCB->VTOR = app_addr;
  __DSB();
  __ISB();

  __set_MSP(msp);
  ((void (*)(void))reset_vec)();
}

int main(void)
{
  HAL_Init();
  Boot_InitPeripherals();

  printf("\r\n================================================\r\n");
  printf("[BOOT] STM32H743 A/B Partition Bootloader v1.0\r\n");
  printf("       Slot A: 0x%08lX | Slot B: 0x%08lX\r\n",
         (unsigned long)SLOT_A_ADDR, (unsigned long)SLOT_B_ADDR);
  printf("================================================\r\n");

  BootMeta_t meta;
  memcpy(&meta, (const void *)BOOT_META_ADDR, sizeof(BootMeta_t));

  uint32_t target_slot = SLOT_ID_A;

  if (!OTA_IsMetaValid(&meta))
  {
    printf("[BOOT] No valid BootMeta -> First boot Slot A\r\n");
    memset(&meta, 0, sizeof(meta));
    meta.active_slot = SLOT_ID_A;
    target_slot = SLOT_ID_A;
  }
  else if (meta.boot_state == BOOT_STATE_TRIAL)
  {
    printf("[BOOT] State=TRIAL | Pending=Slot %c | Trial=%lu/%u\r\n",
           meta.pending_slot == SLOT_ID_B ? 'B' : 'A',
           (unsigned long)meta.trial_count, MAX_TRIAL_BOOTS);

    if (meta.trial_count < MAX_TRIAL_BOOTS && Boot_VerifySlot(meta.pending_slot, &meta, 1))
    {
      meta.trial_count++;
      Boot_WriteMeta(&meta);
      printf("[BOOT] Trial-Booting Slot %c (Attempt %lu/%u) with 8s IWDG...\r\n",
             meta.pending_slot == SLOT_ID_B ? 'B' : 'A',
             (unsigned long)meta.trial_count, MAX_TRIAL_BOOTS);
      Boot_StartTrialWatchdog();
      target_slot = meta.pending_slot;
    }
    else
    {
      // 超过 3 次未确认或镜像校验失败 -> 自动回滚至原稳定活动槽！
      meta.boot_state = BOOT_STATE_NORMAL;
      meta.trial_count = 0;
      meta.rollback_count++;
      Boot_WriteMeta(&meta);
      printf("[BOOT] !! TRIAL FAILED -> AUTO-ROLLBACK TO SLOT %c (Rollbacks=%lu) !!\r\n",
             meta.active_slot == SLOT_ID_B ? 'B' : 'A', (unsigned long)meta.rollback_count);
      target_slot = meta.active_slot;
    }
  }
  else
  {
    printf("[BOOT] State=NORMAL | Active=Slot %c | OTA=%lu Rollbacks=%lu\r\n",
           meta.active_slot == SLOT_ID_B ? 'B' : 'A',
           (unsigned long)meta.ota_count, (unsigned long)meta.rollback_count);
    target_slot = meta.active_slot;
  }

  // 校验目标槽位合法性，若受损自动切换备用槽兜底
  if (Boot_VerifySlot(target_slot, &meta, 0))
  {
    Boot_JumpToApp(OTA_SlotBaseAddr(target_slot));
  }
  else
  {
    uint32_t fallback = (target_slot == SLOT_ID_A) ? SLOT_ID_B : SLOT_ID_A;
    printf("[BOOT] Trying fallback Slot %c...\r\n", fallback == SLOT_ID_B ? 'B' : 'A');
    if (Boot_VerifySlot(fallback, &meta, 0))
    {
      Boot_JumpToApp(OTA_SlotBaseAddr(fallback));
    }
  }

  // 双槽均无有效 App：蓝灯急闪告警
  printf("[BOOT] FATAL: No valid App in Slot A or Slot B! Halted.\r\n");
  while (1)
  {
    HAL_GPIO_TogglePin(GPIOH, GPIO_PIN_7);
    HAL_Delay(150);
  }
}
