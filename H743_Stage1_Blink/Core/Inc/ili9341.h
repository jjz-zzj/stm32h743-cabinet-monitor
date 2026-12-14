#ifndef __ILI9341_H
#define __ILI9341_H

#include "main.h"
#include <stdint.h>

// 横屏分辨率 (320 x 240)
#define LCD_WIDTH   320
#define LCD_HEIGHT  240

// 常用 RGB565 高对比度工业配色
#define COLOR_BLACK      0x0000
#define COLOR_WHITE      0xFFFF
#define COLOR_RED        0xF800
#define COLOR_GREEN      0x07E0
#define COLOR_BLUE       0x001F
#define COLOR_CYAN       0x07FF
#define COLOR_YELLOW     0xFFE0
#define COLOR_ORANGE     0xFD20
#define COLOR_NAVY       0x000F
#define COLOR_DARKGREY   0x2104
#define COLOR_PANEL_BG   0x10A2
#define COLOR_DARKGREEN  0x03E0
#define COLOR_DARKRED    0x8000

// 控制引脚宏定义（反客 FK743M2-IIT6 专属无冲突映射）
#define LCD_CS_LOW()     HAL_GPIO_WritePin(GPIOC, GPIO_PIN_0, GPIO_PIN_RESET)
#define LCD_CS_HIGH()    HAL_GPIO_WritePin(GPIOC, GPIO_PIN_0, GPIO_PIN_SET)
#define LCD_DC_CMD()     HAL_GPIO_WritePin(GPIOC, GPIO_PIN_1, GPIO_PIN_RESET)
#define LCD_DC_DATA()    HAL_GPIO_WritePin(GPIOC, GPIO_PIN_1, GPIO_PIN_SET)
#define LCD_RST_LOW()    HAL_GPIO_WritePin(GPIOC, GPIO_PIN_2, GPIO_PIN_RESET)
#define LCD_RST_HIGH()   HAL_GPIO_WritePin(GPIOC, GPIO_PIN_2, GPIO_PIN_SET)

// 核心驱动 API
void ILI9341_Init(SPI_HandleTypeDef *hspi);
void ILI9341_FillRect(uint16_t x, uint16_t y, uint16_t w, uint16_t h, uint16_t color);
void ILI9341_FillScreen(uint16_t color);
void ILI9341_DrawChar(uint16_t x, uint16_t y, char c, uint16_t fg, uint16_t bg, uint8_t scale);
void ILI9341_DrawString(uint16_t x, uint16_t y, const char *str, uint16_t fg, uint16_t bg, uint8_t scale);
void ILI9341_DrawMixed16(uint16_t x, uint16_t y, const char *utf8_str, uint16_t fg, uint16_t bg);
void ILI9341_DrawCN24String(uint16_t x, uint16_t y, const char *utf8_str, uint16_t fg, uint16_t bg);

// 工业机柜环境监护系统专属 UI 渲染接口
void CabinetUI_DrawStaticLayout(void);
void CabinetUI_UpdateData(float temp, float humi, uint8_t alarm, float temp_hi, float humi_hi);

#endif /* __ILI9341_H */
