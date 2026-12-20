package com.luoye.dpt;

import com.android.dex.ClassData;
import com.android.dex.ClassDef;
import com.android.dex.Dex;
import com.android.dx.Code;
import com.android.dx.DexMaker;
import com.android.dx.MethodId;
import com.android.dx.TypeId;
import com.luoye.dpt.config.ShellConfig;
import com.luoye.dpt.model.Instruction;
import com.luoye.dpt.util.ClassDataUtils;
import com.luoye.dpt.util.CryptoUtils;
import com.luoye.dpt.util.DexUtils;

import org.junit.Assert;
import org.junit.Rule;
import org.junit.Test;
import org.junit.rules.TemporaryFolder;

import java.io.File;
import java.lang.reflect.Modifier;
import java.nio.file.Files;
import java.util.HashMap;
import java.util.List;
import java.util.Map;

public class DexUtilsTest {

    @Rule
    public TemporaryFolder temporaryFolder = new TemporaryFolder();

    private static byte[] buildTestDex() throws Exception {
        DexMaker dexMaker = new DexMaker();
        TypeId<?> typeId = TypeId.get("Ltest/ConstructorStub;");
        dexMaker.declare(typeId, "ConstructorStub.java", Modifier.PUBLIC, TypeId.OBJECT);

        MethodId<?, Void> constructor = typeId.getConstructor();
        Code constructorCode = dexMaker.declare(constructor, Modifier.PUBLIC);
        constructorCode.returnVoid();

        MethodId<?, Void> clinit = typeId.getMethod(TypeId.VOID, "<clinit>");
        Code clinitCode = dexMaker.declare(clinit, Modifier.STATIC);
        clinitCode.returnVoid();

        MethodId<?, Void> normalMethod = typeId.getMethod(TypeId.VOID, "normalMethod");
        Code normalCode = dexMaker.declare(normalMethod, Modifier.PUBLIC | Modifier.STATIC);
        normalCode.returnVoid();

        TypeId<?> interfaceId = TypeId.get("Ltest/TestInterface;");
        // DexMaker cannot declare interfaces directly, patch the flag afterwards.
        dexMaker.declare(interfaceId, "TestInterface.java",
                Modifier.PUBLIC | Modifier.ABSTRACT, TypeId.OBJECT);

        MethodId<?, Void> defaultMethod = interfaceId.getMethod(TypeId.VOID, "defaultMethod");
        Code defaultCode = dexMaker.declare(defaultMethod, Modifier.PUBLIC);
        defaultCode.returnVoid();

        MethodId<?, Void> interfaceStaticMethod = interfaceId.getMethod(TypeId.VOID, "interfaceStaticMethod");
        Code interfaceStaticCode = dexMaker.declare(interfaceStaticMethod, Modifier.PUBLIC | Modifier.STATIC);
        interfaceStaticCode.returnVoid();

        MethodId<?, Void> abstractMethod = interfaceId.getMethod(TypeId.VOID, "abstractMethod");
        dexMaker.declare(abstractMethod, Modifier.PUBLIC | Modifier.ABSTRACT);

        byte[] dexData = dexMaker.generate();
        setClassAccessFlags(dexData, "Ltest/TestInterface;", ClassDataUtils.ACC_INTERFACE);
        updateDexHashes(dexData);
        return dexData;
    }

    private static void setClassAccessFlags(byte[] dexData, String descriptor, int flagsToAdd) {
        int stringIdsOff = readInt32(dexData, 60);
        int typeIdsOff = readInt32(dexData, 68);
        int classDefsSize = readInt32(dexData, 96);
        int classDefsOff = readInt32(dexData, 100);
        for (int i = 0; i < classDefsSize; i++) {
            int classDefOff = classDefsOff + i * 32;
            int classIdx = readInt32(dexData, classDefOff);
            int descIdx = readInt32(dexData, typeIdsOff + classIdx * 4);
            int strDataOff = readInt32(dexData, stringIdsOff + descIdx * 4);
            int pos = strDataOff;
            while ((dexData[pos] & 0x80) != 0) {
                pos++;
            }
            pos++;
            int end = pos;
            while (dexData[end] != 0) {
                end++;
            }
            String actual = new String(dexData, pos, end - pos, java.nio.charset.StandardCharsets.UTF_8);
            if (descriptor.equals(actual)) {
                int flags = readInt32(dexData, classDefOff + 4) | flagsToAdd;
                writeInt32(dexData, classDefOff + 4, flags);
                return;
            }
        }
        throw new AssertionError("class not found: " + descriptor);
    }

