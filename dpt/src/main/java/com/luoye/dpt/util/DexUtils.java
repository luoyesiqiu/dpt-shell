package com.luoye.dpt.util;

import com.android.dex.ClassData;
import com.android.dex.ClassDef;
import com.android.dex.Code;
import com.android.dex.Dex;
import com.android.dex.DexException;
import com.android.dx.command.dexer.DxContext;
import com.android.dx.merge.CollisionPolicy;
import com.android.dx.merge.DexMerger;
import com.android.tools.smali.dexlib2.DexFileFactory;
import com.android.tools.smali.dexlib2.Opcodes;
import com.android.tools.smali.dexlib2.dexbacked.DexBackedDexFile;
import com.android.tools.smali.dexlib2.iface.DexFile;
import com.android.tools.smali.dexlib2.immutable.*;
import com.android.tools.smali.dexlib2.rewriter.DexRewriter;
import com.android.tools.smali.dexlib2.rewriter.Rewriter;
import com.android.tools.smali.dexlib2.rewriter.RewriterModule;
import com.android.tools.smali.dexlib2.rewriter.Rewriters;
import com.android.tools.smali.dexlib2.rewriter.TypeRewriter;
import com.luoye.dpt.config.ProtectRules;
import com.luoye.dpt.config.ShellConfig;
import com.luoye.dpt.dex.ReflectionClinitInjector;
import com.luoye.dpt.model.Instruction;

import org.apache.commons.lang3.tuple.ImmutablePair;
import org.apache.commons.lang3.tuple.Pair;

import org.json.JSONArray;
import org.json.JSONObject;

import java.io.File;
import java.io.IOException;
import java.io.OutputStream;
import java.io.RandomAccessFile;
import java.nio.ByteBuffer;
import java.util.*;
import java.util.concurrent.atomic.AtomicInteger;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

/**
 * @author luoyesiqiu
 */
public class DexUtils {
    private static final OutputStream NOOP_OUTPUT_STREAM = new OutputStream() {
        @Override
        public void write(int b) {
        }

        @Override
        public void write(byte[] b, int off, int len) {
        }
    };

    /**
     * Classes with these prefixes must be kept in place: with -K(keep-classes) they are
     * never moved to the separate keep dex. Moving them would change their dex membership
     * and break ART's cross-dex linking of interface default methods (e.g. in Compose),
     * causing IncompatibleClassChangeError at launch. They stay in the dex they came from,
     * so that dex can still be split for the remaining classes.
     */
    private static final String[] KEEP_IN_PLACE_PREFIXES = {
            "Landroidx/compose/",
    };

    private static boolean keepInPlace(String type) {
        if (type == null) {
            return false;
        }
        for (String prefix : KEEP_IN_PLACE_PREFIXES) {
            if (type.startsWith(prefix)) {
                return true;
            }
        }
        return false;
    }

    /**
     * Whether the class must stay in the dex it was loaded from. Exposed so the
     * clinit injector can skip these types as well.
     */
    public static boolean isKeepInPlace(String type) {
        return keepInPlace(type);
    }

    /**
     * Inject reflection-based JniBridge.clinit calls into eligible static initializers.
     * Helper methods are generated via dexlib2 and spread across different classes.
     */
    public static void injectInvokeMethod(String inputDex, String outputDex, String jniClass) throws IOException {
        ReflectionClinitInjector.inject(inputDex, outputDex, jniClass, null);
    }

    /**
     * Same as {@link #injectInvokeMethod(String, String, String)}, but types matched by
     * {@code skipType} are left untouched. Keep-in-place (Compose) classes and, with
     * keep-classes, classes matched by the protect rules use this: their method bodies
     * are not extracted, and they may load before the shell is ready, when the injected
     * call that resolves JniBridge would fail.
     */
    public static void injectInvokeMethod(String inputDex, String outputDex, String jniClass,
                                          java.util.function.Predicate<String> skipType) throws IOException {
        ReflectionClinitInjector.inject(inputDex, outputDex, jniClass, skipType);
    }

