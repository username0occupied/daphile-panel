package com.panel.daphile;

import android.Manifest;
import android.annotation.SuppressLint;
import android.app.Activity;
import android.bluetooth.BluetoothAdapter;
import android.bluetooth.BluetoothDevice;
import android.bluetooth.BluetoothManager;
import android.bluetooth.le.ScanCallback;
import android.bluetooth.le.ScanFilter;
import android.bluetooth.le.ScanResult;
import android.bluetooth.le.ScanSettings;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.os.Build;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.os.ParcelUuid;
import android.os.SystemClock;
import android.view.View;
import android.view.WindowInsets;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.SeekBar;
import android.widget.TextView;
import android.widget.Toast;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Locale;
import java.util.function.Consumer;

@SuppressLint({"MissingPermission", "SetTextI18n"})
public final class MainActivity extends Activity {
    private static final int BG = 0xff10181d;
    private static final int CARD = 0xff1c282e;
    private static final int MINT = 0xff82ddc0;
    private static final int TEXT = 0xfff3f7f5;
    private static final int DIM = 0xffaec1c0;
    private static final int STATUS = 1, PLAY = 2, AUDIO_READ = 3, AUDIO_STATE = 4;
    private static final int CARD_INFO = 5, OUTPUT_INFO = 6, SAVE = 7, TRACK_TEXT = 8;

    private final Handler main = new Handler(Looper.getMainLooper());
    private final LinkedHashMap<String, BluetoothDevice> devices = new LinkedHashMap<>();
    private final List<AudioCard> cards = new ArrayList<>();
    private BluetoothAdapter bluetooth;
    private BleLink link;
    private LinearLayout root, content, found;
    private TextView connection, track, artist, player, time;
    private Button scanButton, disconnectButton, playbackTab, filesTab, audioTab, playButton;
    private enum Page { PLAYBACK, FILES, AUDIO }
    private Page page = Page.PLAYBACK;
    private FileBrowser files;
    private LyricsDialog lyrics;
    private Button lyricsButton;
    private OnlineLyrics.Song currentSong;
    private int playbackElapsed, playbackDuration;
    private boolean playbackMoving;
    private SeekBar progress;
    private final List<Button> controls = new ArrayList<>();
    private final List<Button> volumeButtons = new ArrayList<>();
    private boolean scanning, connected, audioBusy, foreground;
    private int revision;
    private int generation;
    private long audioDeadline;
    private final String[] metadata = {"", "", ""};

    @Override public void onCreate(Bundle state) {
        super.onCreate(state);
        BluetoothManager manager = getSystemService(BluetoothManager.class);
        bluetooth = manager == null ? null : manager.getAdapter();
        link = new BleLink(this, this::onLinkReady, this::onDisconnected);
        files = new FileBrowser(this, link);
        lyrics = new LyricsDialog(this);
        buildUi();
    }

    @Override protected void onStart() {
        super.onStart();
        foreground = true;
        if (connected && page == Page.PLAYBACK) schedulePlayback();
    }

    @Override protected void onStop() {
        foreground = false;
        stopScan();
        lyrics.dismiss();
        main.removeCallbacks(playbackPoll);
        super.onStop();
    }

    @Override protected void onDestroy() {
        updateBackHandler(false);
        stopScan();
        main.removeCallbacksAndMessages(null);
        files.leave();
        lyrics.close();
        link.dispose();
        super.onDestroy();
    }

    int dp(float n) {
        return Math.round(n * getResources().getDisplayMetrics().density);
    }

    private LinearLayout column() {
        LinearLayout view = new LinearLayout(this);
        view.setOrientation(LinearLayout.VERTICAL);
        return view;
    }

    LinearLayout row() {
        return new LinearLayout(this);
    }

    private GradientDrawable background(int color) {
        GradientDrawable shape = new GradientDrawable();
        shape.setColor(color);
        shape.setCornerRadius(dp(14));
        return shape;
    }

    TextView label(String text, int size, int color) {
        TextView view = new TextView(this);
        view.setText(text);
        view.setTextSize(size);
        view.setTextColor(color);
        return view;
    }

    Button button(String title, Runnable action) {
        Button view = new Button(this);
        view.setAllCaps(false);
        view.setText(title);
        view.setOnClickListener(v -> action.run());
        return view;
    }

    void addHalf(LinearLayout row, View view) {
        row.addView(view, new LinearLayout.LayoutParams(0, -2, 1));
    }

