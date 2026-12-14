#include "ota_service.h"
#include <stdio.h>
#include <string.h>

extern IWDG_HandleTypeDef hiwdg1;

// 当前 OTA 会话状态（支持断线后同镜像断点续传！）
typedef struct {
  uint8_t  active;
  uint8_t  target_slot;
  uint32_t total_size;
  uint32_t expected_crc32;
  uint32_t written_offset;
  char     new_ver[8];
} OtaSession_t;

static OtaSession_t g_sess = {0};
static uint8_t      g_reboot_pending = 0;

// ==================== 内部 Flash 擦写底层 (STM32H743 双 Bank 32B FlashWord) ====================
static uint8_t Flash_WriteBootMeta(const BootMeta_t *m)
{
  BootMeta_t tmp __attribute__((aligned(32)));
  memcpy(&tmp, m, sizeof(BootMeta_t));
  tmp.magic      = BOOT_META_MAGIC;
  tmp.meta_crc32 = OTA_CalcCRC32((const uint8_t *)&tmp, sizeof(BootMeta_t) - 4U);

  HAL_IWDG_Refresh(&hiwdg1);
  HAL_FLASH_Unlock();
  __HAL_FLASH_CLEAR_FLAG(FLASH_FLAG_ALL_ERRORS_BANK1 | FLASH_FLAG_ALL_ERRORS_BANK2);

  FLASH_EraseInitTypeDef erase = {0};
  uint32_t sector_err = 0;
  erase.TypeErase    = FLASH_TYPEERASE_SECTORS;
  erase.Banks        = FLASH_BANK_1;
  erase.Sector       = FLASH_SECTOR_1; // 0x08020000
  erase.NbSectors    = 1;
  erase.VoltageRange = FLASH_VOLTAGE_RANGE_3;

  if (HAL_FLASHEx_Erase(&erase, &sector_err) != HAL_OK)
  {
    HAL_FLASH_Lock();
    return 1;
  }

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
  HAL_IWDG_Refresh(&hiwdg1);
  return 0;
}

static uint8_t Flash_EraseSlotSectors(uint8_t target_slot, uint32_t total_size)
{
  uint32_t nb_sectors = (total_size + FLASH_SECTOR_BYTES - 1U) / FLASH_SECTOR_BYTES;
  if (nb_sectors == 0 || nb_sectors > 6U) return 1;

  uint32_t bank         = (target_slot == SLOT_ID_B) ? FLASH_BANK_2 : FLASH_BANK_1;
  uint32_t start_sector = (target_slot == SLOT_ID_B) ? FLASH_SECTOR_0 : FLASH_SECTOR_2;

  HAL_FLASH_Unlock();
  __HAL_FLASH_CLEAR_FLAG(FLASH_FLAG_ALL_ERRORS_BANK1 | FLASH_FLAG_ALL_ERRORS_BANK2);

  // 逐扇区擦除并在每扇区前后喂狗，避免擦除多扇区触发 4 秒看门狗！
  for (uint32_t i = 0; i < nb_sectors; i++)
  {
    HAL_IWDG_Refresh(&hiwdg1);
    FLASH_EraseInitTypeDef erase = {0};
    uint32_t sector_err = 0;
    erase.TypeErase    = FLASH_TYPEERASE_SECTORS;
    erase.Banks        = bank;
    erase.Sector       = start_sector + i;
    erase.NbSectors    = 1;
    erase.VoltageRange = FLASH_VOLTAGE_RANGE_3;
    if (HAL_FLASHEx_Erase(&erase, &sector_err) != HAL_OK)
    {
      HAL_FLASH_Lock();
      return 2;
    }
    HAL_IWDG_Refresh(&hiwdg1);
  }

  HAL_FLASH_Lock();
  return 0;
}

