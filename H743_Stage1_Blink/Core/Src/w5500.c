#include "w5500.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

static SPI_HandleTypeDef *w5500_spi = NULL;
static uint8_t w5500_ready = 0;

// ==================== W5500 寄存器地址定义 ====================
// 公共寄存器 (BSB = 0x00)
#define REG_MR          0x0000
#define REG_GAR         0x0001
#define REG_SUBR        0x0005
#define REG_SHAR        0x0009
#define REG_SIPR        0x000F
#define REG_PHYCFGR     0x002E
#define REG_VERSIONR    0x0039

// Socket 寄存器偏移 (BSB = 4*sn + 1)
#define Sn_MR           0x0000
#define Sn_CR           0x0001
#define Sn_IR           0x0002
#define Sn_SR           0x0003
#define Sn_PORT         0x0004
#define Sn_TX_FSR       0x0020
#define Sn_TX_WR        0x0024
#define Sn_RX_RSR       0x0026
#define Sn_RX_RD        0x0028

// Socket 模式 / 命令 / 状态常量
#define Sn_MR_TCP       0x01

#define Sn_CR_OPEN      0x01
#define Sn_CR_LISTEN    0x02
#define Sn_CR_DISCON    0x08
#define Sn_CR_CLOSE     0x10
#define Sn_CR_SEND      0x20
#define Sn_CR_RECV      0x40

#define SOCK_CLOSED      0x00
#define SOCK_INIT        0x13
#define SOCK_LISTEN      0x14
#define SOCK_ESTABLISHED 0x17
#define SOCK_CLOSE_WAIT  0x1C

// ==================== 底层 SPI 读写封装 (VDM 变长模式) ====================
static void W5500_WriteBuf(uint16_t addr, uint8_t bsb, const uint8_t *buf, uint16_t len)
{
  uint8_t hdr[3] = {
    (uint8_t)(addr >> 8),
    (uint8_t)(addr & 0xFF),
    (uint8_t)((bsb << 3) | 0x04) // RWB=1 (Write), OM=00 (VDM)
  };
  W5500_CS_LOW();
  HAL_SPI_Transmit(w5500_spi, hdr, 3, 100);
  if (len > 0)
  {
    HAL_SPI_Transmit(w5500_spi, (uint8_t *)buf, len, 200);
  }
  W5500_CS_HIGH();
}

static void W5500_ReadBuf(uint16_t addr, uint8_t bsb, uint8_t *buf, uint16_t len)
{
  uint8_t hdr[3] = {
    (uint8_t)(addr >> 8),
    (uint8_t)(addr & 0xFF),
    (uint8_t)((bsb << 3) | 0x00) // RWB=0 (Read), OM=00 (VDM)
  };
  memset(buf, 0xFF, len);
  W5500_CS_LOW();
  HAL_SPI_Transmit(w5500_spi, hdr, 3, 100);
  if (len > 0)
  {
    HAL_SPI_Receive(w5500_spi, buf, len, 200);
  }
  W5500_CS_HIGH();
}

static void W5500_WriteReg8(uint16_t addr, uint8_t bsb, uint8_t val)
{
  W5500_WriteBuf(addr, bsb, &val, 1);
}

static uint8_t W5500_ReadReg8(uint16_t addr, uint8_t bsb)
{
  uint8_t val = 0;
  W5500_ReadBuf(addr, bsb, &val, 1);
  return val;
}

static void W5500_WriteReg16(uint16_t addr, uint8_t bsb, uint16_t val)
{
  uint8_t d[2] = { (uint8_t)(val >> 8), (uint8_t)(val & 0xFF) };
  W5500_WriteBuf(addr, bsb, d, 2);
}

static uint16_t W5500_ReadReg16(uint16_t addr, uint8_t bsb)
{
  uint8_t d[2] = {0};
  W5500_ReadBuf(addr, bsb, d, 2);
  return ((uint16_t)d[0] << 8) | d[1];
}

// 连续读两次直到一致，避免读取 16 位动态指针时出现高低字节撕裂
static uint16_t W5500_ReadReg16Stable(uint16_t addr, uint8_t bsb)
{
  uint16_t v1 = W5500_ReadReg16(addr, bsb);
  uint16_t v2 = W5500_ReadReg16(addr, bsb);
  uint8_t retry = 10;
  while (v1 != v2 && retry--)
  {
    v1 = v2;
    v2 = W5500_ReadReg16(addr, bsb);
  }
  return v2;
}