    LinearLayout section() {
        LinearLayout card = column();
        card.setBackground(background(CARD));
        card.setPadding(dp(16), dp(12), dp(16), dp(12));
        LinearLayout.LayoutParams params = new LinearLayout.LayoutParams(-1, -2);
        params.topMargin = dp(12);
        content.addView(card, params);
        return card;
    }

    private void buildUi() {
        ScrollView scroll = new ScrollView(this);
        scroll.setFillViewport(true);
        scroll.setBackgroundColor(BG);
        root = column();
        scroll.addView(root);
        root.setPadding(dp(20), dp(18), dp(20), dp(24));
        root.setOnApplyWindowInsetsListener((v, insets) -> {
            if (Build.VERSION.SDK_INT >= 30) {
                android.graphics.Insets bars = insets.getInsets(WindowInsets.Type.systemBars() | WindowInsets.Type.displayCutout());
                root.setPadding(bars.left + dp(20), bars.top + dp(18), bars.right + dp(20), bars.bottom + dp(24));
            }
            return insets;
        });
        setContentView(scroll);
        TextView heading = label("Daphile 面板", 27, TEXT);
        heading.setTypeface(Typeface.DEFAULT, Typeface.BOLD);
        root.addView(heading);
        connection = label("从面板菜单开启蓝牙，然后扫描设备", 14, DIM);
        connection.setPadding(0, dp(5), 0, dp(8));
        root.addView(connection);

        LinearLayout actions = row();
        scanButton = button("扫描蓝牙", this::scan);
        disconnectButton = button("断开", () -> {
            link.close();
            onDisconnected("已断开，可在面板菜单重新开启蓝牙");
        });
        disconnectButton.setVisibility(View.GONE);
        addHalf(actions, scanButton);
        addHalf(actions, disconnectButton);
        root.addView(actions);
        found = column();
        root.addView(found);

        LinearLayout tabs = row();
        playbackTab = button("播放控制", () -> selectPage(Page.PLAYBACK));
        audioTab = button("音频设备", () -> selectPage(Page.AUDIO));
        filesTab = button("文件浏览", () -> selectPage(Page.FILES));
        addHalf(tabs, playbackTab);
        addHalf(tabs, filesTab);
        addHalf(tabs, audioTab);
        root.addView(tabs);
        content = column();
        root.addView(content);
        renderPage();
    }

    private void selectPage(Page next) {
        if (next == page) return;
        if (audioBusy) {
            message("请等待当前音频设置操作完成");
            return;
        }
        if (page == Page.FILES) files.leave();
        if (page == Page.PLAYBACK) lyrics.dismiss();
        page = next;
        updateBackHandler(page != Page.PLAYBACK);
        generation++;
        renderPage();
        if (page == Page.AUDIO && connected) loadAudio();
        else if (page == Page.PLAYBACK && connected) schedulePlayback();
    }

    private void navigateBack() {
        if (page == Page.FILES && files.back()) return;
        selectPage(Page.PLAYBACK);
    }

    @android.annotation.TargetApi(33)
    private static final class BackHandler {
        private final android.window.OnBackInvokedCallback callback;

        BackHandler(Runnable action) {
            callback = action::run;
        }

        void update(Activity activity, boolean register) {
            var dispatcher = activity.getOnBackInvokedDispatcher();
            if (register) dispatcher.registerOnBackInvokedCallback(
                android.window.OnBackInvokedDispatcher.PRIORITY_DEFAULT, callback);
            else dispatcher.unregisterOnBackInvokedCallback(callback);
        }
    }

    private BackHandler backHandler;

    private void updateBackHandler(boolean register) {
        if (Build.VERSION.SDK_INT < 33) return;
        if (backHandler == null) backHandler = new BackHandler(this::navigateBack);
        backHandler.update(this, register);
    }

    @SuppressLint("GestureBackNavigation")
    @Override public void onBackPressed() {
        if (Build.VERSION.SDK_INT < 33 && page != Page.PLAYBACK) navigateBack();
        else super.onBackPressed();
    }

    private void renderPage() {
        playbackTab.setTextColor(page == Page.PLAYBACK ? MINT : DIM);
        filesTab.setTextColor(page == Page.FILES ? MINT : DIM);
        audioTab.setTextColor(page == Page.AUDIO ? MINT : DIM);
        content.removeAllViews();
        switch (page) {
        case AUDIO:
            renderAudioList(connected ? null : "连接面板后可读取声卡设置");
            break;
        case FILES:
            files.open(section(), connected);
            break;
        default:
            renderPlayback();
        }
    }

