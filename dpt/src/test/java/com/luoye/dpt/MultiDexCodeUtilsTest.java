package com.luoye.dpt;

import com.luoye.dpt.config.Const;
import com.luoye.dpt.model.Instruction;
import com.luoye.dpt.proto.CodeItemsProto.CodeItemStore;
import com.luoye.dpt.proto.CodeItemsProto.DexCode;
import com.luoye.dpt.proto.CodeItemsProto.MethodCode;
import com.luoye.dpt.util.MultiDexCodeUtils;

import org.junit.Assert;
import org.junit.Test;

import java.util.ArrayList;
import java.util.Arrays;
import java.util.HashMap;
import java.util.List;
import java.util.Map;

/**
 * Tests protobuf serialization of the protected method metadata.
 */
public class MultiDexCodeUtilsTest {

    @Test
    public void testMakeAndParseRoundTrip() throws Exception {
        Map<Integer, List<Instruction>> input = new HashMap<>();
        input.put(1, Arrays.asList(instruction(7, 0x2000), instruction(0, 0x100)));
        input.put(0, Arrays.asList(instruction(3, 0x1234)));

        CodeItemStore store = MultiDexCodeUtils.makeMultiDexCode(input);
        Assert.assertEquals(Const.MULTI_DEX_CODE_VERSION, store.getVersion());
        Assert.assertEquals(2, store.getDexesCount());
        // Dexes are sorted by dex number for deterministic output.
        Assert.assertEquals(0, store.getDexes(0).getDexNo());
        Assert.assertEquals(1, store.getDexes(1).getDexNo());

        byte[] data = store.toByteArray();
        Map<Integer, List<Instruction>> parsed = MultiDexCodeUtils.parseMultiDexCode(data);

        Assert.assertEquals(2, parsed.size());
        List<Instruction> dex0 = parsed.get(0);
        Assert.assertEquals(1, dex0.size());
        Assert.assertEquals(3, dex0.get(0).getMethodIndex());
        Assert.assertEquals(0x1234, dex0.get(0).getCodeOff());

        List<Instruction> dex1 = parsed.get(1);
        Assert.assertEquals(2, dex1.size());
        Assert.assertEquals(7, dex1.get(0).getMethodIndex());
        Assert.assertEquals(0x2000, dex1.get(0).getCodeOff());
        Assert.assertEquals(0, dex1.get(1).getMethodIndex());
        Assert.assertEquals(0x100, dex1.get(1).getCodeOff());
    }

    @Test
    public void testProtoFields() {
        Map<Integer, List<Instruction>> input = new HashMap<>();
        input.put(2, new ArrayList<>(Arrays.asList(instruction(42, 0x3000))));

        CodeItemStore store = MultiDexCodeUtils.makeMultiDexCode(input);
        DexCode dexCode = store.getDexes(0);
        Assert.assertEquals(2, dexCode.getDexNo());
        Assert.assertEquals(1, dexCode.getMethodsCount());
        MethodCode method = dexCode.getMethods(0);
        Assert.assertEquals(42, method.getMethodId());
        Assert.assertEquals(0x3000, method.getCodeOff());
    }

    private static Instruction instruction(int methodIndex, int codeOff) {
        Instruction instruction = new Instruction();
        instruction.setMethodIndex(methodIndex);
        instruction.setCodeOff(codeOff);
        return instruction;
    }
}
