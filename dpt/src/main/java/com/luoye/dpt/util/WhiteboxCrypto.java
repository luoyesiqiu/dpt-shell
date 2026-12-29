package com.luoye.dpt.util;

import com.sun.jna.Library;
import com.sun.jna.Native;

import java.io.File;
import java.security.SecureRandom;
import java.util.Arrays;
import java.util.Locale;

/**
 * Whitebox AES-128 CTR wrapper around the Rust native library.
 *
 * <p>The key is baked into the whitebox tables when the native library is built by Gradle,
 * and the same tables are compiled into the shell. The ciphertext layout is
 * {@code [16-byte nonce][ciphertext]}.</p>
 */
public final class WhiteboxCrypto {
    private static final int NONCE_SIZE = 16;
    private static final SecureRandom SECURE_RANDOM = new SecureRandom();
    private static final String NATIVE_LIB_NAME = resolveNativeLibName();

    private static WhiteboxLibrary library;

    private WhiteboxCrypto() {
    }

    private interface WhiteboxLibrary extends Library {
        int dpt_aes_encrypt_ctr(byte[] nonce, byte[] input, int len, byte[] output);
    }

    static String resolveNativeLibName(String osName) {
        String normalized = osName == null ? "" : osName.toLowerCase(Locale.ROOT);
        if (normalized.contains("win")) {
            return "dpt_aes.dll";
        }
        if (normalized.contains("mac")) {
            return "libdpt_aes.dylib";
        }
        return "libdpt_aes.so";
    }

    private static String resolveNativeLibName() {
        return resolveNativeLibName(System.getProperty("os.name", ""));
    }

    static String resolveArchDir(String osArch) {
        String arch = osArch == null ? "" : osArch.toLowerCase(Locale.ROOT);
        switch (arch) {
            case "amd64":
            case "x86_64":
            case "x64":
            case "x86-64":
                return "x86_64";
            case "x86":
            case "i386":
            case "i486":
            case "i586":
            case "i686":
            case "ia32":
                return "x86";
            case "aarch64":
            case "arm64":
                return "arm64";
            default:
                throw new IllegalStateException("Unsupported JVM architecture: " + osArch);
        }
    }

    private static synchronized WhiteboxLibrary getLibrary() {
        if (library == null) {
            String override = System.getProperty("dpt.whitebox.lib");
            File libFile = (override != null && !override.isEmpty())
                    ? new File(override)
                    : new File(FileUtils.getExecutablePath(),
                            "shell-files" + File.separator + "dyn" + File.separator
                                    + resolveArchDir(System.getProperty("os.arch", ""))
                                    + File.separator + NATIVE_LIB_NAME);
            if (!libFile.exists()) {
                throw new IllegalStateException("Whitebox native library not found: "
                        + libFile.getAbsolutePath());
            }
            library = Native.load(libFile.getAbsolutePath(), WhiteboxLibrary.class);
        }
        return library;
    }

    /**
     * Encrypts {@code plaintext} with whitebox AES-CTR and prepends the random nonce.
     */
    public static byte[] encrypt(byte[] plaintext) {
        if (plaintext == null) {
            throw new IllegalArgumentException("plaintext is null");
        }
        byte[] nonce = new byte[NONCE_SIZE];
        SECURE_RANDOM.nextBytes(nonce);
        byte[] cipher = new byte[plaintext.length];
        int ret = getLibrary().dpt_aes_encrypt_ctr(nonce, plaintext, plaintext.length, cipher);
        if (ret != 0) {
            throw new IllegalStateException("Whitebox encrypt failed: " + ret);
        }
        byte[] result = new byte[NONCE_SIZE + cipher.length];
        System.arraycopy(nonce, 0, result, 0, NONCE_SIZE);
        System.arraycopy(cipher, 0, result, NONCE_SIZE, cipher.length);
        return result;
    }

    /**
     * Decrypts data produced by {@link #encrypt(byte[])}.
     */
    public static byte[] decrypt(byte[] data) {
        if (data == null || data.length < NONCE_SIZE) {
            throw new IllegalArgumentException("invalid whitebox ciphertext");
        }
        byte[] nonce = Arrays.copyOfRange(data, 0, NONCE_SIZE);
        byte[] cipher = Arrays.copyOfRange(data, NONCE_SIZE, data.length);
        byte[] plain = new byte[cipher.length];
        // CTR mode is symmetric, so the single exported CTR operation decrypts too.
        int ret = getLibrary().dpt_aes_encrypt_ctr(nonce, cipher, cipher.length, plain);
        if (ret != 0) {
            throw new IllegalStateException("Whitebox decrypt failed: " + ret);
        }
        return plain;
    }
}