    /**
     * split dex file
     * @param originDex The dex file will be split
     * @param keepDex The dex file will keep in apk
     * @param splitDex The dex file will be extract
     */
    public static Pair<Integer,Integer> splitDex(File originDex, File keepDex, File splitDex) throws IOException {

        AtomicInteger totalClassesCount = new AtomicInteger();
        AtomicInteger keepClassesCount = new AtomicInteger();
        ProtectRules protectRules = ProtectRules.getInstance();

        DexBackedDexFile dexBackedDexFile = DexFileFactory.loadDexFile(originDex, Opcodes.getDefault());

        DexRewriter keepRewriter = new DexRewriter(new RewriterModule() {
            @Override
            public Rewriter<DexFile> getDexFileRewriter(Rewriters rewriters) {
                return value -> {
                    Set<? extends com.android.tools.smali.dexlib2.iface.ClassDef> classes = value.getClasses();
                    totalClassesCount.set(classes.size());
                    Set<com.android.tools.smali.dexlib2.iface.ClassDef> newClasses = new HashSet<>();
                    for (com.android.tools.smali.dexlib2.iface.ClassDef aClass : classes) {
                        // Match rules, but keep-in-place classes (e.g. Compose) are never moved:
                        // relocating them would change their dex membership and break ART's
                        // cross-dex linking of interface default methods.
                        if (protectRules.matchRules(aClass.getType()) && !keepInPlace(aClass.getType())) {
                            newClasses.add(aClass);
                            keepClassesCount.getAndIncrement();
                        }
                    }
                    return new ImmutableDexFile(value.getOpcodes(), newClasses);
                };
            }
        });

        DexFile keepDexFile = keepRewriter.getDexFileRewriter().rewrite(dexBackedDexFile);
        if (keepClassesCount.get() > 0) {
            DexFileFactory.writeDexFile(keepDex.getAbsolutePath(), keepDexFile);
        }
        else {
            // Nothing matched the keep rules: do not emit an empty keep dex. An empty dex
            // would still be added back into the package by addKeepDexes().
            LogUtils.debug("no class kept for %s, skip keep dex", originDex.getName());
        }

        DexRewriter splitRewriter = new DexRewriter(new RewriterModule() {
            @Override
            public Rewriter<DexFile> getDexFileRewriter(Rewriters rewriters) {
                return value -> {
                    Set<? extends com.android.tools.smali.dexlib2.iface.ClassDef> classes = value.getClasses();
                    Set<com.android.tools.smali.dexlib2.iface.ClassDef> newClasses = new HashSet<>();
                    for (com.android.tools.smali.dexlib2.iface.ClassDef aClass : classes) {
                        // Everything that is not moved to the keep dex stays here, including
                        // keep-in-place (Compose) classes.
                        if (!(protectRules.matchRules(aClass.getType()) && !keepInPlace(aClass.getType()))) {
                            newClasses.add(aClass);
                        }
                    }
                    return new ImmutableDexFile(value.getOpcodes(), newClasses);
                };
            }
        });
        DexFile splitDexFile = splitRewriter.getDexFileRewriter().rewrite(dexBackedDexFile);
        DexFileFactory.writeDexFile(splitDex.getAbsolutePath(), splitDexFile);

        return new ImmutablePair<>(keepClassesCount.get(), totalClassesCount.get());
    }

    private static Map<Integer, Integer> saveCodeOffAppear(Dex dex) {
        Map<Integer, Integer> codeOffAppearMap = new HashMap<>();
        Iterable<ClassDef> classDefs = dex.classDefs();

        for (ClassDef classDef : classDefs) {
            int classDataOffset = classDef.getClassDataOffset();
            if(classDataOffset == 0) {
                continue;
            }

            ClassData classData = dex.readClassData(classDef);
            ClassData.Method[] methods = classData.allMethods();
            for (ClassData.Method method : methods) {
                if (method.getCodeOffset() != 0) {
                    codeOffAppearMap.merge(method.getCodeOffset(), 1, Integer::sum);
                }
            }
        }

        return codeOffAppearMap;
    }

