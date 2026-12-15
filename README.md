# Daphile Panel

一个独立的 Daphile 播放控制面板，由 ESP32-S3、ST7789 屏幕和安卓 App 组成。面板通过 USB 网卡控制 Daphile，手机通过蓝牙连接面板。

```text
安卓手机 ── BLE ── ESP32-S3 面板 ── USBC1 / USB CDC-NCM ── Daphile 主机
                        │
                        └── USBC2 / 电源、烧录和串口
```

- **面板**：显示曲名、歌手、播放进度和状态，支持五向键和红外遥控。可浏览音乐目录、播放整夹、切换播放器、设置音频设备和关闭 Daphile 主机。
- **安卓 App**：播放控制、文件浏览、音频设备设置和在线歌词。有适用的歌词时间轴时会随播放进度高亮和滚动。
- **蓝牙**：面板开机开放 60 秒，也可在菜单中手动开启。首次配对时，输入面板显示的六位码。

| 目录 | 内容 |
| --- | --- |
| [hardware/](hardware/) | 嘉立创 EDA 专业版原理图和 PCB |
| [firmware/](firmware/) | ESP-IDF 固件、烧录和操作说明 |
| [android/](android/) | 安卓 App 源码、构建和连接说明 |

在 `firmware/` 中使用 **ESP-IDF 6.0** 执行 `idf.py build`。目标板使用 ESP32-S3-WROOM-1-N16R8（16 MB Flash、8 MB PSRAM）和 240×280 的 ST7789 屏幕，固件默认横屏显示。

在 `android/` 中使用 **JDK 17+ 和 Android SDK 36.1** 执行 `./gradlew :app:assembleDebug`。App 支持 Android 8.0 及以上，在线歌词需要手机联网。音频设备设置按照 Daphile 25.05 的网页格式实现。

本项目与 Daphile 官方无关。仓库提供控制面板的硬件和软件，Daphile 系统由其官方单独分发。

原创软件和文档采用 [MIT](LICENSE)，原创原理图与 PCB 采用 [CERN-OHL-P-2.0](licenses/CERN-OHL-P-2.0.txt)。第三方材料适用各自的许可，见 [第三方说明](THIRD_PARTY.md)。
