#include "ili9341.h"
#include "cn_font.h"
#include "ota_service.h"
#include <stdio.h>

static SPI_HandleTypeDef *lcd_spi = NULL;

// 行缓冲用于 SPI 块发送，极大提升刷屏速度且不占大栈空间
static uint8_t spi_line_buf[LCD_WIDTH * 2];

// 精简标准 5x7 ASCII 点阵字库（覆盖 ASCII 0x20 ~ 0x7E 全部可见字符与数字）
static const uint8_t font5x7[][5] = {
  {0x00,0x00,0x00,0x00,0x00}, // ' ' 32
  {0x00,0x00,0x5F,0x00,0x00}, // '!' 33
  {0x00,0x07,0x00,0x07,0x00}, // '"' 34
  {0x14,0x7F,0x14,0x7F,0x14}, // '#' 35
  {0x24,0x2A,0x7F,0x2A,0x12}, // '$' 36
  {0x23,0x13,0x08,0x64,0x62}, // '%' 37
  {0x36,0x49,0x55,0x22,0x50}, // '&' 38
  {0x00,0x05,0x03,0x00,0x00}, // ''' 39
  {0x00,0x1C,0x22,0x41,0x00}, // '(' 40
  {0x00,0x41,0x22,0x1C,0x00}, // ')' 41
  {0x14,0x08,0x3E,0x08,0x14}, // '*' 42
  {0x08,0x08,0x3E,0x08,0x08}, // '+' 43
  {0x00,0x50,0x30,0x00,0x00}, // ',' 44
  {0x08,0x08,0x08,0x08,0x08}, // '-' 45
  {0x00,0x60,0x60,0x00,0x00}, // '.' 46
  {0x20,0x10,0x08,0x04,0x02}, // '/' 47
  {0x3E,0x51,0x49,0x45,0x3E}, // '0' 48
  {0x00,0x42,0x7F,0x40,0x00}, // '1' 49
  {0x42,0x61,0x51,0x49,0x46}, // '2' 50
  {0x21,0x41,0x45,0x4B,0x31}, // '3' 51
  {0x18,0x14,0x12,0x7F,0x10}, // '4' 52
  {0x27,0x45,0x45,0x45,0x39}, // '5' 53
  {0x3C,0x4A,0x49,0x49,0x30}, // '6' 54
  {0x01,0x71,0x09,0x05,0x03}, // '7' 55
  {0x36,0x49,0x49,0x49,0x36}, // '8' 56
  {0x06,0x49,0x49,0x29,0x1E}, // '9' 57
  {0x00,0x36,0x36,0x00,0x00}, // ':' 58
  {0x00,0x56,0x36,0x00,0x00}, // ';' 59
  {0x08,0x14,0x22,0x41,0x00}, // '<' 60
  {0x14,0x14,0x14,0x14,0x14}, // '=' 61
  {0x00,0x41,0x22,0x14,0x08}, // '>' 62
  {0x02,0x01,0x51,0x09,0x06}, // '?' 63
  {0x32,0x49,0x79,0x41,0x3E}, // '@' 64
  {0x7E,0x11,0x11,0x11,0x7E}, // 'A' 65
  {0x7F,0x49,0x49,0x49,0x36}, // 'B' 66
  {0x3E,0x41,0x41,0x41,0x22}, // 'C' 67
  {0x7F,0x41,0x41,0x22,0x1C}, // 'D' 68
  {0x7F,0x49,0x49,0x49,0x41}, // 'E' 69
  {0x7F,0x09,0x09,0x09,0x01}, // 'F' 70
  {0x3E,0x41,0x49,0x49,0x7A}, // 'G' 71
  {0x7F,0x08,0x08,0x08,0x7F}, // 'H' 72
  {0x00,0x41,0x7F,0x41,0x00}, // 'I' 73
  {0x20,0x40,0x41,0x3F,0x01}, // 'J' 74
  {0x7F,0x08,0x14,0x22,0x41}, // 'K' 75
  {0x7F,0x40,0x40,0x40,0x40}, // 'L' 76
  {0x7F,0x02,0x0C,0x02,0x7F}, // 'M' 77
  {0x7F,0x04,0x08,0x10,0x7F}, // 'N' 78
  {0x3E,0x41,0x41,0x41,0x3E}, // 'O' 79
  {0x7F,0x09,0x09,0x09,0x06}, // 'P' 80
  {0x3E,0x41,0x51,0x21,0x5E}, // 'Q' 81
  {0x7F,0x09,0x19,0x29,0x46}, // 'R' 82
  {0x46,0x49,0x49,0x49,0x31}, // 'S' 83
  {0x01,0x01,0x7F,0x01,0x01}, // 'T' 84
  {0x3F,0x40,0x40,0x40,0x3F}, // 'U' 85
  {0x1F,0x20,0x40,0x20,0x1F}, // 'V' 86
  {0x3F,0x40,0x38,0x40,0x3F}, // 'W' 87
  {0x63,0x14,0x08,0x14,0x63}, // 'X' 88
  {0x07,0x08,0x70,0x08,0x07}, // 'Y' 89
  {0x61,0x51,0x49,0x45,0x43}, // 'Z' 90
  {0x00,0x7F,0x41,0x41,0x00}, // '[' 91
  {0x02,0x04,0x08,0x10,0x20}, // '\' 92
  {0x00,0x41,0x41,0x7F,0x00}, // ']' 93
  {0x04,0x02,0x01,0x02,0x04}, // '^' 94
  {0x40,0x40,0x40,0x40,0x40}, // '_' 95
  {0x00,0x01,0x02,0x04,0x00}, // '`' 96
  {0x20,0x54,0x54,0x54,0x78}, // 'a' 97
  {0x7F,0x48,0x44,0x44,0x38}, // 'b' 98
  {0x38,0x44,0x44,0x44,0x20}, // 'c' 99
  {0x38,0x44,0x44,0x48,0x7F}, // 'd' 100
  {0x38,0x54,0x54,0x54,0x18}, // 'e' 101
  {0x08,0x7E,0x09,0x01,0x02}, // 'f' 102
  {0x0C,0x52,0x52,0x52,0x3E}, // 'g' 103
  {0x7F,0x08,0x04,0x04,0x78}, // 'h' 104
  {0x00,0x44,0x7D,0x40,0x00}, // 'i' 105
  {0x20,0x40,0x44,0x3D,0x00}, // 'j' 106
  {0x7F,0x10,0x28,0x44,0x00}, // 'k' 107
  {0x00,0x41,0x7F,0x40,0x00}, // 'l' 108
  {0x7C,0x04,0x18,0x04,0x78}, // 'm' 109
  {0x7C,0x08,0x04,0x04,0x78}, // 'n' 110
  {0x38,0x44,0x44,0x44,0x38}, // 'o' 111
  {0x7C,0x14,0x14,0x14,0x08}, // 'p' 112
  {0x08,0x14,0x14,0x18,0x7C}, // 'q' 113
  {0x7C,0x08,0x04,0x04,0x08}, // 'r' 114
  {0x48,0x54,0x54,0x54,0x20}, // 's' 115
  {0x04,0x3F,0x44,0x40,0x20}, // 't' 116
  {0x3C,0x40,0x40,0x20,0x7C}, // 'u' 117
  {0x1C,0x20,0x40,0x20,0x1C}, // 'v' 118
  {0x3C,0x40,0x30,0x40,0x3C}, // 'w' 119
  {0x44,0x28,0x10,0x28,0x44}, // 'x' 120
  {0x0C,0x50,0x50,0x50,0x3C}, // 'y' 121
  {0x44,0x64,0x54,0x4C,0x44}, // 'z' 122
  {0x00,0x08,0x36,0x41,0x00}, // '{' 123
  {0x00,0x00,0x7F,0x00,0x00}, // '|' 124
  {0x00,0x41,0x36,0x08,0x00}, // '}' 125
  {0x10,0x08,0x08,0x10,0x08}  // '~' 126
};

