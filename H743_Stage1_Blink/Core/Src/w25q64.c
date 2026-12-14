#include "w25q64.h"
#include <stdio.h>
#include <string.h>

static QSPI_HandleTypeDef *qspi_dev = NULL;

// W25Q64JV 8MB 顶部保留分区（避开低地址，互不干扰）
#define ADDR_CFG_SECTOR   0x7F0000UL  // 4KB 配置参数扇区
#define ADDR_LOG_SECTOR   0x7F1000UL  // 4KB 告警黑匣子日志扇区
#define MAX_LOG_SLOTS     128U        // 4096 / 32 = 128 条

#define CFG_MAGIC         0x43414231UL // "CAB1"
#define LOG_MAGIC         0x414C4D31UL // "ALM1"

typedef struct {
  uint32_t magic;
  uint16_t temp_hi_10;
  uint16_t humi_hi_10;
  uint32_t save_count;
  uint16_t crc16;
  uint16_t reserved;
} CabinetConfig_t; // 16 bytes

static W25Q64_Info_t g_info = {0};
static uint16_t g_cached_t_hi = 320;
static uint16_t g_cached_h_hi = 650;
static uint32_t g_last_seq    = 0;

// 内部 CRC-16 (Modbus 多项式 0xA001) 用于配置掉电完整性校验
static uint16_t W25Q64_CRC16(const uint8_t *buf, uint16_t len)
{
  uint16_t crc = 0xFFFF;
  for (uint16_t i = 0; i < len; i++)
  {
    crc ^= buf[i];
    for (uint8_t j = 0; j < 8; j++)
    {
      if (crc & 0x0001) crc = (crc >> 1) ^ 0xA001;
      else              crc >>= 1;
    }
  }
  return crc;
}

// ==================== 底层 QSPI 1-Line 指令封装（100% 稳定兼容） ====================
static HAL_StatusTypeDef W25Q64_WriteEnable(void)
{
  QSPI_CommandTypeDef cmd = {0};
  cmd.InstructionMode = QSPI_INSTRUCTION_1_LINE;
  cmd.Instruction     = 0x06; // Write Enable
  return HAL_QSPI_Command(qspi_dev, &cmd, 100);
}

static HAL_StatusTypeDef W25Q64_WaitBusy(uint32_t timeout_ms)
{
  QSPI_CommandTypeDef cmd = {0};
  cmd.InstructionMode = QSPI_INSTRUCTION_1_LINE;
  cmd.Instruction     = 0x05; // Read Status Register-1
  cmd.DataMode        = QSPI_DATA_1_LINE;
  cmd.NbData          = 1;

  uint32_t t0 = HAL_GetTick();
  uint8_t sr = 0x01;
  while (1)
  {
    if (HAL_QSPI_Command(qspi_dev, &cmd, 100) != HAL_OK) return HAL_ERROR;
    if (HAL_QSPI_Receive(qspi_dev, &sr, 100) != HAL_OK)  return HAL_ERROR;
    if ((sr & 0x01) == 0) return HAL_OK; // BUSY=0 完成
    if ((HAL_GetTick() - t0) > timeout_ms) return HAL_TIMEOUT;
  }
}

static HAL_StatusTypeDef W25Q64_ReadBytes(uint32_t addr, uint8_t *buf, uint32_t len)
{
  QSPI_CommandTypeDef cmd = {0};
  cmd.InstructionMode = QSPI_INSTRUCTION_1_LINE;
  cmd.Instruction     = 0x0B; // Fast Read
  cmd.AddressMode     = QSPI_ADDRESS_1_LINE;
  cmd.AddressSize     = QSPI_ADDRESS_24_BITS;
  cmd.Address         = addr;
  cmd.DummyCycles     = 8;
  cmd.DataMode        = QSPI_DATA_1_LINE;
  cmd.NbData          = len;

  if (HAL_QSPI_Command(qspi_dev, &cmd, 100) != HAL_OK) return HAL_ERROR;
  return HAL_QSPI_Receive(qspi_dev, buf, 200);
}

static HAL_StatusTypeDef W25Q64_EraseSector4K(uint32_t addr)
{
  if (W25Q64_WriteEnable() != HAL_OK) return HAL_ERROR;
  QSPI_CommandTypeDef cmd = {0};
  cmd.InstructionMode = QSPI_INSTRUCTION_1_LINE;
  cmd.Instruction     = 0x20; // 4KB Sector Erase
  cmd.AddressMode     = QSPI_ADDRESS_1_LINE;
  cmd.AddressSize     = QSPI_ADDRESS_24_BITS;
  cmd.Address         = addr & ~0xFFFUL;

  if (HAL_QSPI_Command(qspi_dev, &cmd, 100) != HAL_OK) return HAL_ERROR;
  return W25Q64_WaitBusy(600);
}

