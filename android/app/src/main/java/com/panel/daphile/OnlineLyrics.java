package com.panel.daphile;

import android.net.Uri;
import android.os.Build;
import org.json.JSONArray;
import org.json.JSONException;
import org.json.JSONObject;
import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.net.URL;
import java.nio.charset.StandardCharsets;
import java.text.Normalizer;
import java.util.Collections;
import java.util.List;
import java.util.Locale;
import javax.net.ssl.HttpsURLConnection;

final class OnlineLyrics {
    private static final String ENDPOINT = "https://lrclib.net/api/search";
    private static final int MAX_RESPONSE = 2 * 1024 * 1024;
    private static final int MAX_LYRIC_LENGTH = 100_000;

    @android.annotation.TargetApi(29)
    private static final class Chinese {
        private static final ThreadLocal<android.icu.text.Transliterator> SIMPLIFY =
            ThreadLocal.withInitial(() -> {
                try {
                    return android.icu.text.Transliterator.getInstance("Traditional-Simplified");
                } catch (IllegalArgumentException unavailable) {
                    return null;
                }
            });

        static String simplify(String value) {
            android.icu.text.Transliterator transliterator = SIMPLIFY.get();
            return transliterator == null ? value : transliterator.transliterate(value);
        }
    }

    record Song(String title, String artist, String album, int duration) {}
    record Lyrics(String plain, List<LyricTimeline.Line> lines, boolean instrumental) {}

    static Lyrics find(Song song) throws IOException, JSONException {
        JSONObject result = bestMatch(song, search(song.title(), song.artist()));
        if (result == null && Build.VERSION.SDK_INT >= 29 && containsHan(song.title() + song.artist())) {
            String title = Chinese.simplify(song.title());
            String artist = Chinese.simplify(song.artist());
            if (!title.equals(song.title()) || !artist.equals(song.artist())) {
                result = bestMatch(song, search(title, artist));
            }
        }
        if (result == null) return null;
        if (result.optBoolean("instrumental")) return new Lyrics("", Collections.emptyList(), true);

        List<LyricTimeline.Line> lines = LyricTimeline.parse(text(result, "syncedLyrics"));
        String plain = text(result, "plainLyrics").trim();
        if (plain.isEmpty()) {
            StringBuilder builder = new StringBuilder();
            for (LyricTimeline.Line line : lines) builder.append(line.text()).append('\n');
            plain = builder.toString().trim();
        }
        if (plain.isEmpty()) return null;
        // Versions with clearly different lengths can share lyrics, but their timestamps may differ.
        double duration = result.optDouble("duration", 0);
        if (song.duration() <= 0 || duration <= 0 || Math.abs(duration - song.duration()) > 3) {
            lines = Collections.emptyList();
        }
        return new Lyrics(plain, lines, false);
    }

    private static JSONArray search(String title, String artist) throws IOException, JSONException {
        Uri.Builder url = Uri.parse(ENDPOINT).buildUpon().appendQueryParameter("track_name", title);
        if (!artist.isEmpty()) url.appendQueryParameter("artist_name", artist);
        HttpsURLConnection connection = (HttpsURLConnection) new URL(url.build().toString()).openConnection();
        connection.setConnectTimeout(6500);
        connection.setReadTimeout(6500);
        connection.setInstanceFollowRedirects(false);
        connection.setRequestProperty("User-Agent", "Daphile Panel/1.1");
        connection.setRequestProperty("Accept", "application/json");
        try {
            int status = connection.getResponseCode();
            if (status == 404) return new JSONArray();
            if (status != 200) throw new IOException("Lyrics service HTTP " + status);
            try (InputStream input = connection.getInputStream();
                 ByteArrayOutputStream output = new ByteArrayOutputStream()) {
                byte[] chunk = new byte[4096];
                int count;
                while ((count = input.read(chunk)) != -1) {
                    if (output.size() + count > MAX_RESPONSE || Thread.currentThread().isInterrupted()) {
                        throw new IOException("Lyrics response interrupted or too large");
                    }
                    output.write(chunk, 0, count);
                }
                return new JSONArray(new String(output.toByteArray(), StandardCharsets.UTF_8));
            }
        } finally {
            connection.disconnect();
        }
    }

    static JSONObject bestMatch(Song song, JSONArray candidates) {
        String title = normalized(song.title());
        String artist = normalized(song.artist());
        String album = normalized(song.album());
        if (title.isEmpty()) return null;
        JSONObject best = null;
        double bestScore = Double.NEGATIVE_INFINITY;
        for (int i = 0; i < candidates.length(); i++) {
            JSONObject candidate = candidates.optJSONObject(i);
            if (candidate == null || !title.equals(normalized(text(candidate, "trackName")))) continue;
            if (!artist.isEmpty() && !artist.equals(normalized(text(candidate, "artistName")))) continue;
            String lrc = text(candidate, "syncedLyrics");
            boolean instrumental = candidate.optBoolean("instrumental");
            if (!instrumental && lrc.trim().isEmpty() && text(candidate, "plainLyrics").trim().isEmpty()) continue;

            double length = candidate.optDouble("duration", 0);
            double gap = length > 0 && song.duration() > 0 ? Math.abs(length - song.duration()) : 999;
            boolean sameAlbum = !album.isEmpty() && album.equals(normalized(text(candidate, "albumName")));
            if (artist.isEmpty() && !sameAlbum && gap > 3) continue;
            if (instrumental && !sameAlbum && gap > 3) continue;
            double score = (gap <= 3 ? 100 : 0) + (sameAlbum ? 22 : 0) - Math.min(gap, 60) / 2
                           + (!lrc.trim().isEmpty() && gap <= 3 ? 10 : 0) - (instrumental ? 4 : 0);
            if (score > bestScore) {
                best = candidate;
                bestScore = score;
            }
        }
        return best;
    }

    private static String text(JSONObject object, String field) {
        String value = object.optString(field, "");
        return object.isNull(field) || value.length() > MAX_LYRIC_LENGTH ? "" : value;
    }

    private static boolean containsHan(String value) {
        return value.codePoints().anyMatch(c -> Character.UnicodeScript.of(c) == Character.UnicodeScript.HAN);
    }

    private static String normalized(String value) {
        String cleaned = Normalizer.normalize(value, Normalizer.Form.NFKC).toLowerCase(Locale.ROOT);
        if (Build.VERSION.SDK_INT >= 29 && containsHan(cleaned)) cleaned = Chinese.simplify(cleaned);
        return cleaned.replaceAll("[^\\p{L}\\p{N}]", "");
    }
}
