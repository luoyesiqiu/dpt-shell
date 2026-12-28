package com.luoye.dpt.util;

import static org.junit.Assert.assertEquals;
import static org.junit.Assert.assertFalse;
import static org.junit.Assert.assertTrue;
import static org.junit.Assert.fail;

import org.junit.After;
import org.junit.Before;
import org.junit.Rule;
import org.junit.Test;
import org.junit.rules.TemporaryFolder;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.zip.ZipEntry;
import java.util.zip.ZipOutputStream;

public class ZipUtilsTest {
    @Rule
    public TemporaryFolder tmp = new TemporaryFolder();

    private int savedMaxEntries;
    private long savedMaxEntryBytes;
    private long savedMaxTotalBytes;

    @Before
    public void saveLimits() {
        savedMaxEntries = ZipUtils.maxEntries;
        savedMaxEntryBytes = ZipUtils.maxEntryBytes;
        savedMaxTotalBytes = ZipUtils.maxTotalBytes;
    }

    @After
    public void restoreLimits() {
        ZipUtils.maxEntries = savedMaxEntries;
        ZipUtils.maxEntryBytes = savedMaxEntryBytes;
        ZipUtils.maxTotalBytes = savedMaxTotalBytes;
    }

    private File makeZip(String name, String[] entries, byte[][] contents) throws IOException {
        File zip = tmp.newFile(name);
        try (ZipOutputStream out = new ZipOutputStream(new FileOutputStream(zip))) {
            for (int i = 0; i < entries.length; i++) {
                out.putNextEntry(new ZipEntry(entries[i]));
                if (contents[i] != null) {
                    out.write(contents[i]);
                }
                out.closeEntry();
            }
        }
        return zip;
    }

    private File makeZip(String name, String entry, String content) throws IOException {
        return makeZip(name, new String[]{entry},
                new byte[][]{content.getBytes(StandardCharsets.UTF_8)});
    }

    private void assertUnZipRejected(File zip, File dest) throws IOException {
        try {
            ZipUtils.unZip(zip.getAbsolutePath(), dest.getAbsolutePath());
            fail("expected IOException for " + zip.getName());
        } catch (IOException expected) {
            // fail closed
        }
    }

    @Test
    public void normalEntriesExtract() throws Exception {
        File zip = makeZip("normal.zip",
                new String[]{"AndroidManifest.xml", "classes.dex", "res/layout/main.xml", "assets/"},
                new byte[][]{"manifest".getBytes(StandardCharsets.UTF_8),
                        "dex".getBytes(StandardCharsets.UTF_8),
                        "layout".getBytes(StandardCharsets.UTF_8), null});
        File dest = new File(tmp.getRoot(), "out");
        ZipUtils.unZip(zip.getAbsolutePath(), dest.getAbsolutePath());
        assertEquals("manifest", new String(Files.readAllBytes(
                dest.toPath().resolve("AndroidManifest.xml")), StandardCharsets.UTF_8));
        assertTrue(Files.isRegularFile(dest.toPath().resolve("res/layout/main.xml")));
        assertTrue(Files.isDirectory(dest.toPath().resolve("assets")));
    }

    @Test
    public void parentTraversalRejectedAndNothingWritten() throws Exception {
        File zip = makeZip("slip.zip",
                new String[]{"ok.txt", "../evil.txt"},
                new byte[][]{"ok".getBytes(StandardCharsets.UTF_8),
                        "evil".getBytes(StandardCharsets.UTF_8)});
        File dest = new File(tmp.getRoot(), "out");
        assertUnZipRejected(zip, dest);
        assertFalse(new File(tmp.getRoot(), "evil.txt").exists());
        // Preflight validation: even the good entry must not be extracted.
        assertFalse(new File(dest, "ok.txt").exists());
    }

    @Test
    public void nestedTraversalRejected() throws Exception {
        File zip = makeZip("nested.zip", "a/../../evil.txt", "evil");
        assertUnZipRejected(zip, new File(tmp.getRoot(), "out"));
        assertFalse(new File(tmp.getRoot(), "evil.txt").exists());
    }

    @Test
    public void absolutePathRejected() throws Exception {
        Path outside = tmp.getRoot().toPath().resolve("abs-evil.txt");
        File zip = makeZip("abs.zip", outside.toString(), "evil");
        assertUnZipRejected(zip, new File(tmp.getRoot(), "out"));
        assertFalse(Files.exists(outside));
    }

    @Test
    public void backslashTraversalRejected() throws Exception {
        File zip = makeZip("backslash.zip", "..\\..\\evil.txt", "evil");
        assertUnZipRejected(zip, new File(tmp.getRoot(), "out"));
        assertFalse(new File(tmp.getRoot(), "evil.txt").exists());
    }

