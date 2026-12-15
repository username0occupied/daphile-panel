package com.panel.daphile;

import android.os.Handler;
import android.os.Looper;
import android.os.SystemClock;
import android.widget.Button;
import android.widget.LinearLayout;
import java.nio.BufferUnderflowException;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.ArrayList;
import java.util.List;
import java.util.function.Consumer;

final class FileBrowser {
    private static final int BROWSE = 9, PLAY = 10, RESULT = 11, ITEM = 12;
    private static final int FOLDER = 1, TRACK = 2, PLAYLIST = 3, PAGE_SIZE = 6;
    private static final int MINT = 0xff82ddc0, DIM = 0xffaec1c0;
    private static final int REQUEST_TIMEOUT_MS = 15000;

    private record Entry(int id, int kind, String name) {}
    private static final class Folder {
        final Entry entry;
        int start;

        Folder(Entry entry) {
            this.entry = entry;
        }
    }
    private record Listing(int total, int count, int kinds) {}

    private final MainActivity activity;
    private final BleLink link;
    private final Handler main = new Handler(Looper.getMainLooper());
    private final List<Folder> path = new ArrayList<>();
    private final List<Entry> entries = new ArrayList<>();
    private LinearLayout container;
    private boolean connected, busy;
    private int generation, total;
    private String note;

    FileBrowser(MainActivity activity, BleLink link) {
        this.activity = activity;
        this.link = link;
    }

    void open(LinearLayout view, boolean connected) {
        leave();
        this.connected = connected;
        container = view;
        path.clear();
        path.add(new Folder(new Entry(0, FOLDER, "音乐目录")));
        entries.clear();
        total = 0;
        if (connected) load();
        else {
            note = "连接面板后可浏览 Daphile 音乐目录";
            draw();
        }
    }

    void leave() {
        generation++;
        main.removeCallbacksAndMessages(null);
        container = null;
        busy = false;
    }

    boolean back() {
        if (path.size() < 2 || container == null) return false;
        if (!busy) {
            path.remove(path.size() - 1);
            load();
        }
        return true;
    }

    private Folder current() {
        return path.get(path.size() - 1);
    }

    private void draw() {
        if (container == null) return;
        container.removeAllViews();
        StringBuilder breadcrumb = new StringBuilder();
        for (Folder folder : path) {
            if (breadcrumb.length() > 0) breadcrumb.append(" / ");
            breadcrumb.append(folder.entry.name());
        }
        container.addView(activity.label(breadcrumb.toString(), 16, MINT));
        if (connected) {
            LinearLayout actions = activity.row();
            Button back = activity.button("上一级", this::back);
            Button reload = activity.button("刷新", this::load);
            back.setEnabled(path.size() > 1 && !busy);
            reload.setEnabled(!busy);
            activity.addHalf(actions, back);
            activity.addHalf(actions, reload);
            container.addView(actions);
        }
        if (note != null) container.addView(activity.label(note, 14, DIM));
        if (busy || !connected) return;

        for (Entry entry : entries) {
            String prefix = switch (entry.kind()) {
                case FOLDER -> "文件夹  ·  ";
                case TRACK -> "歌曲  ·  ";
                case PLAYLIST -> "列表  ·  ";
                default -> "";
            };
            Button row = activity.button(prefix + entry.name(), () -> activate(entry));
            row.setEnabled(entry.id() != 0 && entry.kind() >= FOLDER && entry.kind() <= PLAYLIST);
            row.setGravity(android.view.Gravity.START | android.view.Gravity.CENTER_VERTICAL);
            container.addView(row);
        }
        if (current().start > 0 || total > entries.size()) {
            LinearLayout pages = activity.row();
            Button previous = activity.button("上一页", () -> page(-PAGE_SIZE));
            Button next = activity.button("下一页", () -> page(PAGE_SIZE));
            previous.setEnabled(current().start > 0);
            next.setEnabled(!entries.isEmpty() && (long) current().start + entries.size() < total);
            activity.addHalf(pages, previous);
            activity.addHalf(pages, next);
            container.addView(pages);
        }
    }

    private void page(int delta) {
        if (busy) return;
        current().start = Math.max(0, current().start + delta);
        load();
    }

    private void start(String text) {
        busy = true;
        note = text;
        draw();
    }

    private void finish(String text) {
        busy = false;
        note = text;
        draw();
    }

    private void load() {
        if (!connected || busy) return;
        entries.clear();
        total = 0;
        start("正在读取目录…");
        loadPage();
    }

    private void loadPage() {
        Folder folder = current();
        browse(folder.entry.id(), folder.start, (ticket, listing) -> {
            if (folder.start > 0 && folder.start >= listing.total()) {
                folder.start = 0;
                loadPage();
                return;
            }
            total = listing.total();
            readEntries(ticket, 0, listing.count());
        });
    }