static void LCD_WriteCmd(uint8_t cmd)
{
  LCD_CS_LOW();
  LCD_DC_CMD();
  HAL_SPI_Transmit(lcd_spi, &cmd, 1, 100);
  LCD_CS_HIGH();
}

static void LCD_WriteData(const uint8_t *data, uint16_t len)
{
  LCD_CS_LOW();
  LCD_DC_DATA();
  HAL_SPI_Transmit(lcd_spi, (uint8_t *)data, len, 200);
  LCD_CS_HIGH();
}

static void LCD_WriteData8(uint8_t val)
{
  LCD_WriteData(&val, 1);
}

static void LCD_SetWindow(uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1)
{
  uint8_t data[4];

  LCD_WriteCmd(0x2A); // 列地址设置
  data[0] = (uint8_t)(x0 >> 8);
  data[1] = (uint8_t)(x0 & 0xFF);
  data[2] = (uint8_t)(x1 >> 8);
  data[3] = (uint8_t)(x1 & 0xFF);
  LCD_WriteData(data, 4);

  LCD_WriteCmd(0x2B); // 行地址设置
  data[0] = (uint8_t)(y0 >> 8);
  data[1] = (uint8_t)(y0 & 0xFF);
  data[2] = (uint8_t)(y1 >> 8);
  data[3] = (uint8_t)(y1 & 0xFF);
  LCD_WriteData(data, 4);

  LCD_WriteCmd(0x2C); // 开始写入显存
}