    private void renderPlayback() {
        currentSong = null;
        controls.clear();
        volumeButtons.clear();
        LinearLayout card = section();
        player = label("播放器", 14, MINT);
        track = label(connected ? "正在读取播放状态…" : "等待连接", 24, TEXT);
        track.setTypeface(Typeface.DEFAULT, Typeface.BOLD);
        track.setPadding(0, dp(8), 0, 0);
        artist = label("", 15, DIM);
        time = label("", 13, DIM);
        progress = new SeekBar(this);
        progress.setEnabled(false);
        progress.setMax(1);
        card.addView(player);
        card.addView(track);
        card.addView(artist);
        card.addView(progress);
        card.addView(time);

        LinearLayout transport = row();
        addHalf(transport, control("上一曲", 1));
        playButton = control("播放", 0);
        addHalf(transport, playButton);
        addHalf(transport, control("下一曲", 2));
        card.addView(transport);
        LinearLayout volume = row();
        addHalf(volume, volumeControl("音量 −", 4));
        addHalf(volume, volumeControl("静音", 5));
        addHalf(volume, volumeControl("音量 +", 3));
        card.addView(volume);

        LinearLayout modes = row();
        addHalf(modes, control("随机", 6));
        addHalf(modes, control("循环", 7));
        card.addView(modes);
        LinearLayout players = row();
        addHalf(players, control("切换播放器", 9));
        addHalf(players, control("播放器电源", 8));
        card.addView(players);
        lyricsButton = button("歌词", () -> lyrics.show(currentSong, playbackElapsed, playbackMoving));
        lyricsButton.setEnabled(false);
        card.addView(lyricsButton);
        setControls(false, false);
    }

    private Button control(String title, int action) {
        Button view = button(title, () -> {
            if (!link.request(bytes(PLAY, action), data -> {
                if (data[0] != 0) message(error(data[0]));
                schedulePlayback();
            })) message("正在与面板通信，请稍候");
        });
        controls.add(view);
        return view;
    }

    private Button volumeControl(String title, int action) {
        Button view = control(title, action);
        volumeButtons.add(view);
        return view;
    }

    private void setControls(boolean ready, boolean volume) {
        for (Button view : controls) view.setEnabled(ready);
        for (Button view : volumeButtons) view.setEnabled(ready && volume);
    }

    private String[] permissions() {
        return Build.VERSION.SDK_INT >= 31
            ? new String[] {Manifest.permission.BLUETOOTH_SCAN, Manifest.permission.BLUETOOTH_CONNECT}
            : new String[] {Manifest.permission.ACCESS_FINE_LOCATION};
    }

    private void scan() {
        if (scanning) {
            stopScan();
            connection.setText(devices.isEmpty() ? "未找到面板，请在面板菜单开启蓝牙" : "选择面板进行连接");
            return;
        }
        for (String permission : permissions()) {
            if (checkSelfPermission(permission) != PackageManager.PERMISSION_GRANTED) {
                requestPermissions(permissions(), 1);
                return;
            }
        }
        if (bluetooth == null) {
            connection.setText("此手机无法使用蓝牙");
            return;
        }
        if (!bluetooth.isEnabled()) {
            startActivityForResult(new Intent(BluetoothAdapter.ACTION_REQUEST_ENABLE), 2);
            return;
        }
        if (bluetooth.getBluetoothLeScanner() == null) {
            connection.setText("蓝牙正在启动，请稍后重试");
            return;
        }
        devices.clear();
        found.removeAllViews();
        scanning = true;
        connection.setText("正在查找 Daphile 面板…");
        scanButton.setText("停止扫描");
        ScanFilter filter = new ScanFilter.Builder().setServiceUuid(new ParcelUuid(BleLink.SERVICE)).build();
        ScanSettings settings = new ScanSettings.Builder().setScanMode(ScanSettings.SCAN_MODE_LOW_LATENCY).build();
        try {
            bluetooth.getBluetoothLeScanner().startScan(java.util.Collections.singletonList(filter), settings, scanner);
            main.postDelayed(scanTimeout, 12000);
        } catch (IllegalStateException | SecurityException e) {
            stopScan();
            connection.setText("无法扫描蓝牙，请检查手机的蓝牙权限");
        }
    }

