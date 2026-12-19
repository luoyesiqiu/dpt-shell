package com.luoye.dpt.model;

/**
 * Metadata of a protected method. The insns are stored encrypted in place
 * inside the dex, only the method id and original code_item offset are kept.
 *
 * @author luoyesiqiu
 */
public class Instruction {

    public int getMethodIndex() {
        return methodIndex;
    }

    public void setMethodIndex(int methodIndex) {
        this.methodIndex = methodIndex;
    }

    public int getCodeOff() {
        return codeOff;
    }

    public void setCodeOff(int codeOff) {
        this.codeOff = codeOff;
    }

    public int getInsnsSize() {
        return insnsSize;
    }

    public void setInsnsSize(int insnsSize) {
        this.insnsSize = insnsSize;
    }

    @Override
    public String toString() {
        return "Instruction{" +
                "methodIndex=" + methodIndex +
                ", codeOff=" + codeOff +
                '}';
    }

    //Corresponding method_idx in dex
    private int methodIndex;
    //Original code_item offset in dex
    private int codeOff;
    //Encrypted insns size in bytes
    private int insnsSize;
}