    private static void updateDexHashes(byte[] dexData) throws Exception {
        java.security.MessageDigest digest = java.security.MessageDigest.getInstance("SHA-1");
        digest.update(dexData, 32, dexData.length - 32);
        System.arraycopy(digest.digest(), 0, dexData, 12, 20);
        java.util.zip.Adler32 adler = new java.util.zip.Adler32();
        adler.update(dexData, 12, dexData.length - 12);
        writeInt32(dexData, 8, (int) adler.getValue());
    }

    private static void writeInt32(byte[] data, int offset, int value) {
        data[offset] = (byte) value;
        data[offset + 1] = (byte) (value >> 8);
        data[offset + 2] = (byte) (value >> 16);
        data[offset + 3] = (byte) (value >> 24);
    }

    private static ClassDef findClassDef(Dex dex, String descriptor) {
        for (ClassDef classDef : dex.classDefs()) {
            if (descriptor.equals(dex.typeNames().get(classDef.getTypeIndex()))) {
                return classDef;
            }
        }
        throw new AssertionError("class not found: " + descriptor);
    }

    private static byte[] insnsBytes(byte[] dexData, int codeOff) {
        int insnsSize = readInt32(dexData, codeOff + 12);
        byte[] insns = new byte[insnsSize * 2];
        System.arraycopy(dexData, codeOff + 16, insns, 0, insns.length);
        return insns;
    }

    private static int readInt32(byte[] data, int offset) {
        return (data[offset] & 0xff)
                | ((data[offset + 1] & 0xff) << 8)
                | ((data[offset + 2] & 0xff) << 16)
                | ((data[offset + 3] & 0xff) << 24);
    }

    private static Map<String, ClassData.Method> methodsByName(Dex dex, ClassDef classDef) {
        ClassData classData = dex.readClassData(classDef);
        Map<String, ClassData.Method> result = new HashMap<>();
        for (ClassData.Method method : classData.allMethods()) {
            String name = dex.strings().get(
                    dex.methodIds().get(method.getMethodIndex()).getNameIndex());
            result.put(name, method);
        }
        return result;
    }

    @Test
    public void extractAllMethodsShouldStubConstructorsAndInterfaceMethods() throws Exception {
        byte[] originalData = buildTestDex();
        File inputDex = temporaryFolder.newFile("classes.dex");
        File outputDex = temporaryFolder.newFile("classes_extracted.dex");
        Files.write(inputDex.toPath(), originalData);

        byte[] key = new byte[32];
        for (int i = 0; i < key.length; i++) {
            key[i] = (byte) i;
        }
        ShellConfig.getInstance().setJunkClassName(null);
        ShellConfig.getInstance().setInsnsCryptKey(key);

        List<Instruction> instructions = DexUtils.extractAllMethods(
                inputDex, outputDex, "testpkg", false);
        Assert.assertEquals(5, instructions.size());

        Map<Integer, Instruction> instructionsByIndex = new HashMap<>();
        for (Instruction instruction : instructions) {
            instructionsByIndex.put(instruction.getMethodIndex(), instruction);
        }

        Dex originalDex = new Dex(originalData);
        ClassDef originalClassDef = findClassDef(originalDex, "Ltest/ConstructorStub;");
        Map<String, ClassData.Method> originalMethods =
                methodsByName(originalDex, originalClassDef);
        Map<Integer, ClassDataUtils.MethodSlot> originalSlots =
                ClassDataUtils.findMethods(originalData, originalClassDef.getClassDataOffset());

        ClassDef originalInterfaceDef = findClassDef(originalDex, "Ltest/TestInterface;");
        Map<String, ClassData.Method> originalInterfaceMethods =
                methodsByName(originalDex, originalInterfaceDef);
        Map<Integer, ClassDataUtils.MethodSlot> originalInterfaceSlots =
                ClassDataUtils.findMethods(originalData, originalInterfaceDef.getClassDataOffset());

        byte[] extractedData = Files.readAllBytes(outputDex.toPath());
        Dex extractedDex = new Dex(extractedData);
        ClassDef extractedClassDef = findClassDef(extractedDex, "Ltest/ConstructorStub;");
        Map<String, ClassData.Method> extractedMethods =
                methodsByName(extractedDex, extractedClassDef);
        Map<Integer, ClassDataUtils.MethodSlot> extractedSlots =
                ClassDataUtils.findMethods(extractedData, extractedClassDef.getClassDataOffset());

        ClassDef extractedInterfaceDef = findClassDef(extractedDex, "Ltest/TestInterface;");
        Map<Integer, ClassDataUtils.MethodSlot> extractedInterfaceSlots =
                ClassDataUtils.findMethods(extractedData, extractedInterfaceDef.getClassDataOffset());

        for (String stubbedName : new String[]{"<init>", "<clinit>"}) {
            assertStubbedMethod(stubbedName, originalMethods, originalSlots,
                    extractedSlots, originalData, extractedData, key, instructionsByIndex);
        }
        for (String stubbedName : new String[]{"defaultMethod", "interfaceStaticMethod"}) {
            assertStubbedMethod(stubbedName, originalInterfaceMethods, originalInterfaceSlots,
                    extractedInterfaceSlots, originalData, extractedData, key, instructionsByIndex);
        }

        // Abstract interface methods have no code and are left untouched.
        ClassData.Method originalAbstract = originalInterfaceMethods.get("abstractMethod");
        Assert.assertNotNull(originalAbstract);
        ClassDataUtils.MethodSlot abstractSlot =
                extractedInterfaceSlots.get(originalAbstract.getMethodIndex());
        Assert.assertEquals(0, abstractSlot.getCodeOff());
        Assert.assertEquals(0, abstractSlot.getAccessFlags() & ClassDataUtils.ACC_NATIVE);
        Assert.assertNull(instructionsByIndex.get(originalAbstract.getMethodIndex()));

        ClassData.Method originalNormal = originalMethods.get("normalMethod");
        Assert.assertNotNull(originalNormal);
        int normalIndex = originalNormal.getMethodIndex();
        ClassDataUtils.MethodSlot originalNormalSlot = originalSlots.get(normalIndex);
        ClassDataUtils.MethodSlot extractedNormalSlot = extractedSlots.get(normalIndex);

        // Normal methods are still marked native with code_off cleared.
        Assert.assertNotEquals(0, extractedNormalSlot.getAccessFlags() & ClassDataUtils.ACC_NATIVE);
        Assert.assertEquals(0, extractedNormalSlot.getCodeOff());

        byte[] originalNormalInsns = insnsBytes(originalData, originalNormalSlot.getCodeOff());
        byte[] extractedNormalInsns = insnsBytes(extractedData, originalNormalSlot.getCodeOff());
        Assert.assertArrayEquals(
                CryptoUtils.rc4Crypt(CryptoUtils.buildInsnsRc4Key(key, normalIndex), originalNormalInsns),
                extractedNormalInsns);
        Instruction normalInstruction = instructionsByIndex.get(normalIndex);
        Assert.assertNotNull(normalInstruction);
        Assert.assertNull(normalInstruction.getEncryptedInsns());

        // The default interface method is concrete (public, not abstract) in the input dex.
        ClassData.Method originalDefault = originalInterfaceMethods.get("defaultMethod");
        Assert.assertNotNull(originalDefault);
        Assert.assertEquals(Modifier.PUBLIC, originalInterfaceSlots.get(
                originalDefault.getMethodIndex()).getAccessFlags());
    }