static HAL_StatusTypeDef W25Q64_PageProgram(uint32_t addr, const uint8_t *buf, uint32_t len)
{
  if (len == 0 || len > 256) return HAL_ERROR;
  if (W25Q64_WriteEnable() != HAL_OK) return HAL_ERROR;

  QSPI_CommandTypeDef cmd = {0};
  cmd.InstructionMode = QSPI_INSTRUCTION_1_LINE;
  cmd.Instruction     = 0x02; // Page Program
  cmd.AddressMode     = QSPI_ADDRESS_1_LINE;
  cmd.AddressSize     = QSPI_ADDRESS_24_BITS;
  cmd.Address         = addr;
  cmd.DataMode        = QSPI_DATA_1_LINE;
  cmd.NbData          = len;

  if (HAL_QSPI_Command(qspi_dev, &cmd, 100) != HAL_OK) return HAL_ERROR;
  if (HAL_QSPI_Transmit(qspi_dev, (uint8_t *)buf, 200) != HAL_OK) return HAL_ERROR;
  return W25Q64_WaitBusy(100);
}

// ==================== 公共业务 API ====================
uint8_t W25Q64_Init(QSPI_HandleTypeDef *hqspi)
{
  qspi_dev = hqspi;
  memset(&g_info, 0, sizeof(g_info));

  // 0. 发送标准复位与唤醒指令 (0x66 Enable Reset -> 0x99 Reset -> 0xAB Release Power-Down)
  QSPI_CommandTypeDef cmd = {0};
  cmd.InstructionMode = QSPI_INSTRUCTION_1_LINE;
  cmd.Instruction     = 0x66;
  HAL_QSPI_Command(qspi_dev, &cmd, 100);
  cmd.Instruction     = 0x99;
  HAL_QSPI_Command(qspi_dev, &cmd, 100);
  HAL_Delay(2);
  cmd.Instruction     = 0xAB;
  HAL_QSPI_Command(qspi_dev, &cmd, 100);
  HAL_Delay(1);

  // 1. 读 JEDEC ID (0x9F)
  memset(&cmd, 0, sizeof(cmd));
  cmd.InstructionMode = QSPI_INSTRUCTION_1_LINE;
  cmd.Instruction     = 0x9F;
  cmd.DataMode        = QSPI_DATA_1_LINE;
  cmd.NbData          = 3;

  if (HAL_QSPI_Command(qspi_dev, &cmd, 100) != HAL_OK ||
      HAL_QSPI_Receive(qspi_dev, g_info.jedec, 100) != HAL_OK)
  {
    printf("[W25Q64] QSPI Command FAIL!\r\n");
    return 1;
  }

  // Winbond (0xEF) + 64Mbit/8MB (0x17)
  if (g_info.jedec[0] != 0xEF || g_info.jedec[2] != 0x17)
  {
    printf("[W25Q64] Unexpected JEDEC=%02X-%02X-%02X\r\n",
           g_info.jedec[0], g_info.jedec[1], g_info.jedec[2]);
    return 2;
  }

  g_info.ready = 1;

  // 2. 扫描黑匣子扇区，恢复当前有效日志条数与最大序号
  AlarmLogEntry_t entry;
  g_info.log_count = 0;
  g_last_seq = 0;
  for (uint16_t i = 0; i < MAX_LOG_SLOTS; i++)
  {
    if (W25Q64_ReadBytes(ADDR_LOG_SECTOR + (uint32_t)i * sizeof(AlarmLogEntry_t),
                         (uint8_t *)&entry, sizeof(entry)) != HAL_OK)
      break;
    if (entry.magic == LOG_MAGIC)
    {
      g_info.log_count = i + 1;
      if (entry.seq > g_last_seq) g_last_seq = entry.seq;
    }
    else
    {
      break; // 遇到 0xFFFFFFFF 空白槽停止扫描
    }
  }

  printf("[W25Q64] OK! JEDEC=%02X-%02X-%02X (8MB) Logs=%u\r\n",
         g_info.jedec[0], g_info.jedec[1], g_info.jedec[2], g_info.log_count);
  return 0;
}

