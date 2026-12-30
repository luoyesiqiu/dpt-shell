package com.luoye.dpt;

import com.luoye.dpt.util.StringUtils;

import org.junit.Assert;
import org.junit.Test;

public class StringUtilsTest {

    @Test
    public void testFormatByteSize() {
        Assert.assertEquals("0 B", StringUtils.formatByteSize(0));
        Assert.assertEquals("512 B", StringUtils.formatByteSize(512));
        Assert.assertEquals("1024 B", StringUtils.formatByteSize(1024));
        Assert.assertEquals("1.00 KB", StringUtils.formatByteSize(1025));
        Assert.assertEquals("1.50 KB", StringUtils.formatByteSize(1536));
        Assert.assertEquals("1.00 MB", StringUtils.formatByteSize(1024L * 1024));
        Assert.assertEquals("1.50 GB", StringUtils.formatByteSize(1024L * 1024 * 1024 * 3 / 2));
        Assert.assertEquals("2.00 TB", StringUtils.formatByteSize(1024L * 1024 * 1024 * 1024 * 2));
    }
}
