#include "w5500.h"
#include "app_rtos.h"
#include "w25q64.h"
#include "ota_service.h"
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
  uint16_t sent = 0;

  // 自动按 1024 字节硬件分片流式发送，突破单 Socket 2KB 发送缓冲限制
  while (sent < len)
  {
    uint16_t chunk = (uint16_t)(len - sent);
    if (chunk > 1024U) chunk = 1024U;

    uint32_t t0 = HAL_GetTick();
    while (W5500_ReadReg16Stable(Sn_TX_FSR, reg_bsb) < chunk)
    {
      if ((HAL_GetTick() - t0) > 150) return sent;
    }

    uint16_t wr_ptr = W5500_ReadReg16(Sn_TX_WR, reg_bsb);
    W5500_WriteBuf(wr_ptr, tx_bsb, buf + sent, chunk);

    wr_ptr += chunk;
    W5500_WriteReg16(Sn_TX_WR, reg_bsb, wr_ptr);
    W5500_WriteReg8(Sn_IR, reg_bsb, 0x18); // 清除 SEND_OK 与 TIMEOUT 标志
    W5500_ExecCmd(sn, Sn_CR_SEND);

    t0 = HAL_GetTick();
    while ((W5500_ReadReg8(Sn_IR, reg_bsb) & 0x18) == 0)
    {
      if ((HAL_GetTick() - t0) > 200) break;
    }
    uint8_t ir = W5500_ReadReg8(Sn_IR, reg_bsb);
    W5500_WriteReg8(Sn_IR, reg_bsb, 0x18);
    if (ir & 0x08) break; // TIMEOUT 中止
    sent += chunk;
  }
  return sent;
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
            W25Q64_SaveConfig(mb_regs[3], mb_regs[4]); // 掉电持久保存到 W25Q64
            W5500_Send(sn, rx, 12); // 标准 06H 原样回显 12 字节确认帧
            printf("[Modbus-TCP] Reg[%d] Updated -> %d (Saved to W25Q64)\r\n", reg_addr, reg_val);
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

// ==================== Socket 1: 嵌入式工业 Web 控制台 (:80) ====================
// 支持：1) GET / -> 零外链暗色大屏 SPA (AJAX 无刷新 + Canvas 实时双曲线 + 自定义阈值表单 + FreeRTOS 诊断)
//      2) GET /api/status -> 轻量实时 JSON
//      3) GET /api/set?t=XXX&h=YYY -> 安全校验并同步修改温湿度双阈值
//      4) GET /favicon.ico -> 204 No Content