static void W5500_ExecCmd(uint8_t sn, uint8_t cmd)
{
  uint8_t reg_bsb = (uint8_t)(sn * 4 + 1);
  W5500_WriteReg8(Sn_CR, reg_bsb, cmd);
  uint32_t t0 = HAL_GetTick();
  while (W5500_ReadReg8(Sn_CR, reg_bsb) != 0)
  {
    if ((HAL_GetTick() - t0) > 50) break;
  }
}

// ==================== Socket 硬件收发缓冲区操作 ====================
static uint16_t W5500_Recv(uint8_t sn, uint8_t *buf, uint16_t max_len)
{
  uint8_t reg_bsb = (uint8_t)(sn * 4 + 1);
  uint8_t rx_bsb  = (uint8_t)(sn * 4 + 3);

  uint16_t rsr = W5500_ReadReg16Stable(Sn_RX_RSR, reg_bsb);
  if (rsr == 0) return 0;

  uint16_t copy_len = (rsr > max_len) ? max_len : rsr;
  uint16_t rd_ptr = W5500_ReadReg16(Sn_RX_RD, reg_bsb);

  W5500_ReadBuf(rd_ptr, rx_bsb, buf, copy_len);

  // 推进硬件读指针（跳过本次收到的全部 rsr 字节，防残留粘包）
  rd_ptr += rsr;
  W5500_WriteReg16(Sn_RX_RD, reg_bsb, rd_ptr);
  W5500_ExecCmd(sn, Sn_CR_RECV);
  return copy_len;
}

static uint16_t W5500_Send(uint8_t sn, const uint8_t *buf, uint16_t len)
{
  uint8_t reg_bsb = (uint8_t)(sn * 4 + 1);
  uint8_t tx_bsb  = (uint8_t)(sn * 4 + 2);
  if (len == 0) return 0;

  // 等待 TX 缓冲区有足够空间（带超时防死锁）
  uint32_t t0 = HAL_GetTick();
  while (W5500_ReadReg16Stable(Sn_TX_FSR, reg_bsb) < len)
  {
    if ((HAL_GetTick() - t0) > 100) return 0;
  }

  uint16_t wr_ptr = W5500_ReadReg16(Sn_TX_WR, reg_bsb);
  W5500_WriteBuf(wr_ptr, tx_bsb, buf, len);

  wr_ptr += len;
  W5500_WriteReg16(Sn_TX_WR, reg_bsb, wr_ptr);
  W5500_WriteReg8(Sn_IR, reg_bsb, 0x10); // 清除 SEND_OK 标志
  W5500_ExecCmd(sn, Sn_CR_SEND);

  t0 = HAL_GetTick();
  while ((W5500_ReadReg8(Sn_IR, reg_bsb) & 0x18) == 0) // 等待 SEND_OK 或 TIMEOUT
  {
    if ((HAL_GetTick() - t0) > 150) break;
  }
  W5500_WriteReg8(Sn_IR, reg_bsb, 0x18);
  return len;
}

// ==================== 公共初始化与状态 API ====================
uint8_t W5500_Init(SPI_HandleTypeDef *hspi)
{
  w5500_spi = hspi;
  w5500_ready = 0;

  // 1. 硬件复位时序（低电平保持 >= 500us，释放后等 PLL 稳定）
  W5500_CS_HIGH();
  W5500_RST_HIGH();
  HAL_Delay(10);
  W5500_RST_LOW();
  HAL_Delay(20);
  W5500_RST_HIGH();
  HAL_Delay(80);

  // 2. 通信自检：读取芯片版本号 VERSIONR(0x0039)，正常芯片恒为 0x04
  uint8_t ver = W5500_ReadReg8(REG_VERSIONR, 0x00);
  if (ver != 0x04)
  {
    printf("[W5500] Init FAIL! VERSIONR=0x%02X (expect 0x04)\r\n", ver);
    return ver ? ver : 0xFF;
  }

  // 3. 软件复位清空寄存器
  W5500_WriteReg8(REG_MR, 0x00, 0x80);
  HAL_Delay(20);

  // 4. 配置静态网络参数：MAC / 网关 / 掩码 / 本机 IP
  const uint8_t mac[6]  = {0x00, 0x08, 0xDC, 0x74, 0x30, 0x01};
  const uint8_t gw[4]   = {W5500_IP_0, W5500_IP_1, W5500_IP_2, 1};
  const uint8_t sub[4]  = {255, 255, 255, 0};
  const uint8_t ip[4]   = {W5500_IP_0, W5500_IP_1, W5500_IP_2, W5500_IP_3};

  W5500_WriteBuf(REG_SHAR, 0x00, mac, 6);
  W5500_WriteBuf(REG_GAR,  0x00, gw,  4);
  W5500_WriteBuf(REG_SUBR, 0x00, sub, 4);
  W5500_WriteBuf(REG_SIPR, 0x00, ip,  4);

  // 5. 回读 IP 二次验证 SPI 写入链路
  uint8_t ip_chk[4] = {0};
  W5500_ReadBuf(REG_SIPR, 0x00, ip_chk, 4);
  printf("[W5500] OK! Ver=0x%02X IP=%d.%d.%d.%d Link=%s\r\n",
         ver, ip_chk[0], ip_chk[1], ip_chk[2], ip_chk[3],
         W5500_IsLinkUp() ? "UP" : "DOWN");

  w5500_ready = 1;
  return 0;
}

