# 面板硬件

使用嘉立创 EDA 专业版导入 [daphile.epro](daphile.epro)，查看原理图及 PCB。公开工程移除了图框中的插图，电路和 PCB 数据保持原样。

| 部件 | 说明 |
| --- | --- |
| 主控 | ESP32-S3-WROOM-1-N16R8 |
| 屏幕 | ST7789，240×280 像素，固件默认横屏 |
| USBC1 | 接 Daphile 主机，提供 USB CDC-NCM 网络连接 |
| USBC2 | 供电及 CH343P 串口，用于烧录与日志 |
| 输入 | 五向开关和 TSSP4038 红外接收器 |
| LED2 | 显示 USB 与 Daphile 连接状态 |

工程为原型设计。制作前请在 EDA 中重新运行电气与布局检查，并按实物核对屏幕排线、板框和 USB 差分线。操作和烧录见 [固件说明](../firmware/README.md)。

本项目原创硬件设计 Copyright (c) 2026 username0occupied，采用 [CERN-OHL-P-2.0](../licenses/CERN-OHL-P-2.0.txt)。工程内的第三方器件符号与封装保留其来源标识。