static const char HTTP_INDEX_HTML[] =
"HTTP/1.1 200 OK\r\n"
"Content-Type: text/html; charset=utf-8\r\n"
"Cache-Control: no-cache\r\n"
"Connection: close\r\n\r\n"
"<!DOCTYPE html><html lang='zh-CN'><head><meta charset='utf-8'>"
"<meta name='viewport' content='width=device-width,initial-scale=1'>"
"<title>STM32H743 工业机柜监护控制台</title>"
"<style>"
":root{--bg:#0b1120;--card:#131c31;--bd:#1e293b;--tx:#f1f5f9;--sub:#94a3b8;--cy:#38bdf8;--yl:#facc15;--gn:#22c55e;--rd:#ef4444}"
"*{box-sizing:border-box;margin:0;padding:0}"
"body{background:var(--bg);color:var(--tx);font-family:'Segoe UI',system-ui,sans-serif;padding:18px;max-width:960px;margin:0 auto}"
".top{display:flex;justify-content:space-between;align-items:center;flex-wrap:wrap;gap:10px;margin-bottom:16px;padding-bottom:12px;border-bottom:1px solid var(--bd)}"
".top h1{font-size:20px;letter-spacing:.5px}.top small{color:var(--sub);font-size:12px;display:block;margin-top:3px}"
".badge{padding:6px 14px;border-radius:99px;font-weight:700;font-size:13px;display:inline-flex;align-items:center;gap:7px}"
".ok{background:rgba(34,197,94,.16);color:var(--gn);border:1px solid rgba(34,197,94,.4)}"
".err{background:rgba(239,68,68,.2);color:#fca5a5;border:1px solid var(--rd);animation:p 1s infinite}"
"@keyframes p{50%{opacity:.55}}"
".grid{display:grid;grid-template-columns:repeat(auto-fit,minmax(220px,1fr));gap:14px;margin-bottom:14px}"
".card{background:var(--card);border:1px solid var(--bd);border-radius:12px;padding:16px}"
".lbl{font-size:12px;color:var(--sub);margin-bottom:6px;display:flex;justify-content:space-between}"
".val{font-size:40px;font-weight:800;line-height:1.1}.tval{color:var(--yl)}.hval{color:var(--cy)}"
".unit{font-size:16px;color:var(--sub);font-weight:500;margin-left:4px}"
".subinfo{margin-top:8px;font-size:12px;color:var(--sub)}"
"canvas{width:100%;height:200px;display:block;background:#080d1a;border-radius:8px;border:1px solid var(--bd)}"
".row{display:flex;flex-wrap:wrap;gap:10px;align-items:center;margin-top:10px}"
"input{background:#080d1a;border:1px solid #334155;color:#fff;padding:8px 10px;border-radius:7px;width:96px;font-size:14px}"
"button{background:#2563eb;color:#fff;border:none;padding:8px 14px;border-radius:7px;font-size:13px;font-weight:600;cursor:pointer}"
"button:hover{filter:brightness(1.12)}.btn-r{background:#dc2626}.btn-g{background:#16a34a}.btn-s{background:#334155}"
".diag{display:grid;grid-template-columns:repeat(auto-fit,minmax(170px,1fr));gap:10px;margin-top:10px}"
".dbox{background:#080d1a;border:1px solid var(--bd);border-radius:8px;padding:10px;font-size:12px}"
".dbox b{display:block;font-size:16px;color:#e2e8f0;margin-top:3px}"
".bar{height:6px;background:#1e293b;border-radius:4px;overflow:hidden;margin-top:6px}.bar i{display:block;height:100%;background:var(--gn)}"
"#msg{font-size:12px;color:var(--gn);min-height:18px;margin-top:8px}"
"table{width:100%;border-collapse:collapse;margin-top:10px;font-size:12px}"
"th,td{padding:7px 8px;border-bottom:1px solid var(--bd);text-align:left}th{color:var(--sub);font-weight:600}"
".tag-a{color:#fca5a5;font-weight:700}.tag-r{color:#86efac;font-weight:700}"
"</style></head><body>"
"<div class='top'><div><h1>STM32H743 工业机柜环境监护控制台</h1>"
"<small id='subHdr'>FreeRTOS CMSIS_V2 · W5500 (192.168.10.100) · Modbus-TCP :502 · OTA :6000</small></div>"
"<div id='st' class='badge ok'>● 连接中...</div></div>"
"<div class='grid'>"
"<div class='card'><div class='lbl'><span>实时温度 (SHT30)</span><span id='tlTag'>上限 32.0℃</span></div>"
"<div class='val tval'><span id='t'>--.-</span><span class='unit'>℃</span></div>"
"<div class='subinfo' id='tDelta'>等待采样...</div></div>"
"<div class='card'><div class='lbl'><span>实时湿度 (SHT30)</span><span id='hlTag'>上限 65.0%</span></div>"
"<div class='val hval'><span id='h'>--.-</span><span class='unit'>%RH</span></div>"
"<div class='subinfo' id='hDelta'>等待采样...</div></div>"
"<div class='card'><div class='lbl'><span>系统运行与看门狗 (IWDG1)</span><span>4.0s 联合监督</span></div>"
"<div class='val' style='font-size:28px;color:#a7f3d0;margin-top:6px' id='up'>00:00:00</div>"
"<div class='subinfo'>联合喂狗次数: <b id='wdg' style='color:#fff'>0</b> ｜ <span id='net'>在线</span></div></div>"
"</div>"
"<div class='card' style='margin-bottom:14px'><div class='lbl'><span>实时温湿度双通道趋势曲线（最近 60 秒）</span>"
"<span><span style='color:var(--yl)'>■ 温度(℃)</span> &nbsp; <span style='color:var(--cy)'>■ 湿度(%)</span></span></div>"
"<canvas id='cv' width='880' height='200'></canvas></div>"
"<div class='card' style='margin-bottom:14px'><div class='lbl'><span>远程滞回报警阈值设置（同步生效于彩屏 + 蜂鸣器 + Modbus 寄存器）</span></div>"
"<div class='row'>"
"<label>温度上限(℃): <input id='inT' type='number' step='0.5' min='10' max='80' value='32.0'></label>"
"<label>湿度上限(%): <input id='inH' type='number' step='1' min='10' max='95' value='65.0'></label>"
"<button onclick='applyLim()'>保存并同步到硬件</button>"
"<button class='btn-r' onclick='quickSet(250,650)'>报警联动测试 (25℃)</button>"
"<button class='btn-g' onclick='quickSet(320,650)'>恢复默认 (32℃/65%)</button>"
"</div><div id='msg'></div></div>"
"<div class='card' style='margin-bottom:14px'><div class='lbl'><span>FreeRTOS 实时内核诊断（堆余量 & 4 任务栈高水位）</span><span>总堆 32768 B / 单任务栈 2048 B</span></div>"
"<div class='diag'>"
"<div class='dbox'>当前空闲堆 (FreeHeap)<b id='heap'>--</b><div class='bar'><i id='bHeap' style='width:50%'></i></div></div>"
"<div class='dbox'>历史最低堆 (MinEver)<b id='minH'>--</b><div class='bar'><i id='bMinH' style='width:50%'></i></div></div>"
"<div class='dbox'>Task_Comm 剩余栈<b id='s0'>--</b><div class='bar'><i id='b0'></i></div></div>"
"<div class='dbox'>Task_Sensor 剩余栈<b id='s1'>--</b><div class='bar'><i id='b1'></i></div></div>"
"<div class='dbox'>Task_UI 剩余栈<b id='s2'>--</b><div class='bar'><i id='b2'></i></div></div>"
"<div class='dbox'>Task_Sup 剩余栈<b id='s3'>--</b><div class='bar'><i id='b3'></i></div></div>"
"</div></div>"
"<div class='card'><div class='lbl'><span>W25Q64 (8MB QSPI Flash) 掉电参数记忆 & 告警黑匣子</span>"
"<span id='fInfo'>Flash 检测中...</span></div>"
"<div class='row' style='margin-top:4px'>"
"<button class='btn-s' onclick='loadLogs()'>刷新黑匣子记录</button>"
"<button class='btn-r' onclick='clearLogs()'>清空历史日志</button></div>"
"<table><thead><tr><th>#序号</th><th>事件</th><th>发生时刻</th><th>温度</th><th>湿度</th><th>当时阈值</th></tr></thead>"
"<tbody id='logTb'><tr><td colspan='6' style='color:#94a3b8'>加载中...</td></tr></tbody></table></div>"
"<script>"
"const th=[],hh=[],MAX=60;let initIn=false;"
"const $=id=>document.getElementById(id);"
"function fmt(s){const h=Math.floor(s/3600),m=Math.floor(s%3600/60),c=s%60;return [h,m,c].map(v=>String(v).padStart(2,'0')).join(':')}"
"function draw(tl,hl){"
"const cv=$('cv'),ctx=cv.getContext('2d'),W=cv.width,H=cv.height;"
"ctx.clearRect(0,0,W,H);ctx.strokeStyle='#1e293b';ctx.lineWidth=1;"
"for(let i=1;i<5;i++){let y=H*i/5;ctx.beginPath();ctx.moveTo(0,y);ctx.lineTo(W,y);ctx.stroke()}"
"const mapY=(v,mn,mx)=>H-14-(Math.max(mn,Math.min(mx,v))-mn)/(mx-mn)*(H-28);"
"ctx.setLineDash([5,5]);ctx.strokeStyle='rgba(250,204,21,.45)';let ty=mapY(tl,15,50);ctx.beginPath();ctx.moveTo(0,ty);ctx.lineTo(W,ty);ctx.stroke();"
"ctx.strokeStyle='rgba(56,189,248,.35)';let hy=mapY(hl,0,100);ctx.beginPath();ctx.moveTo(0,hy);ctx.lineTo(W,hy);ctx.stroke();ctx.setLineDash([]);"
"const plot=(arr,mn,mx,col)=>{if(arr.length<2)return;ctx.strokeStyle=col;ctx.lineWidth=2.4;ctx.beginPath();"
"arr.forEach((v,i)=>{let x=i*(W/(MAX-1)),y=mapY(v,mn,mx);i?ctx.lineTo(x,y):ctx.moveTo(x,y)});ctx.stroke()};"
"plot(th,15,50,'#facc15');plot(hh,0,100,'#38bdf8');"
"}"
"async function poll(){try{"
"const r=await fetch('/api/status',{cache:'no-store'});const d=await r.json();"
"$('t').textContent=d.t.toFixed(1);$('h').textContent=d.h.toFixed(1);"
"$('tlTag').textContent='上限 '+d.tl.toFixed(1)+'℃';$('hlTag').textContent='上限 '+d.hl.toFixed(1)+'%';"
"$('tDelta').textContent='距离告警余量: '+(d.tl-d.t).toFixed(1)+' ℃ (回差 1.5℃)';"
"$('hDelta').textContent='距离告警余量: '+(d.hl-d.h).toFixed(1)+' % (回差 5.0%)';"
"if(!initIn){$('inT').value=d.tl.toFixed(1);$('inH').value=d.hl.toFixed(1);initIn=true;}"
"const st=$('st');const alMap=['● 系统状态：运行正常','▲ 告警：温度超限！','▲ 告警：湿度超限！','▲ 告警：温湿度超限！'];"
"st.className=d.al?'badge err':'badge ok';st.textContent=alMap[d.al&3];"
"if(d.slot)$('subHdr').textContent='当前运行: Slot '+d.slot+' v'+d.ver+' (OTA:'+d.ota+'次 / 回滚:'+d.rb+'次) · W5500 :502/:80/:6000';"
"$('up').textContent=fmt(d.up);$('wdg').textContent=d.wdg;$('net').textContent='延迟正常 · 已同步';"
"$('heap').textContent=d.heap+' B';$('bHeap').style.width=(d.heap/327.68).toFixed(1)+'%';"
"$('minH').textContent=d.minHeap+' B';$('bMinH').style.width=(d.minHeap/327.68).toFixed(1)+'%';"
"d.stk.forEach((v,i)=>{$('s'+i).textContent=v+' B';$('b'+i).style.width=Math.min(100,(v/20.48)).toFixed(1)+'%';});"
"th.push(d.t);hh.push(d.h);if(th.length>MAX){th.shift();hh.shift();}draw(d.tl,d.hl);"
"}catch(e){$('net').textContent='重连中...';}}"
"async function quickSet(t10,h10){try{"
"const r=await fetch('/api/set?t='+t10+'&h='+h10);const d=await r.json();"
"if(d.ok){$('inT').value=d.tl.toFixed(1);$('inH').value=d.hl.toFixed(1);"
"$('msg').textContent='✔ 已写入 STM32 并掉电保存至 W25Q64 Flash：温度上限 '+d.tl.toFixed(1)+'℃，湿度上限 '+d.hl.toFixed(1)+'%';poll();setTimeout(loadLogs,400);}"
"}catch(e){$('msg').textContent='✖ 下发失败，请检查网络连接';}}"
"function applyLim(){const tv=Math.round(parseFloat($('inT').value)*10),hv=Math.round(parseFloat($('inH').value)*10);"
"if(isNaN(tv)||isNaN(hv)||tv<100||tv>800||hv<100||hv>950){$('msg').textContent='✖ 范围非法：温度 10~80℃，湿度 10~95%';return;}"
"quickSet(tv,hv);}"
"async function loadLogs(){try{"
"const r=await fetch('/api/logs',{cache:'no-store'});const d=await r.json();"
"$('fInfo').textContent=(d.ok?'JEDEC '+d.jedec+' (8MB)':'Flash异常')+' ｜ 参数已掉电保存 '+d.saves+' 次 ｜ 日志 '+d.total+'/128 条';"
"const tb=$('logTb');if(!d.logs.length){tb.innerHTML=\"<tr><td colspan='6' style='color:#94a3b8'>暂无告警事件记录（点上方「报警联动测试」即可产生掉电黑匣子日志）</td></tr>\";return;}"
"const evMap=['● 恢复正常','▲ 温度超限','▲ 湿度超限','▲ 温湿度超限'];"
"tb.innerHTML=d.logs.map(x=>`<tr><td>#${x.seq}</td><td class='${x.ev?'tag-a':'tag-r'}'>${evMap[x.ev&3]}</td><td>${fmt(x.up)}</td><td>${x.t.toFixed(1)}℃</td><td>${x.h.toFixed(1)}%</td><td>T>${x.tl.toFixed(1)}℃ / H>${x.hl.toFixed(1)}%</td></tr>`).join('');"
"}catch(e){}}"
"async function clearLogs(){try{await fetch('/api/logs/clear');loadLogs();}catch(e){}}"
"poll();loadLogs();setInterval(poll,1000);setInterval(loadLogs,5000);"
"</script></body></html>";

