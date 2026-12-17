package com.luoye.dpt.util;

import com.luoye.dpt.config.Const;
import com.luoye.dpt.model.Instruction;
import com.luoye.dpt.proto.CodeItemsProto.CodeItemStore;
import com.luoye.dpt.proto.CodeItemsProto.DexCode;
import com.luoye.dpt.proto.CodeItemsProto.MethodCode;

import java.io.FileOutputStream;
import java.io.IOException;
import java.util.ArrayList;
import java.util.List;
import java.util.Map;
import java.util.TreeMap;

/**
 * Serializes the protected method metadata (method_id -> code_off) as protobuf.
 * The schema is defined in src/main/proto/code_items.proto.
 *
 * @author luoyesiqiu
 */
public class MultiDexCodeUtils {

    public static CodeItemStore makeMultiDexCode(Map<Integer, List<Instruction>> multiDexInsns) {
        CodeItemStore.Builder store = CodeItemStore.newBuilder()
                .setVersion(Const.MULTI_DEX_CODE_VERSION);

        // Keep the output deterministic regardless of worker thread completion order.
        Map<Integer, List<Instruction>> sorted = new TreeMap<>(multiDexInsns);
        for (Map.Entry<Integer, List<Instruction>> entry : sorted.entrySet()) {
            List<Instruction> insns = entry.getValue();
            if (insns == null) {
                continue;
            }
            DexCode.Builder dexCode = DexCode.newBuilder()
                    .setDexNo(entry.getKey());
            for (Instruction ins : insns) {
                dexCode.addMethods(MethodCode.newBuilder()
                        .setMethodId(ins.getMethodIndex())
                        .setCodeOff(ins.getCodeOff())
                        .build());
            }
            store.addDexes(dexCode.build());
        }
        return store.build();
    }

    public static Map<Integer, List<Instruction>> parseMultiDexCode(byte[] data) throws IOException {
        CodeItemStore store = CodeItemStore.parseFrom(data);
        Map<Integer, List<Instruction>> result = new TreeMap<>();
        for (DexCode dexCode : store.getDexesList()) {
            List<Instruction> instructions = new ArrayList<>(dexCode.getMethodsCount());
            for (MethodCode method : dexCode.getMethodsList()) {
                Instruction instruction = new Instruction();
                instruction.setMethodIndex(method.getMethodId());
                instruction.setCodeOff(method.getCodeOff());
                instructions.add(instruction);
            }
            result.put(dexCode.getDexNo(), instructions);
        }
        return result;
    }

    /**
     * Write MultiDexCode protobuf payload to file
     */
    public static void writeMultiDexCode(String out, Map<Integer, List<Instruction>> multiDexInsns) {
        CodeItemStore store = makeMultiDexCode(multiDexInsns);
        if (store.getDexesCount() == 0) {
            return;
        }
        try (FileOutputStream outputStream = new FileOutputStream(out)) {
            store.writeTo(outputStream);
        } catch (IOException e) {
            e.printStackTrace();
        }
    }
}
