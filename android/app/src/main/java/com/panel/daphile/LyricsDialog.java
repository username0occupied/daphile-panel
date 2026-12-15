package com.panel.daphile;

import android.app.AlertDialog;
import android.os.Handler;
import android.os.Looper;
import android.os.SystemClock;
import android.view.Gravity;
import android.view.MotionEvent;
import android.view.View;
import android.view.ViewConfiguration;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;
import org.json.JSONException;
import java.io.IOException;
import java.util.ArrayList;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.Future;

final class LyricsDialog {
    private static final int TEXT = 0xfff3f7f5;
    private static final int DIM = 0xffaec1c0;
    private static final int MINT = 0xff82ddc0;

    private final MainActivity activity;
    private final Handler main = new Handler(Looper.getMainLooper());
    private final ExecutorService worker = Executors.newSingleThreadExecutor();
    private final LinkedHashMap<OnlineLyrics.Song, OnlineLyrics.Lyrics> cache = new LinkedHashMap<>();
    private final List<TextView> rows = new ArrayList<>();
    private AlertDialog dialog;
    private ScrollView scroll;
    private LinearLayout lyricsView;
    private TextView artist, feedback;
    private Button retry, follow;
    private OnlineLyrics.Song song;
    private OnlineLyrics.Lyrics lyrics;
    private Future<?> pending;
    private int generation, highlighted = -1;
    private long elapsedMs, sampledAt;
    private boolean playing, autoScroll = true;

    LyricsDialog(MainActivity activity) {
        this.activity = activity;
    }

    void show(OnlineLyrics.Song current, int elapsed, boolean playing) {
        if (dialog != null || current == null) return;
        LinearLayout body = new LinearLayout(activity);
        body.setOrientation(LinearLayout.VERTICAL);
        int padding = activity.dp(22);
        body.setPadding(padding, 0, padding, 0);
        artist = activity.label("", 14, DIM);
        body.addView(artist);

        scroll = new ScrollView(activity) {
            private final int slop = ViewConfiguration.get(activity).getScaledTouchSlop();
            private float downY;

            @Override public boolean dispatchTouchEvent(MotionEvent event) {
                if (event.getActionMasked() == MotionEvent.ACTION_DOWN) downY = event.getY();
                if (event.getActionMasked() == MotionEvent.ACTION_MOVE &&
                    Math.abs(event.getY() - downY) > slop && synced()) {
                    autoScroll = false;
                    follow.setEnabled(true);
                }
                return super.dispatchTouchEvent(event);
            }
        };
        lyricsView = new LinearLayout(activity);
        lyricsView.setOrientation(LinearLayout.VERTICAL);
        scroll.addView(lyricsView);
        int maxHeight = Math.min(activity.dp(400), activity.getResources().getDisplayMetrics().heightPixels / 2);
        body.addView(scroll, new LinearLayout.LayoutParams(-1, maxHeight));
        feedback = activity.label("", 13, DIM);
        body.addView(feedback);
        retry = activity.button("重试", this::search);
        follow = activity.button("跟随播放", () -> {
            autoScroll = true;
            follow.setEnabled(false);
            scrollToActive();
        });
        body.addView(retry);
        body.addView(follow);

        dialog = new AlertDialog.Builder(activity).setTitle(current.title()).setView(body)
            .setPositiveButton("关闭", null).create();
        dialog.setOnDismissListener(ignored -> reset());
        dialog.show();
        update(current, elapsed, playing);
        main.post(tick);
    }

    void update(OnlineLyrics.Song current, int elapsed, boolean playing) {
        if (dialog == null || current == null) return;
        elapsedMs = Math.max(0L, elapsed * 1000L);
        sampledAt = SystemClock.elapsedRealtime();
        this.playing = playing;
        if (!current.equals(song)) {
            song = current;
            dialog.setTitle(song.title());
            artist.setText(song.artist());
            artist.setVisibility(song.artist().isEmpty() ? View.GONE : View.VISIBLE);
            search();
        }
        updateHighlight();
    }