void ILI9341_Init(SPI_HandleTypeDef *hspi)
{
  lcd_spi = hspi;

  // 1. 硬件复位时序
  LCD_CS_HIGH();
  LCD_RST_HIGH();
  HAL_Delay(20);
  LCD_RST_LOW();
  HAL_Delay(50);
  LCD_RST_HIGH();
  HAL_Delay(120);

  // 2. ILI9341 标准电源与驱动寄存器初始化序列
  LCD_WriteCmd(0xCF); { uint8_t d[] = {0x00, 0xC1, 0x30}; LCD_WriteData(d, 3); }
  LCD_WriteCmd(0xED); { uint8_t d[] = {0x64, 0x03, 0x12, 0x81}; LCD_WriteData(d, 4); }
  LCD_WriteCmd(0xE8); { uint8_t d[] = {0x85, 0x00, 0x78}; LCD_WriteData(d, 3); }
  LCD_WriteCmd(0xCB); { uint8_t d[] = {0x39, 0x2C, 0x00, 0x34, 0x02}; LCD_WriteData(d, 5); }
  LCD_WriteCmd(0xF7); LCD_WriteData8(0x20);
  LCD_WriteCmd(0xEA); { uint8_t d[] = {0x00, 0x00}; LCD_WriteData(d, 2); }

  LCD_WriteCmd(0xC0); LCD_WriteData8(0x23); // Power control
  LCD_WriteCmd(0xC1); LCD_WriteData8(0x10); // Power control
  LCD_WriteCmd(0xC5); { uint8_t d[] = {0x3E, 0x28}; LCD_WriteData(d, 2); } // VCM
  LCD_WriteCmd(0xC7); LCD_WriteData8(0x86); // VCM2

  // 3. 设置横屏方向 (320 x 240, RGB 顺序 BGR)
  LCD_WriteCmd(0x36); LCD_WriteData8(0x28);

  // 4. 像素格式设为 16 位 RGB565
  LCD_WriteCmd(0x3A); LCD_WriteData8(0x55);

  LCD_WriteCmd(0xB1); { uint8_t d[] = {0x00, 0x18}; LCD_WriteData(d, 2); } // 帧率
  LCD_WriteCmd(0xB6); { uint8_t d[] = {0x08, 0x82, 0x27}; LCD_WriteData(d, 3); }
  LCD_WriteCmd(0xF2); LCD_WriteData8(0x00);
  LCD_WriteCmd(0x26); LCD_WriteData8(0x01);

  LCD_WriteCmd(0x11); // 退出休眠
  HAL_Delay(120);
  LCD_WriteCmd(0x29); // 开启显示
  HAL_Delay(20);
}