    @Test
    public void windowsDrivePathRejected() throws Exception {
        File zip = makeZip("drive.zip", "C:\\evil.txt", "evil");
        assertUnZipRejected(zip, new File(tmp.getRoot(), "out"));
    }

    @Test
    public void destSymlinkNotFollowedOnClear() throws Exception {
        File victim = tmp.newFolder("victim");
        Path sentinel = victim.toPath().resolve("keep.txt");
        Files.write(sentinel, "keep".getBytes(StandardCharsets.UTF_8));
        Path destLink = tmp.getRoot().toPath().resolve("out-link");
        Files.createSymbolicLink(destLink, victim.toPath());
        File zip = makeZip("normal2.zip", "a.txt", "a");
        ZipUtils.unZip(zip.getAbsolutePath(), destLink.toString());
        assertEquals("keep", new String(Files.readAllBytes(sentinel), StandardCharsets.UTF_8));
        assertFalse(Files.isSymbolicLink(destLink));
        assertTrue(Files.isRegularFile(destLink.resolve("a.txt")));
    }

    @Test
    public void symlinkParentRejectedInExtractApk() throws Exception {
        File victim = tmp.newFolder("victim2");
        File dest = tmp.newFolder("out2");
        Files.createSymbolicLink(dest.toPath().resolve("link"), victim.toPath());
        File zip = makeZip("link.zip", "link/evil.txt", "evil");
        try {
            ZipUtils.extractAPK(zip.getAbsolutePath(), dest.getAbsolutePath());
            fail("expected IOException");
        } catch (IOException expected) {
            // fail closed
        }
        assertFalse(new File(victim, "evil.txt").exists());
    }

    @Test
    public void extractApkTraversalRejected() throws Exception {
        File zip = makeZip("slip2.zip", "../evil.txt", "evil");
        File dest = tmp.newFolder("out3");
        try {
            ZipUtils.extractAPK(zip.getAbsolutePath(), dest.getAbsolutePath());
            fail("expected IOException");
        } catch (IOException expected) {
            // fail closed
        }
        assertFalse(new File(tmp.getRoot(), "evil.txt").exists());
    }

    @Test
    public void extractFileTraversalRejectedAndNormalWorks() throws Exception {
        File zip = makeZip("single.zip",
                new String[]{"dir/a.txt", "../evil.txt"},
                new byte[][]{"a".getBytes(StandardCharsets.UTF_8),
                        "evil".getBytes(StandardCharsets.UTF_8)});
        File dest = tmp.newFolder("out4");
        ZipUtils.extractFile(zip.getAbsolutePath(), "dir/a.txt", dest.getAbsolutePath());
        assertEquals("a", new String(Files.readAllBytes(
                dest.toPath().resolve("dir/a.txt")), StandardCharsets.UTF_8));
        try {
            ZipUtils.extractFile(zip.getAbsolutePath(), "../evil.txt", dest.getAbsolutePath());
            fail("expected IOException");
        } catch (IOException expected) {
            // fail closed
        }
        assertFalse(new File(tmp.getRoot(), "evil.txt").exists());
    }

    @Test
    public void entryCountLimitRejected() throws Exception {
        ZipUtils.maxEntries = 2;
        File zip = makeZip("many.zip",
                new String[]{"a.txt", "b.txt", "c.txt"},
                new byte[][]{"a".getBytes(StandardCharsets.UTF_8),
                        "b".getBytes(StandardCharsets.UTF_8),
                        "c".getBytes(StandardCharsets.UTF_8)});
        assertUnZipRejected(zip, new File(tmp.getRoot(), "out"));
    }

    @Test
    public void totalBytesLimitRejected() throws Exception {
        ZipUtils.maxTotalBytes = 4;
        File zip = makeZip("big.zip", "a.txt", "12345678");
        assertUnZipRejected(zip, new File(tmp.getRoot(), "out"));
    }

    @Test
    public void entryBytesLimitRejected() throws Exception {
        ZipUtils.maxEntryBytes = 4;
        File zip = makeZip("big2.zip", "a.txt", "12345678");
        assertUnZipRejected(zip, new File(tmp.getRoot(), "out"));
    }

    @Test
    public void compressionRatioBombRejected() throws Exception {
        byte[] zeros = new byte[11 * 1024 * 1024];
        File zip = makeZip("bomb.zip", new String[]{"zeros.bin"}, new byte[][]{zeros});
        assertUnZipRejected(zip, new File(tmp.getRoot(), "out"));
        assertFalse(new File(tmp.getRoot(), "out/zeros.bin").exists());
    }
}