    private void search() {
        if (song == null) return;
        int token = ++generation;
        if (pending != null) pending.cancel(true);
        pending = null;
        lyrics = cache.get(song);
        if (lyrics != null) {
            renderLyrics();
            return;
        }
        clearRows();
        feedback.setText("正在联网搜索歌词…");
        retry.setVisibility(View.GONE);
        follow.setVisibility(View.GONE);
        OnlineLyrics.Song target = song;
        pending = worker.submit(() -> {
            try {
                OnlineLyrics.Lyrics result = OnlineLyrics.find(target);
                main.post(() -> {
                    if (dialog == null || token != generation) return;
                    pending = null;
                    lyrics = result;
                    if (result != null) {
                        if (cache.size() >= 16) cache.remove(cache.keySet().iterator().next());
                        cache.put(target, result);
                        renderLyrics();
                    } else {
                        showMessage("未找到这首歌的歌词");
                    }
                });
            } catch (IOException | JSONException e) {
                main.post(() -> {
                    if (dialog == null || token != generation) return;
                    pending = null;
                    showMessage("歌词查询失败，请检查手机网络后重试");
                });
            }
        });
    }

    private void showMessage(String text) {
        clearRows();
        feedback.setText(text);
        retry.setVisibility(View.VISIBLE);
        follow.setVisibility(View.GONE);
    }

    private void clearRows() {
        lyricsView.removeAllViews();
        rows.clear();
        highlighted = -1;
        autoScroll = true;
        scroll.scrollTo(0, 0);
    }

    private boolean synced() {
        return lyrics != null && !lyrics.lines().isEmpty();
    }

    private void renderLyrics() {
        clearRows();
        retry.setVisibility(View.GONE);
        follow.setVisibility(synced() ? View.VISIBLE : View.GONE);
        follow.setEnabled(false);
        feedback.setText(synced() ? "同步歌词 · LRCLIB" : lyrics.instrumental() ? "纯音乐 · LRCLIB" : "文本歌词 · LRCLIB");
        if (synced()) {
            for (LyricTimeline.Line line : lyrics.lines()) {
                TextView text = activity.label(line.text(), 17, DIM);
                text.setGravity(Gravity.CENTER_HORIZONTAL);
                text.setPadding(0, activity.dp(5), 0, activity.dp(5));
                lyricsView.addView(text);
                rows.add(text);
            }
            updateHighlight();
        } else if (!lyrics.instrumental()) {
            TextView text = activity.label(lyrics.plain(), 17, TEXT);
            text.setLineSpacing(activity.dp(5), 1f);
            text.setPadding(0, activity.dp(10), 0, activity.dp(10));
            lyricsView.addView(text);
        }
    }

    private final Runnable tick = new Runnable() {
        @Override public void run() {
            if (dialog == null) return;
            updateHighlight();
            main.postDelayed(this, 250);
        }
    };

    private void updateHighlight() {
        if (!synced()) return;
        long time = elapsedMs + (playing ? Math.min(2000, SystemClock.elapsedRealtime() - sampledAt) : 0);
        int next = LyricTimeline.activeAt(lyrics.lines(), time);
        if (next == highlighted) return;
        if (highlighted >= 0) rows.get(highlighted).setTextColor(DIM);
        highlighted = next;
        if (next >= 0) rows.get(next).setTextColor(MINT);
        if (autoScroll) scrollToActive();
    }

    private void scrollToActive() {
        if (highlighted < 0) {
            scroll.smoothScrollTo(0, 0);
            return;
        }
        TextView row = rows.get(highlighted);
        scroll.post(() -> {
            if (dialog == null || !autoScroll || highlighted < 0 || rows.get(highlighted) != row) return;
            int target = row.getTop() + row.getHeight() / 2 - scroll.getHeight() / 2;
            scroll.smoothScrollTo(0, Math.max(0, target));
        });
    }

    void dismiss() {
        if (dialog != null) dialog.dismiss();
    }

    private void reset() {
        dialog = null;
        song = null;
        lyrics = null;
        rows.clear();
        generation++;
        if (pending != null) pending.cancel(true);
        pending = null;
        main.removeCallbacksAndMessages(null);
    }

    void close() {
        dismiss();
        worker.shutdownNow();
    }
}