static char     http_tx_buf[1400];
static uint32_t http_conn_tick = 0;

static void W5500_ServeHttp(uint16_t *mb_regs, uint16_t reg_count)
{
  const uint8_t sn = 1;
  const uint8_t reg_bsb = sn * 4 + 1;
  uint8_t sr = W5500_ReadReg8(Sn_SR, reg_bsb);

  switch (sr)
  {
    case SOCK_CLOSED:
      http_conn_tick = 0;
      W5500_WriteReg8(Sn_MR, reg_bsb, Sn_MR_TCP);
      W5500_WriteReg16(Sn_PORT, reg_bsb, W5500_HTTP_PORT);
      W5500_ExecCmd(sn, Sn_CR_OPEN);
      break;

    case SOCK_INIT:
      http_conn_tick = 0;
      W5500_ExecCmd(sn, Sn_CR_LISTEN);
      break;

    case SOCK_ESTABLISHED:
    {
      if (http_conn_tick == 0) http_conn_tick = HAL_GetTick();
      char rx[256];
      uint16_t len = W5500_Recv(sn, (uint8_t *)rx, sizeof(rx) - 1);
      if (len == 0)
      {
        // 防浏览器空闲预连接霸占单 Socket 1：超过 1.5s 无数据主动断开释放
        if ((HAL_GetTick() - http_conn_tick) > 1500U)
        {
          http_conn_tick = 0;
          W5500_ExecCmd(sn, Sn_CR_DISCON);
        }
        break;
      }
      http_conn_tick = 0;
      if (len > 0)
      {
        rx[len] = '\0';

        if (strncmp(rx, "GET /favicon.ico", 16) == 0)
        {
          static const char resp204[] = "HTTP/1.1 204 No Content\r\nConnection: close\r\n\r\n";
          W5500_Send(sn, (const uint8_t *)resp204, (uint16_t)(sizeof(resp204) - 1));
        }
        else if (strncmp(rx, "GET /api/status", 15) == 0)
        {
          CabinetDiag_t diag = {0};
          CabinetRTOS_GetDiag(&diag);
          uint32_t ota_c = 0, rb_c = 0;
          OTA_GetStats(&ota_c, &rb_c, NULL);
          float t    = ((int16_t)mb_regs[0]) / 10.0f;
          float h    = mb_regs[1] / 10.0f;
          uint8_t al = (uint8_t)mb_regs[2];
          float t_hi = mb_regs[3] / 10.0f;
          float h_hi = mb_regs[4] / 10.0f;

          int n = snprintf(http_tx_buf, sizeof(http_tx_buf),
            "HTTP/1.1 200 OK\r\n"
            "Content-Type: application/json\r\n"
            "Cache-Control: no-store\r\n"
            "Connection: close\r\n\r\n"
            "{\"t\":%.1f,\"h\":%.1f,\"al\":%u,\"tl\":%.1f,\"hl\":%.1f,"
            "\"up\":%lu,\"wdg\":%lu,\"heap\":%lu,\"minHeap\":%lu,"
            "\"stk\":[%lu,%lu,%lu,%lu],\"slot\":\"%c\",\"ver\":\"%s\",\"ota\":%lu,\"rb\":%lu}",
            t, h, (unsigned)al, t_hi, h_hi,
            (unsigned long)diag.uptime_s, (unsigned long)diag.wdg_feeds,
            (unsigned long)diag.free_heap, (unsigned long)diag.min_free_heap,
            (unsigned long)diag.stack_free_bytes[0], (unsigned long)diag.stack_free_bytes[1],
            (unsigned long)diag.stack_free_bytes[2], (unsigned long)diag.stack_free_bytes[3],
            OTA_GetCurrentSlotChar(), OTA_GetCurrentVersion(),
            (unsigned long)ota_c, (unsigned long)rb_c);
          if (n > 0)
          {
            if (n >= (int)sizeof(http_tx_buf)) n = sizeof(http_tx_buf) - 1;
            W5500_Send(sn, (const uint8_t *)http_tx_buf, (uint16_t)n);
          }
        }
        else if (strncmp(rx, "GET /api/set?", 13) == 0 || strncmp(rx, "GET /set?", 9) == 0)
        {
          uint8_t ok = 0;
          // 只解析请求行 URL（截断在第二个空格处），避免误匹配 HTTP 请求头
          char *sp = strchr(rx + 4, ' ');
          if (sp) *sp = '\0';
          if (reg_count >= 5)
          {
            char *pt = strstr(rx, "t=");
            if (pt)
            {
              int v = atoi(pt + 2);
              if (v >= 100 && v <= 800) { mb_regs[3] = (uint16_t)v; ok = 1; }
            }
            char *ph = strstr(rx, "h=");
            if (ph)
            {
              int v = atoi(ph + 2);
              if (v >= 100 && v <= 950) { mb_regs[4] = (uint16_t)v; ok = 1; }
            }
            if (ok)
            {
              W25Q64_SaveConfig(mb_regs[3], mb_regs[4]); // 同步掉电保存到 W25Q64
              printf("[HTTP] Limits -> T>%.1fC, H>%.1f%% (Saved to W25Q64)\r\n", mb_regs[3] / 10.0f, mb_regs[4] / 10.0f);
            }
          }
          int n = snprintf(http_tx_buf, sizeof(http_tx_buf),
            "HTTP/1.1 200 OK\r\n"
            "Content-Type: application/json\r\n"
            "Connection: close\r\n\r\n"
            "{\"ok\":%u,\"tl\":%.1f,\"hl\":%.1f}",
            (unsigned)ok, mb_regs[3] / 10.0f, mb_regs[4] / 10.0f);
          if (n > 0) W5500_Send(sn, (const uint8_t *)http_tx_buf, (uint16_t)n);
        }
        else if (strncmp(rx, "GET /api/logs/clear", 19) == 0)
        {
          uint8_t err = W25Q64_ClearLogs();
          int n = snprintf(http_tx_buf, sizeof(http_tx_buf),
            "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nConnection: close\r\n\r\n{\"ok\":%u}",
            (unsigned)(err == 0 ? 1 : 0));
          if (n > 0) W5500_Send(sn, (const uint8_t *)http_tx_buf, (uint16_t)n);
        }
        else if (strncmp(rx, "GET /api/logs", 13) == 0)
        {
          W25Q64_Info_t fi = {0};
          AlarmLogEntry_t logs[8];
          W25Q64_GetInfo(&fi);
          uint8_t cnt = W25Q64_GetRecentLogs(logs, 8);

          int pos = snprintf(http_tx_buf, sizeof(http_tx_buf),
            "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nCache-Control: no-store\r\nConnection: close\r\n\r\n"
            "{\"ok\":%u,\"jedec\":\"%02X%02X%02X\",\"saves\":%lu,\"total\":%u,\"logs\":[",
            (unsigned)fi.ready, fi.jedec[0], fi.jedec[1], fi.jedec[2],
            (unsigned long)fi.save_count, (unsigned)fi.log_count);

          for (uint8_t i = 0; i < cnt && pos < (int)sizeof(http_tx_buf) - 120; i++)
          {
            pos += snprintf(http_tx_buf + pos, sizeof(http_tx_buf) - (size_t)pos,
              "%s{\"seq\":%lu,\"ev\":%u,\"up\":%lu,\"t\":%.1f,\"h\":%.1f,\"tl\":%.1f,\"hl\":%.1f}",
              (i > 0 ? "," : ""),
              (unsigned long)logs[i].seq, (unsigned)logs[i].event_type,
              (unsigned long)logs[i].uptime_s,
              logs[i].temp_10 / 10.0f, logs[i].humi_10 / 10.0f,
              logs[i].t_lim_10 / 10.0f, logs[i].h_lim_10 / 10.0f);
          }
          pos += snprintf(http_tx_buf + pos, sizeof(http_tx_buf) - (size_t)pos, "]}");
          if (pos > 0) W5500_Send(sn, (const uint8_t *)http_tx_buf, (uint16_t)pos);
        }
        else
        {
          // 默认返回完整的暗色工业 SPA 控制台（流式分片发送，零 RAM 拷贝）
          W5500_Send(sn, (const uint8_t *)HTTP_INDEX_HTML, (uint16_t)(sizeof(HTTP_INDEX_HTML) - 1));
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

// ==================== Socket 2: 自定义二进制以太网 OTA 升级服务器 (:6000) ====================
static uint8_t  ota_rx_buf[1200];
static uint16_t ota_rx_len = 0;
static uint8_t  ota_tx_buf[64];

static void W5500_ServeOTA(void)
{
  const uint8_t sn = 2;
  const uint8_t reg_bsb = sn * 4 + 1;
  uint8_t sr = W5500_ReadReg8(Sn_SR, reg_bsb);

  switch (sr)
  {
    case SOCK_CLOSED:
      ota_rx_len = 0;
      W5500_WriteReg8(Sn_MR, reg_bsb, Sn_MR_TCP);
      W5500_WriteReg16(Sn_PORT, reg_bsb, OTA_TCP_PORT);
      W5500_ExecCmd(sn, Sn_CR_OPEN);
      break;

    case SOCK_INIT:
      W5500_ExecCmd(sn, Sn_CR_LISTEN);
      break;

    case SOCK_ESTABLISHED:
    {
      uint16_t space = (uint16_t)(sizeof(ota_rx_buf) - ota_rx_len);
      if (space == 0) { ota_rx_len = 0; space = sizeof(ota_rx_buf); }

      uint16_t got = W5500_Recv(sn, ota_rx_buf + ota_rx_len, space);
      if (got > 0) ota_rx_len += got;

      // 从流缓冲中同步帧头 0xAA 0x55 并完整解包（自动处理 TCP 粘包/分包）
      while (ota_rx_len >= 2U)
      {
        if (ota_rx_buf[0] != OTA_SOF0 || ota_rx_buf[1] != OTA_SOF1)
        {
          memmove(ota_rx_buf, ota_rx_buf + 1, --ota_rx_len);
          continue;
        }
        if (ota_rx_len < 9U) break;

        uint16_t plen = (uint16_t)ota_rx_buf[5] | ((uint16_t)ota_rx_buf[6] << 8);
        uint16_t flen = (uint16_t)(9U + plen);
        if (flen > sizeof(ota_rx_buf)) { ota_rx_len = 0; break; }
        if (ota_rx_len < flen) break; // 等待剩余分片到达

        uint16_t tx_n = OTA_ProcessBinaryFrame(ota_rx_buf, flen, ota_tx_buf, sizeof(ota_tx_buf));
        if (tx_n > 0)
        {
          W5500_Send(sn, ota_tx_buf, tx_n);
        }

        // 消费已处理的一帧
        ota_rx_len -= flen;
        if (ota_rx_len > 0) memmove(ota_rx_buf, ota_rx_buf + flen, ota_rx_len);

        // 若刚刚完成了 OTA FINISH 校验与元数据写入，先发完 ACK 再优雅断开并复位跳转新槽！
        if (OTA_IsRebootPending())
        {
          W5500_ExecCmd(sn, Sn_CR_DISCON);
          OTA_ExecuteReboot();
        }
      }
      break;
    }

    case SOCK_CLOSE_WAIT:
      ota_rx_len = 0;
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
  W5500_ServeOTA();
}
