package com.luoye.dpt;

import com.luoye.dpt.util.StringUtils;

import org.junit.Assert;
import org.junit.Test;

public class StringUtilsTest {

    @Test
    public void testFormatByteSize() {
        Assert.assertEquals("0 b", StringUtils.formatByteSize(0));
        Assert.assertEquals("512 b", StringUtils.formatByteSize(512));
        Assert.assertEquals("1024 b", StringUtils.formatByteSize(1024));
        Assert.assertEquals("1.00 kb", StringUtils.formatByteSize(1025));
        Assert.assertEquals("1.50 kb", StringUtils.formatByteSize(1536));
        Assert.assertEquals("1.00 mb", StringUtils.formatByteSize(1024L * 1024));
        Assert.assertEquals("1.50 gb", StringUtils.formatByteSize(1024L * 1024 * 1024 * 3 / 2));
        Assert.assertEquals("2.00 tb", StringUtils.formatByteSize(1024L * 1024 * 1024 * 1024 * 2));
    }
}
