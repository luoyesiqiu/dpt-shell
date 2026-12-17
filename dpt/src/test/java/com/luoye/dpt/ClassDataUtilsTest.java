package com.luoye.dpt;

import com.android.dex.DexException;
import com.luoye.dpt.util.ClassDataUtils;
import org.junit.Assert;
import org.junit.Test;

import java.io.ByteArrayOutputStream;
import java.util.Map;

public class ClassDataUtilsTest {

    private static void writeUleb(ByteArrayOutputStream out, int value) {
        do {
            int b = value & 0x7f;
            value >>>= 7;
            if (value != 0) {
                b |= 0x80;
            }
            out.write(b);
        } while (value != 0);
    }

    private static byte[] buildClassData() {
        ByteArrayOutputStream out = new ByteArrayOutputStream();
        writeUleb(out, 1); // static fields
        writeUleb(out, 0); // instance fields
        writeUleb(out, 2); // direct methods
        writeUleb(out, 1); // virtual methods

        // static field
        writeUleb(out, 3);
        writeUleb(out, 0x8);

        // direct method 0: index 1, public, codeOff 0x120 (2 bytes)
        writeUleb(out, 1);
        writeUleb(out, 0x1);
        writeUleb(out, 0x120);
        // direct method 1: index 5 (diff 4), public static, codeOff 0x1234 (2 bytes)
        writeUleb(out, 4);
        writeUleb(out, 0x9);
        writeUleb(out, 0x1234);
        // virtual method 0: index 2, public, codeOff 0x4000 (3 bytes)
        writeUleb(out, 2);
        writeUleb(out, 0x1);
        writeUleb(out, 0x4000);
        return out.toByteArray();
    }

    @Test
    public void findMethodsShouldParseSlots() {
        byte[] data = buildClassData();
        Map<Integer, ClassDataUtils.MethodSlot> methods = ClassDataUtils.findMethods(data, 0);

        Assert.assertEquals(3, methods.size());

        ClassDataUtils.MethodSlot m1 = methods.get(1);
        Assert.assertNotNull(m1);
        Assert.assertEquals(1, m1.getMethodIdxDiff());
        Assert.assertEquals(0x1, m1.getAccessFlags());
        Assert.assertEquals(0x120, m1.getCodeOff());
        Assert.assertEquals(4, m1.getEntryLength());

        ClassDataUtils.MethodSlot m5 = methods.get(5);
        Assert.assertNotNull(m5);
        Assert.assertEquals(4, m5.getMethodIdxDiff());
        Assert.assertEquals(0x9, m5.getAccessFlags());
        Assert.assertEquals(0x1234, m5.getCodeOff());
        Assert.assertEquals(4, m5.getEntryLength());

        ClassDataUtils.MethodSlot m2 = methods.get(2);
        Assert.assertNotNull(m2);
        Assert.assertEquals(2, m2.getMethodIdxDiff());
        Assert.assertEquals(0x1, m2.getAccessFlags());
        Assert.assertEquals(0x4000, m2.getCodeOff());
        Assert.assertEquals(5, m2.getEntryLength());
    }

    @Test
    public void encodeNativeEntryKeepsLength() {
        byte[] data = buildClassData();
        Map<Integer, ClassDataUtils.MethodSlot> methods = ClassDataUtils.findMethods(data, 0);

        ClassDataUtils.MethodSlot slot = methods.get(1);
        int nativeFlags = slot.getAccessFlags() | ClassDataUtils.ACC_NATIVE;
        byte[] entry = ClassDataUtils.encodeMethodEntry(
                slot.getMethodIdxDiff(), nativeFlags, 0, slot.getEntryLength());
        Assert.assertEquals(slot.getEntryLength(), entry.length);

        for (int i = 0; i < entry.length; i++) {
            data[slot.getEntryOffset() + i] = entry[i];
        }
        Map<Integer, ClassDataUtils.MethodSlot> modified = ClassDataUtils.findMethods(data, 0);
        ClassDataUtils.MethodSlot nativeSlot = modified.get(1);
        Assert.assertEquals(nativeFlags, nativeSlot.getAccessFlags());
        Assert.assertEquals(0, nativeSlot.getCodeOff());
        Assert.assertEquals(slot.getEntryOffset(), nativeSlot.getEntryOffset());
        Assert.assertEquals(slot.getEntryLength(), nativeSlot.getEntryLength());
    }

    @Test
    public void encodeRestoredEntryKeepsLengthWithPadding() {
        byte[] data = buildClassData();
        Map<Integer, ClassDataUtils.MethodSlot> methods = ClassDataUtils.findMethods(data, 0);
        ClassDataUtils.MethodSlot slot = methods.get(2); // code_off 0x4000 -> 3 bytes, modified needs padding

        int nativeFlags = slot.getAccessFlags() | ClassDataUtils.ACC_NATIVE;
        byte[] nativeEntry = ClassDataUtils.encodeMethodEntry(
                slot.getMethodIdxDiff(), nativeFlags, 0, slot.getEntryLength());
        System.arraycopy(nativeEntry, 0, data, slot.getEntryOffset(), nativeEntry.length);

        ClassDataUtils.MethodSlot nativeSlot = ClassDataUtils.findMethods(data, 0).get(2);
        Assert.assertEquals(nativeFlags, nativeSlot.getAccessFlags());
        Assert.assertEquals(0, nativeSlot.getCodeOff());
        Assert.assertEquals(slot.getEntryLength(), nativeSlot.getEntryLength());

        int restoredFlags = nativeSlot.getAccessFlags() & ~ClassDataUtils.ACC_NATIVE;
        byte[] restored = ClassDataUtils.encodeMethodEntry(
                nativeSlot.getMethodIdxDiff(), restoredFlags, slot.getCodeOff(), nativeSlot.getEntryLength());
        Assert.assertEquals(slot.getEntryLength(), restored.length);

        System.arraycopy(restored, 0, data, nativeSlot.getEntryOffset(), restored.length);
        ClassDataUtils.MethodSlot restoredSlot = ClassDataUtils.findMethods(data, 0).get(2);
        Assert.assertEquals(slot.getAccessFlags(), restoredSlot.getAccessFlags());
        Assert.assertEquals(slot.getCodeOff(), restoredSlot.getCodeOff());
        Assert.assertEquals(slot.getMethodIdxDiff(), restoredSlot.getMethodIdxDiff());
        Assert.assertEquals(slot.getEntryOffset(), restoredSlot.getEntryOffset());
        Assert.assertEquals(slot.getEntryLength(), restoredSlot.getEntryLength());
    }

    @Test(expected = DexException.class)
    public void encodeTooShortShouldThrow() {
        ClassDataUtils.encodeMethodEntry(1, ClassDataUtils.ACC_NATIVE | 0x1, 0, 2);
    }
}
