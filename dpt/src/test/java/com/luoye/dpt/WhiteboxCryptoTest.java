package com.luoye.dpt;

import com.luoye.dpt.util.WhiteboxCrypto;
import org.junit.Test;

import java.nio.charset.StandardCharsets;
import java.util.Arrays;

import static org.junit.Assert.assertArrayEquals;
import static org.junit.Assert.assertEquals;
import static org.junit.Assert.assertFalse;
import static org.junit.Assert.assertTrue;

public class WhiteboxCryptoTest {

    @Test
    public void encryptRoundTrip() {
        byte[] plaintext = "{\"shellPkgName\":\"com.example.shell\",\"appPackageName\":\"com.example.app\"}"
                .getBytes(StandardCharsets.UTF_8);
        byte[] encrypted = WhiteboxCrypto.encrypt(plaintext);

        assertEquals(plaintext.length + 16, encrypted.length);
        assertArrayEquals(plaintext, WhiteboxCrypto.decrypt(encrypted));
    }

    @Test
    public void encryptHandlesEmptyAndPartialBlocks() {
        byte[] empty = new byte[0];
        byte[] encryptedEmpty = WhiteboxCrypto.encrypt(empty);
        assertEquals(16, encryptedEmpty.length);
        assertArrayEquals(empty, WhiteboxCrypto.decrypt(encryptedEmpty));

        for (int length : new int[]{1, 15, 16, 17, 31, 32, 33, 255}) {
            byte[] plaintext = new byte[length];
            for (int i = 0; i < length; i++) {
                plaintext[i] = (byte) (i * 7 + 3);
            }
            byte[] encrypted = WhiteboxCrypto.encrypt(plaintext);
            assertEquals(length + 16, encrypted.length);
            assertArrayEquals(plaintext, WhiteboxCrypto.decrypt(encrypted));
        }
    }

    @Test
    public void encryptUsesRandomNonce() {
        byte[] plaintext = "same plaintext".getBytes(StandardCharsets.UTF_8);
        byte[] first = WhiteboxCrypto.encrypt(plaintext);
        byte[] second = WhiteboxCrypto.encrypt(plaintext);

        assertFalse(Arrays.equals(first, second));
        assertArrayEquals(plaintext, WhiteboxCrypto.decrypt(first));
        assertArrayEquals(plaintext, WhiteboxCrypto.decrypt(second));
    }

    @Test
    public void decryptRejectsShortData() {
        try {
            WhiteboxCrypto.decrypt(new byte[15]);
        } catch (IllegalArgumentException expected) {
            assertTrue(expected.getMessage().contains("invalid"));
            return;
        }
        throw new AssertionError("expected IllegalArgumentException");
    }
}
