# Daphile 面板 Android App

适用于支持 BLE 的 Android 8.0 及以上手机。连接拓扑为「手机 → 蓝牙 → ESP32-S3 面板 → USB → Daphile」。

1. 给面板上电，或从面板菜单选择「蓝牙」开启 60 秒连接窗口。
2. 在 App 点「扫描蓝牙」，允许附近设备权限，选择扫描出的 Daphile 面板。
3. 首次配对时，在手机的系统弹窗输入面板显示的 6 位配对码。
4. 「播放控制」显示当前曲目和播放器。「音频设备」可读取并编辑 Daphile 声卡设置。确认保存后，App 会等待 Daphile 回读验证。
5. 「文件浏览」进入 Daphile 的音乐目录，支持返回上一级和翻页。点选最底层且含歌曲的文件夹会播放整夹歌曲，替换当前播放器的播放队列。

6. 在「播放控制」点「歌词」，App 用手机网络向 [LRCLIB](https://lrclib.net/docs) 查询曲名和歌手。匹配到适用的时间轴时自动滚动和高亮，其他版本可显示文本。关掉歌词窗口后停止查询。

用 Android Studio 打开本目录，或使用 JDK 17+ 和 Android SDK 36.1 执行 `./gradlew :app:assembleDebug`。APK 位于 `app/build/outputs/apk/debug/app-debug.apk`。也可在启用 USB 调试并授权电脑的手机上运行 `./gradlew :app:installDebug`。

蓝牙服务使用经过口令配对的连接。应用通过一项 GATT 特征串行执行「写入命令、读取应答」，二进制字段使用小端序。播放命令沿用固件 LMS 操作，声卡保存需要匹配最近读取的目录版本及 USB 会话，由固件回读核对。
