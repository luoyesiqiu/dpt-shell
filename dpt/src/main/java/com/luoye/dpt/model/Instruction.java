package com.luoye.dpt.model;

/**
 * Metadata of a protected method. For normal methods the insns are stored
 * encrypted in place inside the dex; constructors and interface methods cannot
 * be marked native, so their dex insns are replaced with nop and the encrypted
 * original insns are carried in this metadata instead.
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

    public byte[] getEncryptedInsns() {
        return encryptedInsns;
    }

    public void setEncryptedInsns(byte[] encryptedInsns) {
        this.encryptedInsns = encryptedInsns;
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
    //Encrypted original insns for constructors and interface methods whose dex insns are nop
    private byte[] encryptedInsns;
}