void ILI9341_FillRect(uint16_t x, uint16_t y, uint16_t w, uint16_t h, uint16_t color)
{
  if (x >= LCD_WIDTH || y >= LCD_HEIGHT || w == 0 || h == 0) return;
  if (x + w > LCD_WIDTH)  w = LCD_WIDTH - x;
  if (y + h > LCD_HEIGHT) h = LCD_HEIGHT - y;

  LCD_SetWindow(x, y, x + w - 1, y + h - 1);

  uint8_t hi = (uint8_t)(color >> 8);
  uint8_t lo = (uint8_t)(color & 0xFF);
  for (uint16_t i = 0; i < w; i++)
  {
    spi_line_buf[i * 2]     = hi;
    spi_line_buf[i * 2 + 1] = lo;
  }

  LCD_CS_LOW();
  LCD_DC_DATA();
  for (uint16_t row = 0; row < h; row++)
  {
    HAL_SPI_Transmit(lcd_spi, spi_line_buf, w * 2, 200);
  }
  LCD_CS_HIGH();
}

void ILI9341_FillScreen(uint16_t color)
{
  ILI9341_FillRect(0, 0, LCD_WIDTH, LCD_HEIGHT, color);
}

void ILI9341_DrawChar(uint16_t x, uint16_t y, char c, uint16_t fg, uint16_t bg, uint8_t scale)
{
  if (c < 32 || c > 126) c = ' ';
  const uint8_t *glyph = font5x7[c - 32];
  uint16_t char_w = 6 * scale;
  uint16_t char_h = 8 * scale;
  if (x + char_w > LCD_WIDTH || y + char_h > LCD_HEIGHT) return;

  LCD_SetWindow(x, y, x + char_w - 1, y + char_h - 1);
  uint8_t fg_hi = (uint8_t)(fg >> 8), fg_lo = (uint8_t)(fg & 0xFF);
  uint8_t bg_hi = (uint8_t)(bg >> 8), bg_lo = (uint8_t)(bg & 0xFF);

  LCD_CS_LOW();
  LCD_DC_DATA();
  for (uint8_t row = 0; row < 8; row++)
  {
    uint16_t idx = 0;
    for (uint8_t col = 0; col < 6; col++)
    {
      uint8_t bit = (col < 5 && row < 7) ? ((glyph[col] >> row) & 0x01) : 0;
      uint8_t hi = bit ? fg_hi : bg_hi;
      uint8_t lo = bit ? fg_lo : bg_lo;
      for (uint8_t sx = 0; sx < scale; sx++)
      {
        spi_line_buf[idx++] = hi;
        spi_line_buf[idx++] = lo;
      }
    }
    for (uint8_t sy = 0; sy < scale; sy++)
    {
      HAL_SPI_Transmit(lcd_spi, spi_line_buf, char_w * 2, 100);
    }
  }
  LCD_CS_HIGH();
}

void ILI9341_DrawString(uint16_t x, uint16_t y, const char *str, uint16_t fg, uint16_t bg, uint8_t scale)
{
  while (*str)
  {
    if (x + 6 * scale > LCD_WIDTH) break;
    ILI9341_DrawChar(x, y, *str++, fg, bg, scale);
    x += 6 * scale;
  }
}