    private final Runnable scanTimeout = () -> {
        stopScan();
        connection.setText(devices.isEmpty() ? "未找到面板，请在面板菜单开启蓝牙" : "选择面板进行连接");
    };

    private void stopScan() {
        main.removeCallbacks(scanTimeout);
        if (!scanning) return;
        scanning = false;
        try {
            if (bluetooth.getBluetoothLeScanner() != null) bluetooth.getBluetoothLeScanner().stopScan(scanner);
        } catch (IllegalStateException | SecurityException ignored) {
            // Bluetooth may have been turned off during discovery.
        }
        if (scanButton != null) scanButton.setText("扫描蓝牙");
    }

    private final ScanCallback scanner = new ScanCallback() {
        @Override public void onScanResult(int type, ScanResult result) {
            main.post(() -> {
                if (!scanning) return;
                BluetoothDevice device = result.getDevice();
                String address = device.getAddress();
                if (devices.putIfAbsent(address, device) != null) return;
                String suffix = address.substring(Math.max(0, address.length() - 5));
                found.addView(button("连接 Daphile · " + suffix, () -> connect(device)));
            });
        }

        @Override public void onScanFailed(int code) {
            main.post(() -> {
                stopScan();
                connection.setText("蓝牙扫描失败，请稍后重试");
            });
        }
    };

    @Override public void onRequestPermissionsResult(int request, String[] names, int[] grants) {
        super.onRequestPermissionsResult(request, names, grants);
        if (request != 1) return;
        for (String permission : permissions()) {
            if (checkSelfPermission(permission) != PackageManager.PERMISSION_GRANTED) {
                connection.setText("需要蓝牙扫描权限才能找到面板");
                return;
            }
        }
        scan();
    }

    @Override protected void onActivityResult(int request, int result, Intent data) {
        super.onActivityResult(request, result, data);
        if (request == 2 && result == RESULT_OK) scan();
    }

    private void connect(BluetoothDevice device) {
        stopScan();
        found.removeAllViews();
        scanButton.setVisibility(View.GONE);
        disconnectButton.setVisibility(View.VISIBLE);
        connection.setText("正在连接，首次配对请查看面板上的代码");
        link.connect(device);
    }

    private void onLinkReady() {
        request(bytes(STATUS), reply -> {
            connected = true;
            connection.setText("蓝牙已连接");
            renderPage();
            if (page == Page.AUDIO) loadAudio();
            else if (page == Page.PLAYBACK) {
                applyStatus(reply);
                schedulePlayback();
            }
        });
    }

    private void onDisconnected(String reason) {
        lyrics.dismiss();
        generation++;
        connected = false;
        audioBusy = false;
        cards.clear();
        scanButton.setVisibility(View.VISIBLE);
        disconnectButton.setVisibility(View.GONE);
        connection.setText(reason);
        renderPage();
    }

    private void schedulePlayback() {
        if (!foreground || page != Page.PLAYBACK || !connected) return;
        main.removeCallbacks(playbackPoll);
        main.postDelayed(playbackPoll, 1200);
    }

    private final Runnable playbackPoll = this::refreshPlayback;

    private void refreshPlayback() {
        if (!connected || page != Page.PLAYBACK || !foreground) return;
        if (link.busy()) {
            schedulePlayback();
            return;
        }
        int token = generation;
        request(bytes(STATUS), input -> {
            if (token != generation) return;
            if (applyStatus(input)) readTrackText(0, token);
            else schedulePlayback();
        });
    }