uint8_t W25Q64_LoadConfig(uint16_t *temp_hi_10, uint16_t *humi_hi_10)
{
  if (!g_info.ready) return 0;

  CabinetConfig_t cfg;
  if (W25Q64_ReadBytes(ADDR_CFG_SECTOR, (uint8_t *)&cfg, sizeof(cfg)) != HAL_OK)
    return 0;

  uint16_t calc_crc = W25Q64_CRC16((const uint8_t *)&cfg, 12);
  if (cfg.magic == CFG_MAGIC && cfg.crc16 == calc_crc &&
      cfg.temp_hi_10 >= 100 && cfg.temp_hi_10 <= 800 &&
      cfg.humi_hi_10 >= 100 && cfg.humi_hi_10 <= 950)
  {
    *temp_hi_10       = cfg.temp_hi_10;
    *humi_hi_10       = cfg.humi_hi_10;
    g_cached_t_hi     = cfg.temp_hi_10;
    g_cached_h_hi     = cfg.humi_hi_10;
    g_info.save_count = cfg.save_count;
    printf("[W25Q64] Config Loaded: T>%.1fC, H>%.1f%% (saves=%lu)\r\n",
           cfg.temp_hi_10 / 10.0f, cfg.humi_hi_10 / 10.0f, (unsigned long)cfg.save_count);
    return 1;
  }

  // 首次使用 Flash：写入初始默认值（32.0℃ / 65.0%）
  g_cached_t_hi = 0; // 强制触发首次写入
  W25Q64_SaveConfig(*temp_hi_10, *humi_hi_10);
  return 0;
}

uint8_t W25Q64_SaveConfig(uint16_t temp_hi_10, uint16_t humi_hi_10)
{
  if (!g_info.ready) return 1;
  if (temp_hi_10 == g_cached_t_hi && humi_hi_10 == g_cached_h_hi) return 0; // 值未变，跳过擦写护寿命

  CabinetConfig_t cfg = {0};
  cfg.magic      = CFG_MAGIC;
  cfg.temp_hi_10 = temp_hi_10;
  cfg.humi_hi_10 = humi_hi_10;
  cfg.save_count = g_info.save_count + 1;
  cfg.crc16      = W25Q64_CRC16((const uint8_t *)&cfg, 12);

  if (W25Q64_EraseSector4K(ADDR_CFG_SECTOR) != HAL_OK) return 2;
  if (W25Q64_PageProgram(ADDR_CFG_SECTOR, (const uint8_t *)&cfg, sizeof(cfg)) != HAL_OK) return 3;

  g_cached_t_hi     = temp_hi_10;
  g_cached_h_hi     = humi_hi_10;
  g_info.save_count = cfg.save_count;
  printf("[W25Q64] Config Saved (#%lu): T>%.1fC, H>%.1f%%\r\n",
         (unsigned long)cfg.save_count, temp_hi_10 / 10.0f, humi_hi_10 / 10.0f);
  return 0;
}

uint8_t W25Q64_AppendLog(uint8_t event_type, int16_t temp_10, uint16_t humi_10,
                         uint16_t t_lim_10, uint16_t h_lim_10)
{
  if (!g_info.ready) return 1;

  // 若 128 槽已写满，整扇区擦除后从槽 0 续写
  if (g_info.log_count >= MAX_LOG_SLOTS)
  {
    if (W25Q64_EraseSector4K(ADDR_LOG_SECTOR) != HAL_OK) return 2;
    g_info.log_count = 0;
  }

  AlarmLogEntry_t entry;
  memset(&entry, 0, sizeof(entry));
  entry.magic      = LOG_MAGIC;
  entry.seq        = ++g_last_seq;
  entry.uptime_s   = HAL_GetTick() / 1000U;
  entry.temp_10    = temp_10;
  entry.humi_10    = humi_10;
  entry.t_lim_10   = t_lim_10;
  entry.h_lim_10   = h_lim_10;
  entry.event_type = event_type;

  uint32_t addr = ADDR_LOG_SECTOR + (uint32_t)g_info.log_count * sizeof(AlarmLogEntry_t);
  if (W25Q64_PageProgram(addr, (const uint8_t *)&entry, sizeof(entry)) != HAL_OK)
    return 3;

  g_info.log_count++;
  return 0;
}

uint8_t W25Q64_GetRecentLogs(AlarmLogEntry_t *out, uint8_t max_cnt)
{
  if (!g_info.ready || !out || max_cnt == 0 || g_info.log_count == 0) return 0;

  uint8_t cnt = 0;
  int32_t idx = (int32_t)g_info.log_count - 1;
  while (idx >= 0 && cnt < max_cnt)
  {
    uint32_t addr = ADDR_LOG_SECTOR + (uint32_t)idx * sizeof(AlarmLogEntry_t);
    if (W25Q64_ReadBytes(addr, (uint8_t *)&out[cnt], sizeof(AlarmLogEntry_t)) != HAL_OK)
      break;
    if (out[cnt].magic == LOG_MAGIC) cnt++;
    idx--;
  }
  return cnt;
}

uint8_t W25Q64_ClearLogs(void)
{
  if (!g_info.ready) return 1;
  if (W25Q64_EraseSector4K(ADDR_LOG_SECTOR) != HAL_OK) return 2;
  g_info.log_count = 0;
  printf("[W25Q64] Black-Box Logs Cleared.\r\n");
  return 0;
}

void W25Q64_GetInfo(W25Q64_Info_t *info)
{
  if (info) *info = g_info;
}