    public static void renamePackageName(File dexFilePath, File newDexFilePath, String slashShellPackageName) throws IOException {

        DexBackedDexFile dexBackedDexFile = DexFileFactory.loadDexFile(dexFilePath, Opcodes.getDefault());

        LogUtils.debug("Rename shell package name to: " + slashShellPackageName);
        DexRewriter dexMethodRewriter = new DexRewriter(new RewriterModule() {
            @Override
            public Rewriter<String> getTypeRewriter(Rewriters rewriters) {
                return new TypeRewriter() {
                    @Override
                    public String rewrite(String value) {
                        int index = value.lastIndexOf("/");
                        String className = value.substring(index + 1, value.length() - 1);
                        if(value.startsWith("Lcom/luoyesiqiu") || value.startsWith("Lcom/luoye")) {
                            return String.format(Locale.US, "L%s/%s;", slashShellPackageName, className);
                        }
                        return value;
                    }
                };
            }

        });

        DexFile dexFile = dexMethodRewriter.getDexFileRewriter().rewrite(dexBackedDexFile);
        DexFileFactory.writeDexFile(newDexFilePath.getAbsolutePath(), dexFile);
    }

    private static int getCodeOffAppearCount(Map<Integer, Integer> codeOffAppearMap, int codeOff) {
        Integer appearCount = codeOffAppearMap.get(codeOff);
        return appearCount != null ? appearCount : 0;
    }

    /**
     * Get dex file number
     * ex：classes2.dex return 1
     */
    public static int getDexNumber(String dexName) {
        Pattern pattern = Pattern.compile("classes(\\d*)\\.dex$");
        Matcher matcher = pattern.matcher(dexName);
        if(matcher.find()) {
            String dexNo = matcher.group(1);
            return (dexNo == null || dexNo.isEmpty()) ? 0 : Integer.parseInt(dexNo) - 1;
        }
        else{
            return  -1;
        }
    }