static uint8_t Flash_ProgramChunk(uint32_t dest_addr, const uint8_t *data, uint16_t len)
{
  if ((dest_addr & 0x1FUL) != 0U) return 1; // 必须 32 字节对齐

  uint8_t word_buf[32] __attribute__((aligned(32)));
  HAL_FLASH_Unlock();
  __HAL_FLASH_CLEAR_FLAG(FLASH_FLAG_ALL_ERRORS_BANK1 | FLASH_FLAG_ALL_ERRORS_BANK2);

  uint16_t pos = 0;
  while (pos < len)
  {
    uint16_t take = (uint16_t)(len - pos);
    if (take > 32U) take = 32U;
    memset(word_buf, 0xFF, 32);
    memcpy(word_buf, data + pos, take);

    if (HAL_FLASH_Program(FLASH_TYPEPROGRAM_FLASHWORD, dest_addr + pos, (uint32_t)word_buf) != HAL_OK)
    {
      HAL_FLASH_Lock();
      return 2;
    }
    pos += 32U;
  }

  HAL_FLASH_Lock();
  return 0;
}

// ==================== 试跑确认与状态查询 ====================
static void ReadMetaSafe(BootMeta_t *out)
{
  memcpy(out, (const void *)BOOT_META_ADDR, sizeof(BootMeta_t));
  if (!OTA_IsMetaValid(out))
  {
    memset(out, 0, sizeof(BootMeta_t));
    out->magic       = BOOT_META_MAGIC;
    out->active_slot = APP_CUR_SLOT;
    out->boot_state  = BOOT_STATE_NORMAL;
    strncpy(out->slot_a_ver, (APP_CUR_SLOT == SLOT_ID_A) ? APP_FW_VER : "---", 7);
    strncpy(out->slot_b_ver, (APP_CUR_SLOT == SLOT_ID_B) ? APP_FW_VER : "---", 7);
  }
}

void OTA_ConfirmBootIfTrial(void)
{
  BootMeta_t meta;
  memcpy(&meta, (const void *)BOOT_META_ADDR, sizeof(BootMeta_t));

  if (!OTA_IsMetaValid(&meta))
  {
    // 首次带 Bootloader 运行：初始化干净的 BootMeta
    memset(&meta, 0, sizeof(meta));
    meta.active_slot = APP_CUR_SLOT;
    meta.boot_state  = BOOT_STATE_NORMAL;
    if (APP_CUR_SLOT == SLOT_ID_A) strncpy(meta.slot_a_ver, APP_FW_VER, 7);
    else                           strncpy(meta.slot_b_ver, APP_FW_VER, 7);
    Flash_WriteBootMeta(&meta);
    printf("[OTA] Initialized BootMeta -> Active=Slot %c (v%s)\r\n",
           OTA_GetCurrentSlotChar(), APP_FW_VER);
    return;
  }

  if (meta.boot_state == BOOT_STATE_TRIAL && meta.pending_slot == APP_CUR_SLOT)
  {
    meta.active_slot = APP_CUR_SLOT;
    meta.boot_state  = BOOT_STATE_NORMAL;
    meta.trial_count = 0;
    meta.ota_count++;
    if (APP_CUR_SLOT == SLOT_ID_A) strncpy(meta.slot_a_ver, APP_FW_VER, 7);
    else                           strncpy(meta.slot_b_ver, APP_FW_VER, 7);

    if (Flash_WriteBootMeta(&meta) == 0)
    {
      printf("[OTA] TRIAL-BOOT CONFIRMED! Active=Slot %c v%s (Total OTA=%lu)\r\n",
             OTA_GetCurrentSlotChar(), APP_FW_VER, (unsigned long)meta.ota_count);
    }
  }
}

char OTA_GetCurrentSlotChar(void)
{
  return (APP_CUR_SLOT == SLOT_ID_B) ? 'B' : 'A';
}

const char *OTA_GetCurrentVersion(void)
{
  return APP_FW_VER;
}

void OTA_GetStats(uint32_t *ota_cnt, uint32_t *rb_cnt, uint32_t *boot_state)
{
  BootMeta_t meta;
  ReadMetaSafe(&meta);
  if (ota_cnt)    *ota_cnt    = meta.ota_count;
  if (rb_cnt)     *rb_cnt     = meta.rollback_count;
  if (boot_state) *boot_state = meta.boot_state;
}

uint8_t OTA_IsRebootPending(void)
{
  return g_reboot_pending;
}