// ==================== 中文点阵渲染引擎 (16x16 宋体 & 24x24 雅黑粗体) ====================
static void ILI9341_DrawBitmap(uint16_t x, uint16_t y, uint8_t size, const uint8_t *bmp, uint16_t fg, uint16_t bg)
{
  if (x + size > LCD_WIDTH || y + size > LCD_HEIGHT) return;
  LCD_SetWindow(x, y, x + size - 1, y + size - 1);

  uint8_t fg_hi = (uint8_t)(fg >> 8), fg_lo = (uint8_t)(fg & 0xFF);
  uint8_t bg_hi = (uint8_t)(bg >> 8), bg_lo = (uint8_t)(bg & 0xFF);
  uint8_t bpr = size / 8;

  LCD_CS_LOW();
  LCD_DC_DATA();
  for (uint8_t row = 0; row < size; row++)
  {
    uint16_t idx = 0;
    for (uint8_t bx = 0; bx < bpr; bx++)
    {
      uint8_t byte = bmp[row * bpr + bx];
      for (uint8_t bit = 0; bit < 8; bit++)
      {
        uint8_t on = (byte & (0x80 >> bit)) ? 1 : 0;
        spi_line_buf[idx++] = on ? fg_hi : bg_hi;
        spi_line_buf[idx++] = on ? fg_lo : bg_lo;
      }
    }
    HAL_SPI_Transmit(lcd_spi, spi_line_buf, (uint16_t)(size * 2), 100);
  }
  LCD_CS_HIGH();
}

// 16px 中英文混排（UTF-8 中文 16x16 + ASCII 12x16 同基线对齐）
void ILI9341_DrawMixed16(uint16_t x, uint16_t y, const char *s, uint16_t fg, uint16_t bg)
{
  const uint8_t *p = (const uint8_t *)s;
  while (*p)
  {
    if (*p < 0x80)
    {
      if (x + 12 > LCD_WIDTH) break;
      ILI9341_DrawChar(x, y, (char)(*p), fg, bg, 2);
      x += 12;
      p += 1;
    }
    else if ((p[0] & 0xF0) == 0xE0 && p[1] && p[2])
    {
      if (x + 16 > LCD_WIDTH) break;
      for (uint16_t i = 0; i < CN_FONT16_COUNT; i++)
      {
        if (g_cn_font16[i].utf8[0] == p[0] &&
            g_cn_font16[i].utf8[1] == p[1] &&
            g_cn_font16[i].utf8[2] == p[2])
        {
          ILI9341_DrawBitmap(x, y, 16, g_cn_font16[i].bitmap, fg, bg);
          break;
        }
      }
      x += 16;
      p += 3;
    }
    else
    {
      p += 1;
    }
  }
}

// 24x24 大号粗体中文字符串渲染（用于状态横幅）
void ILI9341_DrawCN24String(uint16_t x, uint16_t y, const char *s, uint16_t fg, uint16_t bg)
{
  const uint8_t *p = (const uint8_t *)s;
  while (*p)
  {
    if ((p[0] & 0xF0) == 0xE0 && p[1] && p[2])
    {
      if (x + 24 > LCD_WIDTH) break;
      for (uint16_t i = 0; i < CN_FONT24_COUNT; i++)
      {
        if (g_cn_font24[i].utf8[0] == p[0] &&
            g_cn_font24[i].utf8[1] == p[1] &&
            g_cn_font24[i].utf8[2] == p[2])
        {
          ILI9341_DrawBitmap(x, y, 24, g_cn_font24[i].bitmap, fg, bg);
          break;
        }
      }
      x += 24;
      p += 3;
    }
    else
    {
      p += 1;
    }
  }
}

// ==================== 工业机柜环境监护系统专属中文 UI ====================
static uint8_t last_ui_alarm = 0xFF;