    private boolean applyStatus(ByteBuffer data) {
        if (page == Page.PLAYBACK) {
            boolean online = u8(data) != 0;
            boolean ready = u8(data) != 0;
            if (!ready) {
                currentSong = null;
                lyricsButton.setEnabled(false);
                lyrics.dismiss();
                track.setText(online ? "等待播放器" : "等待 Daphile 连接");
                artist.setText("");
                player.setText("播放器");
                time.setText("");
                progress.setProgress(0);
                setControls(false, false);
                return false;
            }

            int mode = u8(data), volume = u8(data), flags = u8(data);
            int shuffle = u8(data), repeat = u8(data), index = u8(data), count = u8(data);
            int elapsed = data.getInt(), duration = data.getInt();
            playbackElapsed = elapsed;
            playbackDuration = duration;
            playbackMoving = mode == 1 && (flags & 8) == 0;
            String name = string(data);
            player.setText(name + "  ·  " + index + "/" + count);
            progress.setMax(Math.max(1, duration));
            progress.setProgress(Math.max(0, elapsed));
            time.setText(formatTime(elapsed) + " / " + formatTime(duration) +
                ((flags & 2) != 0 ? "   固定音量" : "   音量 " + (volume == 255 ? "—" : volume + "%")));
            playButton.setText(mode == 1 ? "暂停" : "播放");
            volumeButtons.get(1).setText((flags & 1) != 0 ? "取消静音" : "静音");
            controls.get(6).setText("随机 · " + choice(shuffle, "关", "歌曲", "专辑"));
            controls.get(7).setText("循环 · " + choice(repeat, "关", "单曲", "列表"));
            controls.get(9).setText((flags & 4) != 0 ? "播放器待机" : "开启播放器");
            setControls((flags & 8) == 0, (flags & 2) == 0);
            return true;
        }
        return false;
    }

    private static String choice(int index, String... values) {
        return values[index >= 0 && index < values.length ? index : 0];
    }

    private void readTrackText(int part, int token) {
        request(bytes(TRACK_TEXT, part), data -> {
            if (token != generation || page != Page.PLAYBACK) return;
            metadata[part] = string(data);
            if (part < 2) readTrackText(part + 1, token);
            else {
                track.setText(metadata[0].isEmpty() ? "暂无歌曲" : metadata[0]);
                String sep = !metadata[1].isEmpty() && !metadata[2].isEmpty() ? "  ·  " : "";
                artist.setText(metadata[1] + sep + metadata[2]);
                currentSong = metadata[0].trim().isEmpty() ? null :
                    new OnlineLyrics.Song(metadata[0].trim(), metadata[1].trim(), metadata[2].trim(), playbackDuration);
                lyricsButton.setEnabled(currentSong != null);
                if (currentSong == null) lyrics.dismiss();
                else lyrics.update(currentSong, playbackElapsed, playbackMoving);
                schedulePlayback();
            }
        });
    }

    private static String formatTime(int seconds) {
        int value = Math.max(0, seconds);
        return String.format(Locale.ROOT, "%d:%02d", value / 60, value % 60);
    }

    private void renderAudioList(String status) {
        content.removeAllViews();
        LinearLayout card = section();
        Button reload = button("读取音频设备", this::loadAudio);
        reload.setEnabled(connected && !audioBusy);
        card.addView(reload);
        if (status != null) card.addView(label(status, 15, DIM));
        if (!audioBusy) {
            for (AudioCard device : cards) {
                card.addView(button(device.label() + (device.editable ? "" : " · 只读"), () -> openCard(device)));
            }
        }
    }

    private void loadAudio() {
        if (!connected || audioBusy) return;
        if (link.busy()) {
            int token = generation;
            main.postDelayed(() -> {
                if (token == generation && page == Page.AUDIO) loadAudio();
            }, 150);
            return;
        }
        cards.clear();
        audioBusy = true;
        renderAudioList("正在读取 Daphile 音频设备…");
        audioDeadline = SystemClock.elapsedRealtime() + 28000;
        request(bytes(AUDIO_READ), data -> pollAudio(false));
    }

    private void pollAudio(boolean saving) {
        int token = generation;
        main.postDelayed(() -> {
            if (token != generation || !audioBusy) return;
            request(bytes(AUDIO_STATE), data -> {
                int state = u8(data);
                int count = u8(data);
                revision = data.getInt();
                int saved = data.getShort();
                if (state == 1 || state == 3) {
                    if (SystemClock.elapsedRealtime() < audioDeadline) pollAudio(saving);
                    else audioError(saving ? "保存结果未能确认，请重新读取" : "读取超时，请重试");
                } else if (state == 2 && (!saving || saved >= 0)) {
                    String result = saving ? "已保存并核对设置" : count == 0 ? "没有可用的音频设备" : null;
                    readCard(0, count, result);
                } else {
                    audioError(choice(state, "请先读取音频设备", "正在读取", "保存结果未能确认",
                        "正在保存", "无法读取 Daphile 音频设备", "设备设置已变化，请重新读取",
                        "保存结果未能确认，请重新读取"));
                }
            });
        }, 500);
    }