uint8_t W5500_IsLinkUp(void)
{
  if (!w5500_spi) return 0;
  return (W5500_ReadReg8(REG_PHYCFGR, 0x00) & 0x01) ? 1 : 0;
}

// ==================== Socket 0: 工业标准 Modbus-TCP 服务器 (:502) ====================
static void W5500_ServeModbusTCP(uint16_t *mb_regs, uint16_t reg_count)
{
  const uint8_t sn = 0;
  const uint8_t reg_bsb = sn * 4 + 1;
  uint8_t sr = W5500_ReadReg8(Sn_SR, reg_bsb);

  switch (sr)
  {
    case SOCK_CLOSED:
      W5500_WriteReg8(Sn_MR, reg_bsb, Sn_MR_TCP);
      W5500_WriteReg16(Sn_PORT, reg_bsb, W5500_MODBUS_PORT);
      W5500_ExecCmd(sn, Sn_CR_OPEN);
      break;

    case SOCK_INIT:
      W5500_ExecCmd(sn, Sn_CR_LISTEN);
      break;

    case SOCK_ESTABLISHED:
    {
      uint8_t rx[64];
      uint16_t len = W5500_Recv(sn, rx, sizeof(rx));
      // 标准 Modbus-TCP 最小长度：7字节 MBAP 头 + 5字节 PDU = 12字节
      if (len >= 12 && rx[2] == 0x00 && rx[3] == 0x00)
      {
        uint8_t func = rx[7];
        uint8_t tx[64];

        if (func == 0x03) // 功能码 03H：读多个保持寄存器
        {
          uint16_t start_addr = ((uint16_t)rx[8] << 8) | rx[9];
          uint16_t cnt        = ((uint16_t)rx[10] << 8) | rx[11];
          if (cnt > 0 && (start_addr + cnt) <= reg_count)
          {
            uint16_t pdu_len = 3 + cnt * 2; // UnitID(1) + Func(1) + ByteCnt(1) + Data
            tx[0] = rx[0]; tx[1] = rx[1];   // 原样回传 Transaction ID
            tx[2] = 0x00;  tx[3] = 0x00;    // Protocol ID = 0
            tx[4] = (uint8_t)(pdu_len >> 8);
            tx[5] = (uint8_t)(pdu_len & 0xFF);
            tx[6] = rx[6];                  // 原样回传 Unit ID
            tx[7] = 0x03;
            tx[8] = (uint8_t)(cnt * 2);
            for (uint16_t i = 0; i < cnt; i++)
            {
              uint16_t v = mb_regs[start_addr + i];
              tx[9 + i * 2]     = (uint8_t)(v >> 8);
              tx[9 + i * 2 + 1] = (uint8_t)(v & 0xFF);
            }
            W5500_Send(sn, tx, 9 + cnt * 2);
          }
        }
        else if (func == 0x06) // 功能码 06H：远程改写单个报警阈值寄存器
        {
          uint16_t reg_addr = ((uint16_t)rx[8] << 8) | rx[9];
          uint16_t reg_val  = ((uint16_t)rx[10] << 8) | rx[11];
          if ((reg_addr == 3 && reg_val >= 100 && reg_val <= 800) ||
              (reg_addr == 4 && reg_val >= 100 && reg_val <= 950))
          {
            mb_regs[reg_addr] = reg_val;
            W5500_Send(sn, rx, 12); // 标准 06H 原样回显 12 字节确认帧
            printf("[Modbus-TCP] Reg[%d] Updated -> %d\r\n", reg_addr, reg_val);
          }
        }
      }
      break;
    }

    case SOCK_CLOSE_WAIT:
      W5500_ExecCmd(sn, Sn_CR_DISCON);
      break;

    default:
      break;
  }
}