void CabinetUI_DrawStaticLayout(void)
{
  last_ui_alarm = 0xFF;
  ILI9341_FillScreen(COLOR_BLACK);

  // 顶部深蓝中文标题栏
  ILI9341_FillRect(0, 0, 320, 34, COLOR_NAVY);
  ILI9341_DrawMixed16(50, 9, "H743 工业机柜环境监护系统", COLOR_WHITE, COLOR_NAVY);

  // 左侧实时温度卡片框
  ILI9341_FillRect(10, 44, 145, 92, COLOR_PANEL_BG);
  ILI9341_DrawMixed16(30, 52, "实时温度(℃)", COLOR_YELLOW, COLOR_PANEL_BG);

  // 右侧实时湿度卡片框
  ILI9341_FillRect(165, 44, 145, 92, COLOR_PANEL_BG);
  ILI9341_DrawMixed16(187, 52, "实时湿度(%)", COLOR_CYAN, COLOR_PANEL_BG);

  // 中部网络/Modbus 与当前 A/B 槽位/版本栏
  ILI9341_FillRect(10, 144, 300, 38, COLOR_DARKGREY);
  {
    char slot_bar[32];
    snprintf(slot_bar, sizeof(slot_bar), "SLOT-%c v%s  TCP:502",
             OTA_GetCurrentSlotChar(), OTA_GetCurrentVersion());
    ILI9341_DrawString(16, 148, slot_bar, COLOR_WHITE, COLOR_DARKGREY, 1);
  }
}

void CabinetUI_UpdateData(float temp, float humi, uint8_t alarm, float temp_hi, float humi_hi)
{
  char buf[48];

  // 1. 刷新温度大字（仅温度超限 Bit0=1 时亮橙色警示，局部覆写无闪烁）
  snprintf(buf, sizeof(buf), "%5.1f", temp);
  ILI9341_DrawString(24, 88, buf, (alarm & 0x01U) ? COLOR_ORANGE : COLOR_WHITE, COLOR_PANEL_BG, 3);

  // 2. 刷新湿度大字（仅湿度超限 Bit1=1 时亮橙色警示）
  snprintf(buf, sizeof(buf), "%5.1f", humi);
  ILI9341_DrawString(179, 88, buf, (alarm & 0x02U) ? COLOR_ORANGE : COLOR_CYAN, COLOR_PANEL_BG, 3);

  // 3. 刷新中文动态报警阈值（Modbus RTU/TCP 与 Web 改完瞬间同步！）
  snprintf(buf, sizeof(buf), "上限:T>%.1f℃ H>%.1f%% ", temp_hi, humi_hi);
  ILI9341_DrawMixed16(16, 161, buf, COLOR_YELLOW, COLOR_DARKGREY);

  // 4. 底部 24x24 粗体中文状态横幅（精准区分 温度超限 / 湿度超限 / 温湿度超限 / 正常）
  if (alarm != last_ui_alarm)
  {
    last_ui_alarm = alarm;
    if (alarm == 0x01U)
    {
      ILI9341_FillRect(10, 188, 300, 44, COLOR_RED);
      ILI9341_DrawCN24String(64, 198, "告警：温度超限！", COLOR_WHITE, COLOR_RED);
    }
    else if (alarm == 0x02U)
    {
      ILI9341_FillRect(10, 188, 300, 44, COLOR_RED);
      ILI9341_DrawCN24String(64, 198, "告警：湿度超限！", COLOR_WHITE, COLOR_RED);
    }
    else if (alarm >= 0x03U)
    {
      ILI9341_FillRect(10, 188, 300, 44, COLOR_RED);
      ILI9341_DrawCN24String(52, 198, "告警：温湿度超限！", COLOR_WHITE, COLOR_RED);
    }
    else
    {
      ILI9341_FillRect(10, 188, 300, 44, COLOR_DARKGREEN);
      ILI9341_DrawCN24String(52, 198, "系统状态：运行正常", COLOR_WHITE, COLOR_DARKGREEN);
    }
  }
}
