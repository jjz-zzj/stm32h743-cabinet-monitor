# STM32H743 工业机柜环境监护系统

> **作者**：姜俊哲（中南大学测控技术与仪器 · 2027 届）  
> **硬件核心**：反客科技 `FK743M2-IIT6`（`STM32H743IIT6`, 480MHz Cortex-M7, 25MHz 晶振）  
> **开发原则**：零基础渐进式手敲实操 · 原理图引脚全避坑 · 全链路实测验证  
> **配套学习手帐**：[嵌入式进阶通关手帐在线看板](https://jjz-zzj.github.io/embedded-study-journal/)

---

## 📌 项目架构与开发进度

| 阶段 | 目标与接入外设 | 核心技术栈 | 状态 |
| :--- | :--- | :--- | :--- |
| **Stage 1** | 最小系统点灯 + 串口打印心跳 | CubeMX 时钟树(400MHz)、`PH7` 推挽、`USART1` + `fputc` + MicroLIB | ✅ **已完成** |
| **Stage 2** | 温湿度传感器实时采集与波形显示 | 硬件 `I2C1` (`PB8/PB9`)、`SHT30` 驱动、VOFA+ `FireWater` 双曲线 | ✅ **已完成** |
| **Stage 3** | 声光报警 + 继电器保护与非阻塞调度 | GPIO (`PE3` 高电平蜂鸣 / `PE4` 继电器预留) + `HAL_GetTick` 非阻塞 + 滞回防抖 | ✅ **已完成** *(蜂鸣器实测通过)* |
| **Stage 4** | 工业 RS485 总线通信 | `USART2` (`PD5/PD6`) + CH340G/RS485 + Modbus RTU (`03H`/`06H` + CRC-16) | ✅ **已完成** *(双向测控通过)* |
| **Stage 5** | 本地彩屏 UI 交互 *(ADC 待电位器补接)* | `SPI1` 12.5MHz (`ILI9341` 320×240 工业仪表盘) + 模块化字库驱动 | ✅ **已完成** *(实屏点亮通过)* |
| **Stage 6** | 以太网远程上报监控 | `SPI2` (`W5500`) + TCP / Modbus-TCP | ⏳ 下一关 |
| **Stage 7** | RTOS 多任务实时解耦调度 | FreeRTOS 多任务 + 消息队列 + 互斥量 + 独立看门狗 IWDG | 📋 规划中 |

---

## 🔌 反客 `FK743M2-IIT6` 专属无冲突硬件接线表

*(已对照原厂原理图避开板载 `QSPI Flash W25Q64` 与 `SDMMC1 TF卡` 占用引脚)*

| 外设模块 | 接口类型 | 核心板引脚分配 | 特别注意事项 |
| :--- | :--- | :--- | :--- |
| **板载蓝灯 (LED3)** | GPIO 输出 | `PH7` | 低电平 (`GPIO_PIN_RESET`) 点亮 |
| **调试接口 (SWD)** | SWD | `PA13 (DIO)` / `PA14 (CLK)` / `GND` | Type-C 5V 供电时，DAP 不接 3.3V |
| **调试串口 (USART1)** | UART | `PA9 (TX)` / `PA10 (RX)` | 115200bps，需与调试器 TX/RX 交叉接 |
| **SHT30 温湿度** | **I2C1** | `PB8 (SCL)` / `PB9 (SDA)` | 接 **3.3V**；避开 Flash 占用的 PB6 |
| **蜂鸣器 + 继电器** | GPIO | `PE3 (蜂鸣器)` / `PE4 (继电器)` | 避开占用的 PD12/PD13 |
| **TTL 转 RS485** | **USART2** | `PD5 (TX)` / `PD6 (RX)` | 自动流控版，A 接 A、B 接 B |
| **2.8 寸 ILI9341 屏** | **SPI1** + GPIO | `PA5/PA6/PA7` + `PC0(CS)/PC1(DC)/PC2(RST)` | `VCC->5V`（U2已焊/J1断开），`LED->3V3`（Q1已焊） |
| **W5500 以太网** | **SPI2** + GPIO | `PB13/PB14/PB15/PB12(CS)` + `PD3(RST)/PD4(INT)` | 全空闲排针，无任何总线复用冲突 |

---

## 📚 仓库文件索引

- [H743_Stage1_Blink/](./H743_Stage1_Blink) — 当前 STM32H743 CubeMX + Keil MDK V5 工程源码（支持 ARMCLANG V6 直接编译）
- [README_零基础实战手册.md](./README_零基础实战手册.md) — 分阶段接线指南与开发防呆铁律
- [江协科技STM32入门教程_全套核心知识笔记.md](./江协科技STM32入门教程_全套核心知识笔记.md) — 50 集教程完整底层原理与 HAL 库对照笔记（含可跳转目录与 WPS 版 `.docx`）
- [开启GitHub实时自动同步.bat](./开启GitHub实时自动同步.bat) — 一键开启本地源码修改实时监听并自动推送到本仓库

- [CHANGELOG.md](./CHANGELOG.md) — 各阶段模块版本演进记录（每模块对应独立 Git Tag 快照）

> ⚡ **实时同步验证**：已启用 GitHub 实时文件监听守护，保存源码后自动提交并推送。
