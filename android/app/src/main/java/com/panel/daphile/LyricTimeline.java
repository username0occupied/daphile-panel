package com.panel.daphile;

import java.util.ArrayList;
import java.util.Comparator;
import java.util.List;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

final class LyricTimeline {
    private static final Pattern STAMP = Pattern.compile("\\[(\\d{1,4}):(\\d{2})(?:[.:](\\d{1,3}))?]");
    private static final Pattern OFFSET = Pattern.compile("(?im)^\\s*\\[offset\\s*:\\s*([+-]?\\d{1,8})]");

    record Line(long atMs, String text) {}

    static List<Line> parse(String lrc) {
        List<Line> lines = new ArrayList<>();
        Matcher offset = OFFSET.matcher(lrc);
        long offsetMs = offset.find() ? Long.parseLong(offset.group(1)) : 0;
        for (String row : lrc.split("\\r?\\n")) {
            Matcher stamp = STAMP.matcher(row);
            int end = 0;
            List<Long> times = new ArrayList<>();
            while (stamp.find() && (end == 0 ? row.substring(0, stamp.start()).trim().isEmpty() : stamp.start() == end)) {
                end = stamp.end();
                int minutes = Integer.parseInt(stamp.group(1));
                int seconds = Integer.parseInt(stamp.group(2));
                if (seconds > 59) continue;
                String digits = stamp.group(3);
                int millis = digits == null ? 0 : Integer.parseInt((digits + "00").substring(0, 3));
                times.add((minutes * 60L + seconds) * 1000 + millis - offsetMs);
            }
            String text = row.substring(end).trim();
            for (long time : times) {
                if (lines.size() >= 600) return java.util.Collections.emptyList();
                lines.add(new Line(Math.max(0, time), text));
            }
        }
        lines.sort(Comparator.comparingLong(Line::atMs));
        return lines;
    }

    static int activeAt(List<Line> lines, long elapsedMs) {
        int low = 0, high = lines.size();
        while (low < high) {
            int mid = low + (high - low) / 2;
            if (lines.get(mid).atMs() <= elapsedMs) low = mid + 1;
            else high = mid;
        }
        return low - 1;
    }
}