void OTA_ExecuteReboot(void)
{
  HAL_IWDG_Refresh(&hiwdg1);
  HAL_Delay(150);
  NVIC_SystemReset();
}

// ==================== 二进制协议组包工具 ====================
static uint16_t BuildResp(uint8_t *tx, uint16_t max_tx, uint8_t cmd, uint16_t seq,
                          const uint8_t *payload, uint16_t plen)
{
  if ((uint16_t)(9U + plen) > max_tx) return 0;
  tx[0] = OTA_SOF0;
  tx[1] = OTA_SOF1;
  tx[2] = (uint8_t)(cmd | 0x80U); // 响应帧最高位置 1
  tx[3] = (uint8_t)(seq & 0xFFU);
  tx[4] = (uint8_t)(seq >> 8);
  tx[5] = (uint8_t)(plen & 0xFFU);
  tx[6] = (uint8_t)(plen >> 8);
  if (plen > 0 && payload) memcpy(tx + 7, payload, plen);
  uint16_t crc = OTA_CalcCRC16(tx + 2, (uint16_t)(5U + plen));
  tx[7 + plen] = (uint8_t)(crc & 0xFFU);
  tx[8 + plen] = (uint8_t)(crc >> 8);
  return (uint16_t)(9U + plen);
}

static inline uint32_t ReadLE32(const uint8_t *p)
{
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline void WriteLE32(uint8_t *p, uint32_t v)
{
  p[0] = (uint8_t)(v & 0xFFU);
  p[1] = (uint8_t)((v >> 8) & 0xFFU);
  p[2] = (uint8_t)((v >> 16) & 0xFFU);
  p[3] = (uint8_t)((v >> 24) & 0xFFU);
}

// ==================== 核心二进制 OTA 帧处理器 ====================
uint16_t OTA_ProcessBinaryFrame(const uint8_t *rx, uint16_t rx_len, uint8_t *tx, uint16_t max_tx)
{
  if (rx_len < 9U || rx[0] != OTA_SOF0 || rx[1] != OTA_SOF1) return 0;

  uint8_t  cmd  = rx[2];
  uint16_t seq  = (uint16_t)rx[3] | ((uint16_t)rx[4] << 8);
  uint16_t plen = (uint16_t)rx[5] | ((uint16_t)rx[6] << 8);
  if ((uint16_t)(9U + plen) > rx_len) return 0;

  uint16_t calc_crc = OTA_CalcCRC16(rx + 2, (uint16_t)(5U + plen));
  uint16_t recv_crc = (uint16_t)rx[7 + plen] | ((uint16_t)rx[8 + plen] << 8);
  if (calc_crc != recv_crc)
  {
    uint8_t err = OTA_ERR_CRC_FAIL;
    return BuildResp(tx, max_tx, cmd, seq, &err, 1);
  }

  const uint8_t *pl = rx + 7;

  // 1. CMD_GET_INFO: 查询运行槽位、版本、OTA/回滚计数与当前断点续传偏移
  if (cmd == OTA_CMD_GET_INFO)
  {
    BootMeta_t meta;
    ReadMetaSafe(&meta);
    uint8_t out[40];
    memset(out, 0, sizeof(out));
    out[0] = (uint8_t)APP_CUR_SLOT;
    out[1] = (uint8_t)meta.boot_state;
    out[2] = (uint8_t)(meta.ota_count & 0xFFU);
    out[3] = (uint8_t)((meta.ota_count >> 8) & 0xFFU);
    out[4] = (uint8_t)(meta.rollback_count & 0xFFU);
    out[5] = (uint8_t)((meta.rollback_count >> 8) & 0xFFU);
    WriteLE32(out + 6,  g_sess.active ? g_sess.written_offset : 0U);
    WriteLE32(out + 10, g_sess.active ? g_sess.total_size     : 0U);
    strncpy((char *)(out + 14), APP_FW_VER, 7);
    strncpy((char *)(out + 22), meta.slot_a_ver[0] ? meta.slot_a_ver : "---", 7);
    strncpy((char *)(out + 30), meta.slot_b_ver[0] ? meta.slot_b_ver : "---", 7);
    out[38] = (uint8_t)(OTA_MAX_CHUNK & 0xFFU);
    out[39] = (uint8_t)(OTA_MAX_CHUNK >> 8);
    return BuildResp(tx, max_tx, cmd, seq, out, 40);
  }

  // 2. CMD_OTA_START: 启动或断点恢复 OTA 会话
  if (cmd == OTA_CMD_START)
  {
    uint8_t out[5] = {OTA_ERR_BAD_PARAM, 0, 0, 0, 0};
    if (plen < 20U) return BuildResp(tx, max_tx, cmd, seq, out, 5);

    uint8_t  target_slot = pl[0];
    uint32_t total_size  = ReadLE32(pl + 4);
    uint32_t exp_crc32   = ReadLE32(pl + 8);
    char     ver[8]      = {0};
    memcpy(ver, pl + 12, 7);

    // 严禁覆盖当前正在运行的槽位！
    if (target_slot > SLOT_ID_B || target_slot == APP_CUR_SLOT)
    {
      out[0] = OTA_ERR_BAD_SLOT;
      return BuildResp(tx, max_tx, cmd, seq, out, 5);
    }
    if (total_size < 1024U || total_size > SLOT_MAX_SIZE)
    {
      out[0] = OTA_ERR_BAD_PARAM;
      return BuildResp(tx, max_tx, cmd, seq, out, 5);
    }

    // 断点续传检测：若与未完成会话完全一致，跳过擦除并直接返回已写偏移！
    if (g_sess.active && g_sess.target_slot == target_slot &&
        g_sess.total_size == total_size && g_sess.expected_crc32 == exp_crc32 &&
        g_sess.written_offset > 0U && g_sess.written_offset < total_size)
    {
      out[0] = OTA_ERR_OK;
      WriteLE32(out + 1, g_sess.written_offset);
      printf("[OTA] Resuming Slot %c at offset %lu/%lu\r\n",
             target_slot == SLOT_ID_B ? 'B' : 'A',
             (unsigned long)g_sess.written_offset, (unsigned long)total_size);
      return BuildResp(tx, max_tx, cmd, seq, out, 5);
    }

    // 新会话：擦除目标槽位所需扇区
    printf("[OTA] Start Slot %c | Size=%lu | CRC32=0x%08lX | Ver=%s\r\n",
           target_slot == SLOT_ID_B ? 'B' : 'A',
           (unsigned long)total_size, (unsigned long)exp_crc32, ver);
    if (Flash_EraseSlotSectors(target_slot, total_size) != 0)
    {
      out[0] = OTA_ERR_ERASE_FAIL;
      return BuildResp(tx, max_tx, cmd, seq, out, 5);
    }

    g_sess.active         = 1;
    g_sess.target_slot    = target_slot;
    g_sess.total_size     = total_size;
    g_sess.expected_crc32 = exp_crc32;
    g_sess.written_offset = 0;
    memcpy(g_sess.new_ver, ver, 8);

    out[0] = OTA_ERR_OK;
    WriteLE32(out + 1, 0U);
    return BuildResp(tx, max_tx, cmd, seq, out, 5);
  }

  // 3. CMD_OTA_DATA: 分块写入目标槽位 Flash
  if (cmd == OTA_CMD_DATA)
  {
    uint8_t out[5] = {OTA_ERR_BAD_PARAM, 0, 0, 0, 0};
    if (!g_sess.active || plen < 5U) return BuildResp(tx, max_tx, cmd, seq, out, 5);

    uint32_t offset    = ReadLE32(pl);
    uint16_t chunk_len = (uint16_t)(plen - 4U);
    if (chunk_len > OTA_MAX_CHUNK || (offset + chunk_len) > g_sess.total_size)
      return BuildResp(tx, max_tx, cmd, seq, out, 5);

    if (offset != g_sess.written_offset)
    {
      out[0] = OTA_ERR_OFFSET;
      WriteLE32(out + 1, g_sess.written_offset);
      return BuildResp(tx, max_tx, cmd, seq, out, 5);
    }

    uint32_t base = OTA_SlotBaseAddr(g_sess.target_slot);
    // 首包强校验向量表，严防将 Slot A 的固件错刷进 Slot B！
    if (offset == 0U && chunk_len >= 8U)
    {
      uint32_t msp = ReadLE32(pl + 4);
      uint32_t rst = ReadLE32(pl + 8);
      if (!OTA_IsVectorValid(base, msp, rst))
      {
        g_sess.active = 0;
        out[0] = OTA_ERR_BAD_VECTOR;
        printf("[OTA] Reject wrong slot image! MSP=0x%08lX RST=0x%08lX\r\n",
               (unsigned long)msp, (unsigned long)rst);
        return BuildResp(tx, max_tx, cmd, seq, out, 5);
      }
    }

    if (Flash_ProgramChunk(base + offset, pl + 4, chunk_len) != 0)
    {
      out[0] = OTA_ERR_PROG_FAIL;
      WriteLE32(out + 1, g_sess.written_offset);
      return BuildResp(tx, max_tx, cmd, seq, out, 5);
    }

    g_sess.written_offset += chunk_len;
    out[0] = OTA_ERR_OK;
    WriteLE32(out + 1, g_sess.written_offset);
    return BuildResp(tx, max_tx, cmd, seq, out, 5);
  }

  // 4. CMD_OTA_FINISH: 全镜像 CRC-32 校验 -> 写 TRIAL 元数据 -> 标记重启
  if (cmd == OTA_CMD_FINISH)
  {
    uint8_t out[5] = {OTA_ERR_BAD_PARAM, 0, 0, 0, 0};
    if (!g_sess.active || g_sess.written_offset != g_sess.total_size)
      return BuildResp(tx, max_tx, cmd, seq, out, 5);

    uint32_t base     = OTA_SlotBaseAddr(g_sess.target_slot);
    uint32_t calc_crc = OTA_CalcCRC32((const uint8_t *)base, g_sess.total_size);
    WriteLE32(out + 1, calc_crc);

    if (calc_crc != g_sess.expected_crc32)
    {
      g_sess.active = 0;
      out[0] = OTA_ERR_CRC_FAIL;
      printf("[OTA] CRC32 FAIL! calc=0x%08lX exp=0x%08lX\r\n",
             (unsigned long)calc_crc, (unsigned long)g_sess.expected_crc32);
      return BuildResp(tx, max_tx, cmd, seq, out, 5);
    }

    BootMeta_t meta;
    ReadMetaSafe(&meta);
    meta.active_slot  = APP_CUR_SLOT;
    meta.pending_slot = g_sess.target_slot;
    meta.boot_state   = BOOT_STATE_TRIAL;
    meta.trial_count  = 0;
    if (g_sess.target_slot == SLOT_ID_B)
    {
      meta.slot_b_size  = g_sess.total_size;
      meta.slot_b_crc32 = calc_crc;
      memcpy(meta.slot_b_ver, g_sess.new_ver, 8);
    }
    else
    {
      meta.slot_a_size  = g_sess.total_size;
      meta.slot_a_crc32 = calc_crc;
      memcpy(meta.slot_a_ver, g_sess.new_ver, 8);
    }

    if (Flash_WriteBootMeta(&meta) != 0)
    {
      out[0] = OTA_ERR_META_FAIL;
      return BuildResp(tx, max_tx, cmd, seq, out, 5);
    }

    g_sess.active    = 0;
    g_reboot_pending = 1;
    out[0]           = OTA_ERR_OK;
    printf("[OTA] CRC32 OK (0x%08lX)! Rebooting to Trial Slot %c...\r\n",
           (unsigned long)calc_crc, g_sess.target_slot == SLOT_ID_B ? 'B' : 'A');
    return BuildResp(tx, max_tx, cmd, seq, out, 5);
  }

  // 5. CMD_OTA_ABORT: 主动取消/清空未完成会话
  if (cmd == OTA_CMD_ABORT)
  {
    g_sess.active         = 0;
    g_sess.written_offset = 0;
    uint8_t ok = OTA_ERR_OK;
    return BuildResp(tx, max_tx, cmd, seq, &ok, 1);
  }

  uint8_t err = OTA_ERR_BAD_PARAM;
  return BuildResp(tx, max_tx, cmd, seq, &err, 1);
}
