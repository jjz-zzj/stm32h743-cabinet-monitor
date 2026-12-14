#ifndef __OTA_SHARED_H
#define __OTA_SHARED_H

#include <stdint.h>
#include <stddef.h>

// ==================== STM32H743 (2MB 双 Bank) A/B 分区 Flash 布局 ====================
// Bank 1 (1MB): 0x08000000 ~ 0x080FFFFF (8 x 128KB 扇区)
// Bank 2 (1MB): 0x08100000 ~ 0x081FFFFF (8 x 128KB 扇区)
#define BOOT_ADDR            0x08000000UL  // Bank1 Sector 0 (128KB): Bootloader
#define BOOT_META_ADDR       0x08020000UL  // Bank1 Sector 1 (128KB): A/B 启动元数据
#define SLOT_A_ADDR          0x08040000UL  // Bank1 Sector 2~7 (768KB): App 槽 A
#define SLOT_B_ADDR          0x08100000UL  // Bank2 Sector 0~5 (768KB): App 槽 B (双Bank RWW并行擦写)
#define SLOT_MAX_SIZE        0x000C0000UL  // 单槽最大 768KB
#define FLASH_SECTOR_BYTES   0x00020000UL  // STM32H7 单扇区 128KB

#define BOOT_META_MAGIC      0x4F544131UL  // "OTA1"
#define SLOT_ID_A            0U
#define SLOT_ID_B            1U
#define BOOT_STATE_NORMAL    0U
#define BOOT_STATE_TRIAL     1U
#define MAX_TRIAL_BOOTS      3U

// 精确 64 字节（2 个 STM32H7 256-bit FlashWord），严格 32 字节对齐
typedef struct __attribute__((aligned(32))) {
  uint32_t magic;          // 0x4F544131
  uint32_t active_slot;    // 当前稳定活动槽: 0=A, 1=B
  uint32_t pending_slot;   // 待试跑槽: 0=A, 1=B
  uint32_t boot_state;     // 0=NORMAL, 1=TRIAL
  uint32_t trial_count;    // 待测槽已试跑次数 (0..3)
  uint32_t slot_a_size;    // Slot A 镜像字节数
  uint32_t slot_a_crc32;   // Slot A IEEE CRC-32
  uint32_t slot_b_size;    // Slot B 镜像字节数
  uint32_t slot_b_crc32;   // Slot B IEEE CRC-32
  char     slot_a_ver[8];  // Slot A 版本号字符串 (如 "1.0.0")
  char     slot_b_ver[8];  // Slot B 版本号字符串 (如 "2.0.0")
  uint32_t ota_count;      // 累计成功 OTA 次数
  uint32_t rollback_count; // 累计自动回滚次数
  uint32_t meta_crc32;     // 前 60 字节的 IEEE CRC-32 校验
} BootMeta_t;

_Static_assert(sizeof(BootMeta_t) == 64, "BootMeta_t must be exactly 64 bytes");

// ==================== 自定义二进制 OTA 升级协议定义 (TCP :6000 & 串口共用) ====================
// 帧格式: [0xAA][0x55][CMD:1B][SEQ:2B LE][LEN:2B LE][PAYLOAD:LEN B][CRC16:2B LE]
#define OTA_SOF0             0xAAU
#define OTA_SOF1             0x55U
#define OTA_TCP_PORT         6000U
#define OTA_MAX_CHUNK        1024U

#define OTA_CMD_GET_INFO     0x01U
#define OTA_CMD_START        0x02U
#define OTA_CMD_DATA         0x03U
#define OTA_CMD_FINISH       0x04U
#define OTA_CMD_ABORT        0x05U

#define OTA_ERR_OK           0x00U
#define OTA_ERR_BAD_PARAM    0x01U
#define OTA_ERR_BAD_SLOT     0x02U
#define OTA_ERR_BAD_VECTOR   0x03U
#define OTA_ERR_ERASE_FAIL   0x04U
#define OTA_ERR_PROG_FAIL    0x05U
#define OTA_ERR_CRC_FAIL     0x06U
#define OTA_ERR_OFFSET       0x07U
#define OTA_ERR_META_FAIL    0x08U

// ==================== 公共校验算法 (IEEE CRC-32 & Modbus CRC-16) ====================
static inline uint32_t OTA_CalcCRC32(const uint8_t *data, uint32_t len)
{
  uint32_t crc = 0xFFFFFFFFUL;
  for (uint32_t i = 0; i < len; i++)
  {
    crc ^= data[i];
    for (uint8_t b = 0; b < 8; b++)
    {
      if (crc & 1UL) crc = (crc >> 1) ^ 0xEDB88320UL;
      else           crc >>= 1;
    }
  }
  return ~crc;
}

static inline uint16_t OTA_CalcCRC16(const uint8_t *buf, uint16_t len)
{
  uint16_t crc = 0xFFFFU;
  for (uint16_t i = 0; i < len; i++)
  {
    crc ^= buf[i];
    for (uint8_t j = 0; j < 8; j++)
    {
      if (crc & 1U) crc = (uint16_t)((crc >> 1) ^ 0xA001U);
      else          crc >>= 1;
    }
  }
  return crc;
}

static inline uint32_t OTA_SlotBaseAddr(uint32_t slot)
{
  return (slot == SLOT_ID_B) ? SLOT_B_ADDR : SLOT_A_ADDR;
}

// 校验指定槽位首 8 字节向量表是否合法（栈顶在 H7 合法 RAM + 复位入口落在目标槽范围且 Thumb=1）
static inline uint8_t OTA_IsVectorValid(uint32_t slot_base, uint32_t msp, uint32_t reset_vec)
{
  uint8_t msp_ok = ((msp >= 0x20000000UL && msp <= 0x20020000UL) ||
                    (msp >= 0x24000000UL && msp <= 0x24080000UL)) ? 1U : 0U;
  uint8_t rst_ok = ((reset_vec >= slot_base) &&
                    (reset_vec < (slot_base + SLOT_MAX_SIZE)) &&
                    ((reset_vec & 1UL) == 1UL)) ? 1U : 0U;
  return (msp_ok && rst_ok) ? 1U : 0U;
}

static inline uint8_t OTA_IsMetaValid(const BootMeta_t *m)
{
  if (m->magic != BOOT_META_MAGIC) return 0;
  if (m->active_slot > SLOT_ID_B || m->pending_slot > SLOT_ID_B) return 0;
  if (m->boot_state > BOOT_STATE_TRIAL) return 0;
  uint32_t crc = OTA_CalcCRC32((const uint8_t *)m, sizeof(BootMeta_t) - 4U);
  return (crc == m->meta_crc32) ? 1U : 0U;
}

#endif /* __OTA_SHARED_H */