    /**
     * Extract all methods code
     * @param dexFile dex input path
     * @param outDexFile dex output path
     * @return insns list
     */
    public static List<Instruction> extractAllMethods(File dexFile,
                                                      File outDexFile,
                                                      String packageName,
                                                      boolean dumpCode) {
        List<Instruction> instructionList = new ArrayList<>();
        Dex dex = null;
        RandomAccessFile randomAccessFile = null;
        byte[] dexData = IoUtils.readFile(dexFile.getAbsolutePath());
        IoUtils.writeFile(outDexFile.getAbsolutePath(),dexData);
        JSONArray dumpJSON = new JSONArray();
        try {
            dex = new Dex(dexFile);
            randomAccessFile = new RandomAccessFile(outDexFile, "rw");
            Iterable<ClassDef> classDefs = dex.classDefs();

            Map<Integer, Integer> codeOffAppearMap = saveCodeOffAppear(dex);

            String junkClassName = ShellConfig.getInstance().getJunkClassName();

            for (ClassDef classDef : classDefs) {
                // Skip exclude classes name
                if(ProtectRules.getInstance().matchRules(classDef.toString())) {
                    continue;
                }

                // Skip junk code classes so their method bodies stay intact.
                if(junkClassName != null && !junkClassName.isEmpty()
                        && classDef.toString().contains(junkClassName)) {
                    continue;
                }

                if(classDef.getClassDataOffset() == 0) {
                    LogUtils.noisy("class '%s' data offset is zero", classDef.toString());
                    continue;
                }

                JSONObject classJSONObject = new JSONObject();
                JSONArray classJSONArray = new JSONArray();
                ClassData classData = dex.readClassData(classDef);
                Map<Integer, ClassDataUtils.MethodSlot> methodSlots =
                        ClassDataUtils.findMethods(dexData, classDef.getClassDataOffset());

                String className = dex.typeNames().get(classDef.getTypeIndex());
                String humanizeTypeName = TypeUtils.getHumanizeTypeName(className);

                ClassData.Method[] methods = classData.allMethods();
                for (ClassData.Method method : methods) {
                    if(getCodeOffAppearCount(codeOffAppearMap, method.getCodeOffset()) > 1) {
                        LogUtils.noisy("codeoff 0x%x appear many times", method.getCodeOffset());
                        continue;
                    }

                    String methodName = dex.strings().get(
                            dex.methodIds().get(method.getMethodIndex()).getNameIndex());
                    // Constructors and interface methods must keep code; their
                    // entries stay untouched and their insns are replaced with nop.
                    boolean keepCode = ClassDataUtils.mustKeepCode(
                            methodName, classDef.getAccessFlags());

                    ClassDataUtils.MethodSlot slot = methodSlots.get(method.getMethodIndex());
                    if (method.getCodeOffset() != 0 && slot == null) {
                        throw new DexException("cannot find method slot for method " + method.getMethodIndex());
                    }
                    if (!keepCode && slot != null && method.getCodeOffset() != 0) {
                        int nativeFlags = slot.getAccessFlags() | ClassDataUtils.ACC_NATIVE;
                        if (!ClassDataUtils.canEncodeMethodEntry(slot.getMethodIdxDiff(), nativeFlags, 0,
                                slot.getEntryLength())) {
                            LogUtils.noisy("method entry is too short to mark native, methodIndex = %d",
                                    method.getMethodIndex());
                            continue;
                        }
                    }

                    Instruction instruction = extractMethod(dex, randomAccessFile, classDef, method, keepCode);
                    if(instruction != null) {
                        instructionList.add(instruction);
                        putToJSON(classJSONArray, instruction);

                        if (!keepCode) {
                            int nativeFlags = slot.getAccessFlags() | ClassDataUtils.ACC_NATIVE;
                            byte[] nativeEntry = ClassDataUtils.encodeMethodEntry(
                                    slot.getMethodIdxDiff(), nativeFlags, 0, slot.getEntryLength());
                            randomAccessFile.seek(slot.getEntryOffset());
                            randomAccessFile.write(nativeEntry);
                        }
                    }
                }

                classJSONObject.put(humanizeTypeName,classJSONArray);
                dumpJSON.put(classJSONObject);
            }
        }
        catch (Exception e){
            LogUtils.error("extract methods failed for %s: %s", dexFile.getName(), e.getMessage());
        }
        finally {
            IoUtils.close(randomAccessFile);
            if(dumpCode) {
                dumpJSON(packageName,dexFile, dumpJSON);
            }
        }

        return instructionList;
    }

    private static void dumpJSON(String packageName, File originFile, JSONArray array){
        File pkg = new File(packageName);
        if(!pkg.exists()){
            pkg.mkdirs();
        }
        File writePath = new File(pkg.getAbsolutePath(),originFile.getName() + ".json");
        LogUtils.info("dump json to path: %s",writePath.getParentFile().getName() + File.separator + writePath.getName());

        IoUtils.writeFile(writePath.getAbsolutePath(),array.toString(1).getBytes());
    }

    private static void putToJSON(JSONArray array,Instruction instruction){
        JSONObject jsonObject = new JSONObject();
        jsonObject.put("methodId",instruction.getMethodIndex());
        jsonObject.put("codeOff",instruction.getCodeOff());
        array.put(jsonObject);
    }