// ==================== Socket 1: 嵌入式微型 Web 监控页 (:80) ====================
static char http_tx_buf[1400];

static void W5500_ServeHttp(uint16_t *mb_regs, uint16_t reg_count)
{
  const uint8_t sn = 1;
  const uint8_t reg_bsb = sn * 4 + 1;
  uint8_t sr = W5500_ReadReg8(Sn_SR, reg_bsb);

  switch (sr)
  {
    case SOCK_CLOSED:
      W5500_WriteReg8(Sn_MR, reg_bsb, Sn_MR_TCP);
      W5500_WriteReg16(Sn_PORT, reg_bsb, W5500_HTTP_PORT);
      W5500_ExecCmd(sn, Sn_CR_OPEN);
      break;

    case SOCK_INIT:
      W5500_ExecCmd(sn, Sn_CR_LISTEN);
      break;

    case SOCK_ESTABLISHED:
    {
      char rx[256];
      uint16_t len = W5500_Recv(sn, (uint8_t *)rx, sizeof(rx) - 1);
      if (len > 0)
      {
        rx[len] = '\0';

        // 支持网页快捷按钮修改温度上限：GET /set?t=250 或 /set?t=320
        char *p = strstr(rx, "GET /set?t=");
        if (p && reg_count >= 5)
        {
          int val = atoi(p + 11);
          if (val >= 100 && val <= 800)
          {
            mb_regs[3] = (uint16_t)val;
            printf("[HTTP] Temp Limit Updated -> %.1fC\r\n", val / 10.0f);
          }
        }

        float t    = ((int16_t)mb_regs[0]) / 10.0f;
        float h    = mb_regs[1] / 10.0f;
        uint8_t al = (uint8_t)mb_regs[2];
        float t_hi = mb_regs[3] / 10.0f;
        float h_hi = mb_regs[4] / 10.0f;

        int n = snprintf(http_tx_buf, sizeof(http_tx_buf),
          "HTTP/1.1 200 OK\r\n"
          "Content-Type: text/html; charset=utf-8\r\n"
          "Connection: close\r\n\r\n"
          "<!DOCTYPE html><html><head><meta charset='utf-8'>"
          "<meta http-equiv='refresh' content='2;url=/'>"
          "<title>STM32H743 机柜监控</title>"
          "<style>body{background:#0f172a;color:#f8fafc;font-family:sans-serif;text-align:center;margin:24px}"
          ".card{display:inline-block;background:#1e293b;border-radius:12px;padding:18px 28px;margin:10px;min-width:150px}"
          ".val{font-size:38px;font-weight:bold;color:#38bdf8}"
          ".st{display:inline-block;padding:12px 32px;border-radius:8px;font-size:20px;font-weight:bold;margin:14px;background:%s}"
          "a{display:inline-block;margin:8px;padding:10px 18px;background:#334155;color:#fff;text-decoration:none;border-radius:6px}</style>"
          "</head><body><h2>STM32H743 工业机柜环境监护系统 (W5500)</h2>"
          "<div class='card'><div>实时温度</div><div class='val'>%.1f &deg;C</div></div>"
          "<div class='card'><div>实时湿度</div><div class='val'>%.1f %%</div></div><br>"
          "<div class='st'>%s</div>"
          "<p>当前告警阈值：温度 &gt; %.1f&deg;C ｜ 湿度 &gt; %.1f%% ｜ Modbus-TCP 端口: 502</p>"
          "<a href='/set?t=250'>测试报警 (设上限25.0&deg;C)</a>"
          "<a href='/set?t=320'>恢复正常 (设上限32.0&deg;C)</a>"
          "</body></html>",
          al ? "#dc2626" : "#16a34a",
          t, h,
          al ? "!! ALARM ACTIVE 告警中 !!" : "STATUS: NORMAL 运行正常",
          t_hi, h_hi);

        if (n > 0)
        {
          if (n >= (int)sizeof(http_tx_buf)) n = sizeof(http_tx_buf) - 1;
          W5500_Send(sn, (const uint8_t *)http_tx_buf, (uint16_t)n);
        }
        W5500_ExecCmd(sn, Sn_CR_DISCON);
      }
      break;
    }

    case SOCK_CLOSE_WAIT:
      W5500_ExecCmd(sn, Sn_CR_DISCON);
      break;

    default:
      break;
  }
}

void W5500_PollServices(uint16_t *mb_regs, uint16_t reg_count)
{
  if (!w5500_ready) return;
  W5500_ServeModbusTCP(mb_regs, reg_count);
  W5500_ServeHttp(mb_regs, reg_count);
}
