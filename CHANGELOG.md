# 版本演进记录 (CHANGELOG) · STM32H743 工业机柜环境监护系统

> 本项目严格实行**「模块化里程碑版本制」**：每接入并跑通一个新硬件模块或协议阶段，即打上一个独立的 Git Tag 版本快照，确保随时可回滚、可复现、可展示。

---

## [v2.0-stage2-sht30-i2c] - 2026-12-12 · SHT30 温湿度采集与 VOFA+ 曲线联调 ✅
### 新增模块与功能
- **I2C1 硬件总线配置**：在 CubeMX 启用 `I2C1`（100kHz 标准模式），按反客原理图避坑分配至 **`PB8 (SCL)` / `PB9 (SDA)`**（避开 QSPI Flash 占用的 PB6）。
- **SHT30 温湿度驱动**：编写 `SHT30_Read()` 发送 `0x2400` 单次高精度测量指令（地址 `0x44 << 1`），读取 6 字节并实现 16 位高低字节拼接与温度/湿度物理换算公式。
- **VOFA+ 实时可视化**：输出 `SHT30:%.2f,%.2f\r\n` 协议格式，同时兼容 `RawData` 文本与 `FireWater` 双通道波形引擎（实测精准读出 29.01℃ / 55.13%RH 并捕获哈气双峰曲线）。
### 文档与笔记沉淀
- 新增《江协科技 STM32 入门教程（BV1th411z7sn）》50 集全套详细学习笔记（含可跳转目录与 WPS `.docx` 版）。

---

## [v1.0-stage1-blink-uart] - 2026-12-11 · STM32H743 最小系统点灯与串口心跳 ✅
### 新增模块与功能
- **原理图解析与引脚避坑**：完成反客 `FK743M2-IIT6`（`STM32H743IIT6`, 176脚, 25MHz晶振）原理图梳理，规避 QSPI Flash 与 SDMMC1 占用引脚。
- **最小系统配置**：配置 `Trace and Debug -> Serial Wire`、时钟树 `25MHz -> 400MHz`、板载用户蓝灯 **`PH7`**（低电平点亮）。
- **串口调试链路**：配置 `USART1 (PA9/PA10)` 115200bps，解决 Keil V6 (ARMCLANG) 编译器报错并勾选 `Use MicroLIB` 完成 `fputc` 重定向，通过 CMSIS-DAP 烧录跑通心跳输出。

---

## 📋 后续规划版本里程碑
- `v3.0-stage3-buzzer-relay`：接入 5V 有源蜂鸣器 + 继电器（`PE3/PE4`）与 TIM 定时器非阻塞采样控制
- `v4.0-stage4-rs485-modbus`：接入双路 TTL 转 RS485（`PD5/PD6`）跑通工业 Modbus RTU 协议
- `v5.0-stage5-ili9341-adc`：接入 2.8 寸 ILI9341 SPI 触摸屏（`SPI1`）+ 10kΩ 电位器 16 位 ADC 采集
- `v6.0-stage6-w5500-eth`：接入 W5500 以太网模块（`SPI2`）实现局域网 TCP / Modbus-TCP 监控
- `v7.0-stage7-freertos`：移植 FreeRTOS 多任务实时调度架构 + IWDG 独立看门狗工业加固