    private void readCard(int index, int count, String status) {
        if (index == count) {
            audioBusy = false;
            renderAudioList(status);
            return;
        }
        request(bytes(CARD_INFO, index), data -> {
            AudioCard card = new AudioCard();
            card.index = index;
            card.revision = revision;
            card.number = u8(data);
            card.editable = u8(data) != 0;
            card.outputCount = u8(data);
            card.output = data.getShort();
            card.volume = u8(data);
            card.level = u8(data);
            card.processing = u8(data);
            card.rate = data.getInt();
            card.dsd = u8(data);
            card.hdcd = u8(data) != 0;
            card.name = string(data);
            cards.add(card);
            readCard(index + 1, count, status);
        });
    }

    private void openCard(AudioCard card) {
        if (audioBusy || !connected) return;
        if (!card.editable) {
            message("Daphile 报告此声卡只读");
            return;
        }
        audioBusy = true;
        renderAudioList("正在读取可用音频输出…");
        List<Output> outputs = new ArrayList<>();
        outputs.add(new Output(-1, "停用", new int[0]));
        readOutput(card, outputs, 0);
    }

    private void readOutput(AudioCard card, List<Output> outputs, int index) {
        if (index == card.outputCount) {
            audioBusy = false;
            renderAudioList(null);
            new AudioEditor(this, card, outputs, this::saveAudio).show();
            return;
        }
        request(bytes(OUTPUT_INFO, card.index, index), data -> {
            int number = data.getShort();
            int[] rates = new int[u8(data)];
            for (int i = 0; i < rates.length; i++) rates[i] = data.getInt();
            outputs.add(new Output(number, string(data), rates));
            readOutput(card, outputs, index + 1);
        });
    }

    private void saveAudio(AudioCard card) {
        if (!connected || page != Page.AUDIO || audioBusy) return;
        ByteBuffer data = ByteBuffer.allocate(17).order(ByteOrder.LITTLE_ENDIAN);
        data.put((byte) SAVE).put((byte) card.index).putInt(card.revision).putShort((short) card.output);
        data.put((byte) card.volume).put((byte) card.level).put((byte) card.processing).putInt(card.rate);
        data.put((byte) card.dsd).put((byte) (card.hdcd ? 1 : 0));
        audioBusy = true;
        renderAudioList("正在保存并核对设置…");
        audioDeadline = SystemClock.elapsedRealtime() + 28000;
        request(data.array(), reply -> pollAudio(true));
    }

    private void audioError(String text) {
        audioBusy = false;
        cards.clear();
        renderAudioList(text);
    }

    private void request(byte[] payload, Consumer<ByteBuffer> callback) {
        if (!link.request(payload, data -> {
            if (data[0] != 0) {
                if (page == Page.AUDIO) audioError(error(data[0]));
                else {
                    message(error(data[0]));
                    schedulePlayback();
                }
                return;
            }
            try {
                ByteBuffer reader = ByteBuffer.wrap(data).order(ByteOrder.LITTLE_ENDIAN);
                reader.get();
                callback.accept(reader);
            } catch (java.nio.BufferUnderflowException | IllegalArgumentException e) {
                if (page == Page.AUDIO) audioError("面板返回的数据不完整");
                else {
                    message("面板返回的数据不完整");
                    schedulePlayback();
                }
            }
        }) && page == Page.AUDIO) audioError("蓝牙连接不可用，请重试");
    }

    private static byte[] bytes(int... values) {
        byte[] bytes = new byte[values.length];
        for (int i = 0; i < values.length; i++) bytes[i] = (byte) values[i];
        return bytes;
    }

    static int u8(ByteBuffer data) {
        return Byte.toUnsignedInt(data.get());
    }

    static String string(ByteBuffer data) {
        byte[] bytes = new byte[u8(data)];
        data.get(bytes);
        return new String(bytes, StandardCharsets.UTF_8);
    }

    private static String error(int code) {
        return choice(code, "面板命令失败", "等待 Daphile 或播放器连接", "Daphile 正忙，请重试",
            "当前设备不支持这组设置", "设备设置已变化，请重新读取");
    }

    private void message(String text) {
        Toast.makeText(this, text, Toast.LENGTH_SHORT).show();
    }

    static final class AudioCard {
        String name;
        int index, number, revision, outputCount, output, volume, level, processing, rate, dsd;
        boolean hdcd, editable;

        String label() {
            return name + " · 声卡 " + number;
        }
    }

    record Output(int number, String name, int[] rates) {}
}