    /**
     * Extract a method code
     * @param dex dex struct
     * @param outRandomAccessFile out file
     * @param method will extract method
     * @return metadata with the method id and original code_off
     */
    private static Instruction extractMethod(Dex dex,
                                             RandomAccessFile outRandomAccessFile,
                                             ClassDef classDef,
                                             ClassData.Method method,
                                             boolean keepCode) throws Exception {

        String returnTypeName = dex.typeNames().get(dex.protoIds().get(dex.methodIds().get(method.getMethodIndex()).getProtoIndex()).getReturnTypeIndex());
        String methodName = dex.strings().get(dex.methodIds().get(method.getMethodIndex()).getNameIndex());
        String className = dex.typeNames().get(classDef.getTypeIndex());
        //native function or abstract function
        if(method.getCodeOffset() == 0){
            LogUtils.noisy("method code offset is zero,name =  %s.%s , returnType = %s",
                    TypeUtils.getHumanizeTypeName(className),
                    methodName,
                    TypeUtils.getHumanizeTypeName(returnTypeName));
            return null;
        }
        // CodeItem size = registers_size + ins_size + outs_size + tries_size + debug_info_off + insns_size = 16
        int codeOff = method.getCodeOffset();
        int insnsOffset = codeOff + 16;
        Code code = dex.readCode(method);
        //Fault-tolerant handling
        if(code.getInstructions().length == 0){
            LogUtils.noisy("method has no code,name =  %s.%s , returnType = %s",
                    TypeUtils.getHumanizeTypeName(className),
                    methodName,
                    TypeUtils.getHumanizeTypeName(returnTypeName));
            return null;
        }
        int insnsSize = code.getInstructions().length * 2;
        byte[] byteCode = new byte[insnsSize];
        outRandomAccessFile.seek(insnsOffset);
        outRandomAccessFile.readFully(byteCode);

        byte[] aesKey = ShellConfig.getInstance().getInsnsCryptKey();
        byte[] rc4Key = CryptoUtils.buildInsnsRc4Key(aesKey, method.getMethodIndex());
        byte[] encrypted = CryptoUtils.rc4Crypt(rc4Key, byteCode);
        if (encrypted == null || encrypted.length != byteCode.length) {
            throw new IllegalStateException("rc4 encrypt insns failed");
        }
        Instruction instruction = new Instruction();
        //Here, MethodIndex corresponds to the index of the method_ids area
        instruction.setMethodIndex(method.getMethodIndex());
        instruction.setCodeOff(codeOff);
        instruction.setInsnsSize(insnsSize);

        outRandomAccessFile.seek(insnsOffset);
        if (keepCode) {
            // Constructors and interface methods must not be marked native, so
            // keep the entry intact, store the encrypted insns in metadata, and
            // fill the dex code item with nop. The runtime restores the
            // original insns in patchClass.
            instruction.setEncryptedInsns(encrypted);
            outRandomAccessFile.write(new byte[insnsSize]);
        } else {
            // The encrypted insns stay at their original location in the dex.
            outRandomAccessFile.write(encrypted);
        }
        return instruction;
    }

    /**
     * Write dex hashes
     */
    public static void writeHashes(File oldDexFile, File newDexFile){
        byte[] dexData = IoUtils.readFile(oldDexFile.getAbsolutePath());

        Dex dex = null;
        try {
            dex = new Dex(dexData);
            dex.writeHashes();
            dex.writeTo(newDexFile);
        }
        catch (Exception e){
            throw new DexException("Cannot write dex hashes");
        }
    }

    public static String getDexSignature(File dexFile) {
        byte[] dexData = IoUtils.readFile(dexFile.getAbsolutePath());
        if(dexData.length <= 29) {
            return null;
        }
        byte[] signature = new byte[20];
        ByteBuffer.wrap(dexData).position(9).get(signature);
        return HexUtils.toHexString(signature);
    }

    /**
     * Merge {@code srcDexFile} into {@code dstDexFile} in place. Returns false if the
     * merge overflows the dex index limits (or fails for any other reason), so callers
     * can fall back to keeping the dexes separate.
     */
    public static boolean mergeDex(File dstDexFile, File srcDexFile) {
        try {
            Dex dstDex = new Dex(dstDexFile);
            Dex srcDex = new Dex(srcDexFile);
            DexMerger dexMerger = new DexMerger(
                    new Dex[]{dstDex, srcDex},
                    CollisionPolicy.KEEP_FIRST,
                    new DxContext(NOOP_OUTPUT_STREAM, NOOP_OUTPUT_STREAM));
            Dex mergedDex = dexMerger.merge();
            mergedDex.writeTo(dstDexFile);
            return true;
        }
        catch (Exception ignored) {
        }
        return false;
    }

}