    private static void assertStubbedMethod(String methodName,
                                            Map<String, ClassData.Method> originalMethods,
                                            Map<Integer, ClassDataUtils.MethodSlot> originalSlots,
                                            Map<Integer, ClassDataUtils.MethodSlot> extractedSlots,
                                            byte[] originalData,
                                            byte[] extractedData,
                                            byte[] key,
                                            Map<Integer, Instruction> instructionsByIndex) {
        ClassData.Method originalMethod = originalMethods.get(methodName);
        Assert.assertNotNull(originalMethod);
        int methodIndex = originalMethod.getMethodIndex();
        ClassDataUtils.MethodSlot originalSlot = originalSlots.get(methodIndex);
        ClassDataUtils.MethodSlot extractedSlot = extractedSlots.get(methodIndex);
        Assert.assertNotNull(originalSlot);
        Assert.assertNotNull(extractedSlot);

        // The entry stays non-native and keeps its original code_off.
        Assert.assertEquals(0, extractedSlot.getAccessFlags() & ClassDataUtils.ACC_NATIVE);
        Assert.assertEquals(originalSlot.getAccessFlags(), extractedSlot.getAccessFlags());
        Assert.assertEquals(originalSlot.getCodeOff(), extractedSlot.getCodeOff());

        // The dex insns are replaced with nop.
        byte[] originalInsns = insnsBytes(originalData, originalSlot.getCodeOff());
        byte[] extractedInsns = insnsBytes(extractedData, extractedSlot.getCodeOff());
        Assert.assertEquals(originalInsns.length, extractedInsns.length);
        Assert.assertArrayEquals(new byte[originalInsns.length], extractedInsns);

        // The encrypted original insns are carried in metadata.
        Instruction instruction = instructionsByIndex.get(methodIndex);
        Assert.assertNotNull(instruction);
        Assert.assertNotNull(instruction.getEncryptedInsns());
        Assert.assertEquals(originalInsns.length, instruction.getInsnsSize());
        Assert.assertArrayEquals(originalInsns, CryptoUtils.rc4Crypt(
                CryptoUtils.buildInsnsRc4Key(key, methodIndex),
                instruction.getEncryptedInsns()));
    }
}
