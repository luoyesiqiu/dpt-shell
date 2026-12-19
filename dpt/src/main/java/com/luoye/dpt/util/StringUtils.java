package com.luoye.dpt.util;

import java.security.SecureRandom;
import java.util.Locale;

public class StringUtils {

    public static String generateIdentifier(int minLength) {
        SecureRandom secureRandom = new SecureRandom();
        final int cnt = secureRandom.nextInt(minLength) + minLength;
        StringBuilder sb = new StringBuilder();
        for(int i = 0;i < cnt;i++) {
            char baseChar = secureRandom.nextBoolean() ? 'A' : 'a';

            int index = secureRandom.nextInt(26);
            char ch = (char) (baseChar + index);
            sb.append(ch);
        }

        return sb.toString();
    }

    public static String capitalizeFirstLetter(String str) {
        if (str == null || str.isEmpty()) {
            return str;
        }
        return Character.toUpperCase(str.charAt(0)) + str.substring(1);
    }

    /**
     * Format a byte count using b, kb, mb, gb, tb units.
     * Counts up to 1024 bytes are shown in b, larger counts are scaled by 1024.
     */
    public static String formatByteSize(long bytes) {
        if (bytes <= 1024) {
            return bytes + " b";
        }
        String[] units = {"kb", "mb", "gb", "tb"};
        double value = bytes;
        int unitIndex = -1;
        while (value >= 1024 && unitIndex < units.length - 1) {
            value /= 1024;
            unitIndex++;
        }
        return String.format(Locale.US, "%.2f %s", value, units[unitIndex]);
    }
}
