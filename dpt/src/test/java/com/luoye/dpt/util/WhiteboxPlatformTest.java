package com.luoye.dpt.util;

import org.junit.Assert;
import org.junit.Test;

public class WhiteboxPlatformTest {

    @Test
    public void resolveArchDirMapsJavaArchNames() {
        Assert.assertEquals("x86_64", WhiteboxCrypto.resolveArchDir("amd64"));
        Assert.assertEquals("x86_64", WhiteboxCrypto.resolveArchDir("x86_64"));
        Assert.assertEquals("x86_64", WhiteboxCrypto.resolveArchDir("x64"));
        Assert.assertEquals("x86_64", WhiteboxCrypto.resolveArchDir("X86-64"));
        Assert.assertEquals("x86", WhiteboxCrypto.resolveArchDir("x86"));
        Assert.assertEquals("x86", WhiteboxCrypto.resolveArchDir("i386"));
        Assert.assertEquals("x86", WhiteboxCrypto.resolveArchDir("i686"));
        Assert.assertEquals("x86", WhiteboxCrypto.resolveArchDir("ia32"));
        Assert.assertEquals("arm64", WhiteboxCrypto.resolveArchDir("aarch64"));
        Assert.assertEquals("arm64", WhiteboxCrypto.resolveArchDir("arm64"));
        Assert.assertEquals("arm", WhiteboxCrypto.resolveArchDir("arm"));
        Assert.assertEquals("arm", WhiteboxCrypto.resolveArchDir("armv7l"));
        Assert.assertEquals("arm", WhiteboxCrypto.resolveArchDir("armv8l"));
        Assert.assertEquals("arm", WhiteboxCrypto.resolveArchDir("armeabi-v7a"));
    }

    @Test
    public void resolveNativeLibNameMapsOsNames() {
        Assert.assertEquals("dpt_aes.dll", WhiteboxCrypto.resolveNativeLibName("Windows 11"));
        Assert.assertEquals("libdpt_aes.dylib", WhiteboxCrypto.resolveNativeLibName("Mac OS X"));
        Assert.assertEquals("libdpt_aes.so", WhiteboxCrypto.resolveNativeLibName("Linux"));
        Assert.assertEquals("libdpt_aes.so", WhiteboxCrypto.resolveNativeLibName("Android"));
    }

    @Test
    public void resolveOsDirMapsOsNames() {
        Assert.assertEquals("windows", WhiteboxCrypto.resolveOsDir("Windows 11", false));
        Assert.assertEquals("mac", WhiteboxCrypto.resolveOsDir("Mac OS X", false));
        Assert.assertEquals("linux", WhiteboxCrypto.resolveOsDir("Linux", false));
        Assert.assertEquals("android", WhiteboxCrypto.resolveOsDir("Linux", true));
        Assert.assertEquals("android", WhiteboxCrypto.resolveOsDir("Android", false));
    }

    @Test(expected = IllegalStateException.class)
    public void resolveArchDirRejectsUnsupportedArch() {
        WhiteboxCrypto.resolveArchDir("mips");
    }
}
