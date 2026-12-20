package com.luoye.dpt.util;

import com.android.dex.DexException;

import java.util.HashMap;
import java.util.Map;

/**
 * Helpers for locating and rewriting encoded_method entries in a dex
 * class_data_item. Protected methods are marked as native with code_off = 0
 * (same encoded length) so ART's dex verifier accepts the dex, and restored
 * by the native patchClass hook before the class is loaded.
 *
 * @author luoyesiqiu
 */
public class ClassDataUtils {

    public static final int ACC_NATIVE = 0x100;
    public static final int ACC_INTERFACE = 0x200;

    /**
     * ART's dex verifier requires constructors (both {@code <init>} and
     * {@code <clinit>}) to have code and must not be marked native or abstract,
     * so they cannot be extracted and marked native.
     */
    public static boolean isConstructorName(String methodName) {
        return "<init>".equals(methodName) || "<clinit>".equals(methodName);
    }

    /**
     * Whether a method must not be marked native with code_off = 0.
     * Constructors cannot be native, and interface methods without code must
     * be public and abstract, so concrete interface methods cannot be marked
     * native either.
     */
    public static boolean mustKeepCode(String methodName, int classAccessFlags) {
        return isConstructorName(methodName) || (classAccessFlags & ACC_INTERFACE) != 0;
    }

    /**
     * Location and decoded values of one encoded_method entry.
     */
    public static final class MethodSlot {
        private final int methodIndex;
        private final int entryOffset;
        private final int entryLength;
        private final int methodIdxDiff;
        private final int accessFlags;
        private final int codeOff;

        public MethodSlot(int methodIndex, int entryOffset, int entryLength,
                          int methodIdxDiff, int accessFlags, int codeOff) {
            this.methodIndex = methodIndex;
            this.entryOffset = entryOffset;
            this.entryLength = entryLength;
            this.methodIdxDiff = methodIdxDiff;
            this.accessFlags = accessFlags;
            this.codeOff = codeOff;
        }

        public int getMethodIndex() {
            return methodIndex;
        }

        public int getEntryOffset() {
            return entryOffset;
        }

        public int getEntryLength() {
            return entryLength;
        }

        public int getMethodIdxDiff() {
            return methodIdxDiff;
        }

        public int getAccessFlags() {
            return accessFlags;
        }

        public int getCodeOff() {
            return codeOff;
        }
    }

    private static final class UlebReader {
        private final byte[] data;
        private int position;

        UlebReader(byte[] data, int position) {
            this.data = data;
            this.position = position;
        }

        int readUleb128() {
            long result = 0;
            int shift = 0;
            while (true) {
                if (position >= data.length) {
                    throw new DexException("unexpected end of class_data_item");
                }
                int b = data[position++] & 0xff;
                result |= (long) (b & 0x7f) << shift;
                if ((b & 0x80) == 0) {
                    break;
                }
                shift += 7;
                if (shift >= 35) {
                    throw new DexException("invalid uleb128 in class_data_item");
                }
            }
            return (int) result;
        }
    }

    /**
     * Parse a class_data_item and return a map of absolute method index to
     * its encoded_method slot. Methods without code are also included.
     */
    public static Map<Integer, MethodSlot> findMethods(byte[] dexData, int classDataOffset) {
        Map<Integer, MethodSlot> methods = new HashMap<>();
        UlebReader reader = new UlebReader(dexData, classDataOffset);

        int staticFieldsSize = reader.readUleb128();
        int instanceFieldsSize = reader.readUleb128();
        int directMethodsSize = reader.readUleb128();
        int virtualMethodsSize = reader.readUleb128();

        int fieldsSize = staticFieldsSize + instanceFieldsSize;
        for (int i = 0; i < fieldsSize; i++) {
            reader.readUleb128(); // field_idx_diff
            reader.readUleb128(); // access_flags
        }

        readMethodSlots(reader, directMethodsSize, methods);
        readMethodSlots(reader, virtualMethodsSize, methods);
        return methods;
    }

    private static void readMethodSlots(UlebReader reader, int methodCount,
                                        Map<Integer, MethodSlot> methods) {
        int methodIndex = 0;
        for (int i = 0; i < methodCount; i++) {
            int start = reader.position;
            int methodIdxDiff = reader.readUleb128();
            methodIndex += methodIdxDiff;
            int accessFlags = reader.readUleb128();
            int codeOff = reader.readUleb128();
            int length = reader.position - start;
            methods.put(methodIndex,
                    new MethodSlot(methodIndex, start, length, methodIdxDiff, accessFlags, codeOff));
        }
    }

    public static int minUleb128Length(int value) {
        if (value < 0) {
            throw new DexException("negative uleb128 value: " + value);
        }
        int length = 1;
        while ((value >>>= 7) != 0) {
            length++;
        }
        return length;
    }

    public static boolean canEncodeMethodEntry(int methodIdxDiff, int accessFlags,
                                               int codeOff, int encodedLength) {
        if (methodIdxDiff < 0 || accessFlags < 0 || codeOff < 0 || encodedLength <= 0) {
            return false;
        }
        int minLength = minUleb128Length(methodIdxDiff)
                + minUleb128Length(accessFlags)
                + minUleb128Length(codeOff);
        return minLength <= encodedLength && encodedLength <= 15;
    }

    /**
     * Encode one encoded_method entry (method_idx_diff, access_flags, code_off)
     * into exactly encodedLength bytes using padded uleb128 fields.
     */
    public static byte[] encodeMethodEntry(int methodIdxDiff, int accessFlags,
                                           int codeOff, int encodedLength) {
        if (!canEncodeMethodEntry(methodIdxDiff, accessFlags, codeOff, encodedLength)) {
            throw new DexException("method entry does not fit into " + encodedLength
                    + " bytes: idxDiff=" + methodIdxDiff + ", flags=" + accessFlags
                    + ", codeOff=" + codeOff);
        }

        int[] widths = {
                minUleb128Length(methodIdxDiff),
                minUleb128Length(accessFlags),
                minUleb128Length(codeOff)
        };
        int extra = encodedLength - (widths[0] + widths[1] + widths[2]);
        for (int i = 0; i < widths.length && extra > 0; i++) {
            while (extra > 0 && widths[i] < 5) {
                widths[i]++;
                extra--;
            }
        }

        byte[] result = new byte[encodedLength];
        int pos = 0;
        int[] values = {methodIdxDiff, accessFlags, codeOff};
        for (int i = 0; i < values.length; i++) {
            pos = writeUleb128(result, pos, values[i], widths[i]);
        }
        return result;
    }

    private static int writeUleb128(byte[] out, int pos, int value, int width) {
        for (int i = 0; i < width; i++) {
            int b = (value >>> (7 * i)) & 0x7f;
            if (i < width - 1) {
                b |= 0x80;
            }
            out[pos++] = (byte) b;
        }
        return pos;
    }
}