    private void readEntries(int ticket, int index, int count) {
        if (index == count) {
            finish(entries.isEmpty() ? "此文件夹为空" : note.startsWith("正在读取") ? null : note);
            return;
        }
        byte[] command = packet(6, ITEM).putInt(ticket).put((byte) index).array();
        request(command, data -> {
            int id = data.getInt();
            int kind = MainActivity.u8(data);
            String name = MainActivity.string(data);
            entries.add(new Entry(id, kind, name.isEmpty() ? "未命名" : name));
            readEntries(ticket, index + 1, count);
        });
    }

    private void activate(Entry entry) {
        if (busy) return;
        if (entry.kind() != FOLDER) {
            start("正在开始播放…");
            play(entry, false);
        } else {
            start("正在检查文件夹…");
            inspect(entry, 0, false);
        }
    }

    private void inspect(Entry folder, int offset, boolean foundTrack) {
        browse(folder.id(), offset, (ticket, listing) -> {
            boolean hasTrack = foundTrack || (listing.kinds() & (1 << TRACK)) != 0;
            if ((listing.kinds() & (1 << FOLDER)) != 0) {
                enter(folder, ticket, offset, listing);
            } else if ((long) offset + listing.count() >= listing.total()) {
                if (hasTrack) {
                    start("正在播放文件夹…");
                    play(folder, true);
                } else {
                    enter(folder, ticket, offset, listing);
                }
            } else if (listing.count() == 0) {
                finish("目录内容已变化，请刷新后重试");
            } else {
                inspect(folder, offset + listing.count(), hasTrack);
            }
        });
    }

    private void enter(Entry folder, int ticket, int offset, Listing listing) {
        path.add(new Folder(folder));
        entries.clear();
        note = "正在读取目录…";
        if (offset == 0) {
            total = listing.total();
            readEntries(ticket, 0, listing.count());
        } else {
            loadPage();
        }
    }

    private void play(Entry entry, boolean folder) {
        byte[] command = packet(6, PLAY).putInt(entry.id()).put((byte) entry.kind()).array();
        request(command, data -> poll(data.getInt(), (ticket, ignored) ->
            finish((folder ? "正在播放文件夹 · " : "正在播放 · ") + entry.name()), true,
            SystemClock.elapsedRealtime() + REQUEST_TIMEOUT_MS));
    }

    private interface Result {
        void accept(int ticket, Listing listing);
    }

    private void browse(int id, int offset, Result done) {
        byte[] command = packet(9, BROWSE).putInt(id).putInt(offset).array();
        request(command, data -> poll(data.getInt(), done, false, SystemClock.elapsedRealtime() + REQUEST_TIMEOUT_MS));
    }

    private void poll(int ticket, Result done, boolean playing, long deadline) {
        int token = generation;
        main.postDelayed(() -> {
            if (token != generation) return;
            request(packet(5, RESULT).putInt(ticket).array(), data -> {
                int result = MainActivity.u8(data);
                if (result == 0 && SystemClock.elapsedRealtime() < deadline) {
                    poll(ticket, done, playing, deadline);
                } else if (result == 1) {
                    Listing listing = playing ? null :
                        new Listing(data.getInt(), MainActivity.u8(data), MainActivity.u8(data));
                    done.accept(ticket, listing);
                } else {
                    finish(playing ? "无法开始播放，请检查当前播放器" : "目录读取失败，请刷新后重试");
                }
            });
        }, 150);
    }

    private static ByteBuffer packet(int size, int command) {
        return ByteBuffer.allocate(size).order(ByteOrder.LITTLE_ENDIAN).put((byte) command);
    }

    private void request(byte[] command, Consumer<ByteBuffer> success) {
        int token = generation;
        if (!link.ready()) {
            finish("请重新连接面板");
            return;
        }
        if (link.busy()) {
            main.postDelayed(() -> {
                if (token == generation) request(command, success);
            }, 100);
            return;
        }
        link.request(command, raw -> {
            if (token != generation) return;
            if (raw[0] != 0) {
                finish(switch (raw[0]) {
                    case 1 -> "等待 Daphile 连接，连接后请刷新";
                    case 2 -> "Daphile 或播放器暂时不可用，请重试";
                    case 3 -> "面板不支持此操作，请确认已更新固件";
                    case 4 -> "连接或目录状态已变化，请刷新";
                    default -> "操作失败，请重试";
                });
                return;
            }
            try {
                ByteBuffer data = ByteBuffer.wrap(raw).order(ByteOrder.LITTLE_ENDIAN);
                data.get();
                success.accept(data);
            } catch (BufferUnderflowException e) {
                finish("目录数据不完整，请刷新后重试");
            }
        });
    }
}
