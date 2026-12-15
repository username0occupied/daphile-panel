# Daphile USB 播放面板

目标硬件为 [嘉立创 EDA 工程](../hardware/daphile.epro)中的 ESP32-S3-WROOM-1-N16R8。USBC1 接 Daphile，使用 USB CDC-NCM。USBC2 通过 CH343P 接电脑，用于供电、烧录和 UART 日志。

## 操作

播放页显示播放器、曲名、歌手、专辑、进度、音量和播放状态。短按五向开关中键播放或暂停，左右切歌，上下每次调整 5 格音量。长按中键打开菜单，菜单内用上下选择、中键切换或确认。再次长按中键返回播放页，离开菜单时保存背光亮度。背光行可用左右调节。

从菜单进入「文件浏览」即可访问 Daphile 已配置的音乐目录。上下移动和翻页，中键或右键打开目录。打开没有子目录且包含歌曲的目录时，自动播放整个目录。左键或 `#` 返回上级，长按中键或按 `*` 返回播放页。播放目录会替换当前播放器的播放队列。 [LMS 音乐目录接口](https://lyrion.org/reference/cli/database/#musicfolder)

从菜单选择「关闭主机」，在确认页面按中键向当前连接的 Daphile 主机发送关机请求，按左键取消。请求发出后等待主机关闭；若提示无法确认，请检查主机状态。面板由独立电源供电时会保持运行。菜单中的「播放器电源」控制播放器待机。

设置页可以切换在线播放器、静音、随机方式、循环方式、播放器待机和背光。固定音量的播放器会显示「固定音量」。支持在 LMS 返回的前 8 个播放器中选择在线播放器。

「音频设备」列出 Daphile 识别的声卡。选择设备后可调整输出接口、音量模式、初始音量、PCM 处理、采样率上限、DSD 输出和 HDCD。上下选项，中键进入编辑，方向键调整，中键确定。选择「保存设置」并再次确认后，Daphile 会短暂重启对应的播放器。面板会重新读取该声卡配置来确认保存结果。此功能按 Daphile 25.05 的网页设置格式实现。 [Daphile 音频设备说明](https://www.daphile.com/firmware/stable/DaphileInstallation.pdf#page=7)

「蓝牙」用于连接安卓 App。面板每次开机开放蓝牙 60 秒，没有手机连接时自动关闭。手机开始配对后，可在 60 秒内输入配对码。配对成功后保持连接，断开后关闭。通过菜单「蓝牙」可重新开放 60 秒，也可手动关闭。首次配对或手机忘记设备后，在手机的系统配对提示里输入面板显示的 6 位配对码。已配对的手机重新连接时无需输入。

App 提供播放、暂停、切歌、音量、静音、随机、循环、切换播放器和播放器待机，以及音频设备设置。手机通过面板连接 Daphile，面板的 USBC1 仍需接到 Daphile。参见 [安卓应用说明](../android/README.md)。

| 红外按键 | 功能 |
| --- | --- |
| 上、下、左、右、OK | 与五向开关短按相同 |
| `*` / `#` | 打开菜单或返回播放页 / 返回上级 |
| `1` / `2` | 播放或暂停 / 静音切换 |
| `4` / `5` / `6` | 随机 / 循环 / 切换播放器 |

红外按键按 HSY 遥控器的键值表及实测结果设置。右键识别 `0x51` 和 `0x5A`，OK 键识别 `0x13` 和 `0x1C`。GPIO5 接 TSSP4038，接收 TC9012 和 NEC 格式，UART 会记录收到的地址和命令码。板载 LED2 由 GPIO4 控制。

| 条件 | LED2 |
| --- | --- |
| USBC1 无 VBUS，板子由 USBC2 供电 | 快闪，125 ms 亮、125 ms 灭 |
| USBC1 有 VBUS，正在等待 LMS | 慢闪，500 ms 亮、500 ms 灭 |
| 当前 USB 会话收到 LMS CLI 的 `version ?` 有效返回 | 常亮 |

超时后恢复慢闪。拔掉 USBC1 后，若 USBC2 继续供电，LED2 恢复快闪。

LED2 常亮时，若当前播放器短暂没有返回状态，面板会保留已有曲目信息并显示「正在刷新状态」。状态持续缺失才会显示「等待播放器」。刷新期间可切换到其他在线播放器。

控制器的 USB 地址为 `192.168.77.1/24`，通过 DHCP 给 Daphile 的 USB 网卡分配 `192.168.77.2` 至 `192.168.77.8`，且不提供网关或 DNS。固件对 DHCP 客户端的地址发起 TCP 9090 查询。若使用静态配置，请将 Daphile 的 USB 网卡设为 `192.168.77.2/24`，并保持现有网络的默认路由。当前固件通过无需认证的 LMS CLI 会话访问播放器。 [LMS CLI 文档](https://lyrion.org/reference/cli/using-the-cli/)

USB 网卡枚举后，固件会通知 Daphile 链路已就绪。没有收到 DHCP 租约或 LMS 应答时，固件先重发一次断开和恢复通知，必要时让 USB 网卡重新枚举，最多重试两次。串口可用 `USB device configured`、`DHCP request received`、`USB host address` 和 `LMS online` 确认进度。

## 编译与屏幕参数

使用 ESP-IDF 6.0。固件使用 `partitions.csv` 中的 3 MiB 应用分区，升级时需一起烧录分区表。NVS 地址沿用旧版。若使用旧版 `sdkconfig`，在 `idf.py menuconfig` 的 `Partition Table` 中选择 `Custom partition table CSV`，文件名用 `partitions.csv`。运行前先退出其他串口监视器。

```sh
idf.py build
idf.py -p /dev/ttyUSB0 -b 115200 flash monitor
```

将示例中的 `/dev/ttyUSB0` 换成实际串口设备，例如 macOS 的 `/dev/cu.wchusbserial*` 或 Windows 的 `COM3`。串口速率为 115200。保留 USBC2 供电，先观察 USBC1 未插线时的快闪，再将 USBC1 用数据线接到 Daphile 的 USB 主机端口。串口收到 `USB device configured` 与 `USB host address` 后即可判断 NCM 枚举和 DHCP 进展。常亮对应 `LMS online: LED2 solid`。

ST7789 以 280×240 横屏显示，列偏移 20，默认启用 180° 翻转、RGB 和反色。五向开关方向随屏幕旋转，红外方向键沿用遥控器上的箭头。另一种安装方向可在 `idf.py menuconfig` 的 `Daphile panel` 中关闭 180° 翻转后重烧。GPIO21 上的背光 PWM 默认 60%。 [乐鑫 ST7789 显示驱动文档](https://docs.espressif.com/projects/esp-idf/en/stable/esp32s3/api-reference/peripherals/lcd.html)

中文位图字库来自 [Noto Sans SC](https://github.com/google/fonts/tree/main/ofl/notosanssc)，许可见 `main/fonts/OFL.txt`。位图已随项目提供，可用 `tools/make_font.py` 重建。
