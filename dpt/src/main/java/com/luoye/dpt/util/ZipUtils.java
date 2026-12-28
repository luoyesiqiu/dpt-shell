package com.luoye.dpt.util;

import com.luoye.dpt.config.Const;

import net.lingala.zip4j.ZipFile;
import net.lingala.zip4j.exception.ZipException;
import net.lingala.zip4j.model.FileHeader;
import net.lingala.zip4j.model.ZipParameters;
import net.lingala.zip4j.model.enums.CompressionMethod;

import java.io.BufferedInputStream;
import java.io.BufferedOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.FileNotFoundException;
import java.io.InputStream;
import java.nio.file.Files;
import java.nio.file.LinkOption;
import java.nio.file.Path;
import java.nio.file.Paths;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Enumeration;
import java.util.HashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.regex.Matcher;
import java.util.zip.CRC32;
import java.util.zip.CheckedInputStream;
import java.util.zip.CheckedOutputStream;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;
import java.util.zip.ZipOutputStream;

public class ZipUtils {
    private static final List<String> defaultStoreList = Arrays.asList(
            "assets/" + Const.KEY_SHELL_CONFIG_STORE_NAME,
            "assets/" + Const.KEY_DEXES_STORE_NAME,
            "assets/" + Const.KEY_CODE_ITEM_STORE_NAME
    );

    private static final List<String> biggerFileList = Arrays.asList(
            "assets/" + Const.KEY_CODE_ITEM_STORE_NAME
    );

    private static final String META_INF_NAME = "META-INF";

    /**
     * Signature files under META-INF must be dropped before re-sign,
     * but META-INF/services (ServiceLoader) and other resources must be kept.
     */
    private static boolean isSignatureMetaInfFile(String entryName) {
        String name = entryName.replace('\\', '/');
        int slash = name.lastIndexOf('/');
        String fileName = slash >= 0 ? name.substring(slash + 1) : name;
        String upper = fileName.toUpperCase(Locale.US);
        return upper.equals("MANIFEST.MF")
                || upper.endsWith(".SF")
                || upper.endsWith(".RSA")
                || upper.endsWith(".DSA")
                || upper.endsWith(".EC");
    }

    /**
     * don not compress file list
     */
    private static final List<String> doNotCompress = new ArrayList<>(defaultStoreList);
    /**
     * when unzip apk on window, the file name maybe conflict.
     * this is fix it
     */
    private static final Map<String, String> resConflictFiles = new HashMap<>();
    private static final HashMap<String, CompressionMethod> compressedLevelMap = new HashMap<>();
    private static final String RENAME_SUFFIX = ".renamed";

    // Extraction limits (zip-bomb guard). Package-private and non-final so
    // unit tests can lower them; production code never changes them.
    static int maxEntries = 100_000;
    static long maxEntryBytes = 4L * 1024 * 1024 * 1024;
    static long maxTotalBytes = 16L * 1024 * 1024 * 1024;
    static long maxCompressionRatio = 200;
    private static final long RATIO_CHECK_MIN_BYTES = 10L * 1024 * 1024;
    private static final int COPY_BUFFER_BYTES = 64 * 1024;

    /**
     * Resolve a zip entry name inside {@code destDir} or throw.
     * Backslashes are treated as separators so a name that is harmless on
     * Linux cannot traverse on Windows. Absolute, drive-relative and
     * parent-escaping names are rejected (fail closed).
     */
    static Path resolveEntryPath(Path destDir, String entryName) throws IOException {
        if (entryName == null || entryName.isEmpty() || entryName.indexOf('\0') >= 0) {
            throw new IOException("Invalid zip entry name: " + entryName);
        }
        String name = entryName.replace('\\', '/');
        if (name.startsWith("/") || (name.length() >= 2 && Character.isLetter(name.charAt(0)) && name.charAt(1) == ':')) {
            throw new IOException("Zip entry escapes destination: " + entryName);
        }
        Path base = destDir.toAbsolutePath().normalize();
        Path target = base.resolve(name).normalize();
        if (!target.startsWith(base) || target.equals(base)) {
            throw new IOException("Zip entry escapes destination: " + entryName);
        }
        return target;
    }

    /**
     * Reject if any existing component of {@code target} below {@code base}
     * is a symbolic link, so extraction cannot be redirected outside.
     */
    private static void checkNoSymlinkComponents(Path base, Path target) throws IOException {
        Path realBase = base.toRealPath();
        Path current = realBase;
        for (Path part : realBase.relativize(target.toAbsolutePath().normalize())) {
            current = current.resolve(part);
            if (Files.isSymbolicLink(current)) {
                throw new IOException("Zip entry path contains symbolic link: " + current);
            }
            if (!Files.exists(current, LinkOption.NOFOLLOW_LINKS)) {
                break;
            }
        }
    }

    private static Path prepareDestDir(String destDir) throws IOException {
        Path base = Paths.get(destDir).toAbsolutePath().normalize();
        Files.createDirectories(base);
        return base.toRealPath();
    }

    private static void checkDeclaredSize(String entryName, long size, long compressedSize,
                                          long[] totalBytes) throws IOException {
        if (size < 0) {
            return;
        }
        if (size > maxEntryBytes) {
            throw new IOException("Zip entry too large: " + entryName + " (" + size + " bytes)");
        }
        totalBytes[0] += size;
        if (totalBytes[0] > maxTotalBytes) {
            throw new IOException("Zip archive expands beyond limit: " + totalBytes[0] + " bytes");
        }
        if (compressedSize > 0 && size > RATIO_CHECK_MIN_BYTES
                && size / compressedSize > maxCompressionRatio) {
            throw new IOException("Zip entry compression ratio too high: " + entryName);
        }
    }

    /** Copy one entry, enforcing actual (not just declared) byte limits. */
    private static long copyEntry(InputStream in, Path target, String entryName,
                                  long[] totalBytes) throws IOException {
        long written = 0;
        byte[] buffer = new byte[COPY_BUFFER_BYTES];
        try (BufferedOutputStream out = new BufferedOutputStream(Files.newOutputStream(target))) {
            int len;
            while ((len = in.read(buffer)) != -1) {
                written += len;
                totalBytes[0] += len;
                if (written > maxEntryBytes || totalBytes[0] > maxTotalBytes) {
                    throw new IOException("Zip entry expands beyond limit: " + entryName);
                }
                out.write(buffer, 0, len);
            }
        }
        return written;
    }

    /**
     * Read asset file from .jar
     */
    public static void readResourceFromRuntime(String resourcePath, String distPath) throws IOException {
        InputStream inputStream = ZipUtils.class.getClassLoader()
                                                .getResourceAsStream(resourcePath);
        if (inputStream == null) {
            throw new IOException("cannot get resource:" + resourcePath);
        }
        File distFile = new File(distPath);
        if (!distFile.getParentFile()
                     .exists()) {
            distFile.getParentFile()
                    .mkdirs();
        }
        try (BufferedInputStream in = new BufferedInputStream(inputStream);
             BufferedOutputStream out = new BufferedOutputStream(new FileOutputStream(distFile))) {
            int len = -1;
            byte[] b = new byte[1024];
            while ((len = in.read(b)) != -1) {
                out.write(b, 0, len);
            }
        } catch (IOException e) {
            e.printStackTrace();
        }
    }

    private static void setCompressionMethod(String fileName,ZipParameters zipParameters) {
        if (compressedLevelMap.containsKey(fileName)) {
            zipParameters.setCompressionMethod(compressedLevelMap.get(fileName));
        }
        if(defaultStoreList.contains(fileName)) {
            zipParameters.setCompressionMethod(CompressionMethod.STORE);
        }
    }

    private static void addEntry(ZipFile zipFile,String rootDir,File parent) throws IOException{
        ZipParameters zipParameters = new ZipParameters();
        if(parent.isDirectory()) {
            File[] list = parent.listFiles();
            if(list == null) {
                return;
            }
            if (list.length > 0) {
                for (File f : list) {
                    if (f.isDirectory()) {
                        addEntry(zipFile, rootDir, f);
                    } else {
                        String entryName = f.getAbsolutePath().replace(rootDir,"").substring(1);
                        entryName = entryName.replaceAll("\\\\","/");
                        File entryFile = new File(entryName);
                        zipParameters.setRootFolderNameInZip(entryFile.getParent());
                        setCompressionMethod(entryName, zipParameters);
                        zipFile.addFile(f.getAbsoluteFile(), zipParameters);
                    }
                }
            } else {
                String entryName = parent.getAbsolutePath().replace(rootDir,"").substring(1);
                entryName = entryName.replaceAll("\\\\","/");
                File entryFile = new File(entryName);
                zipParameters.setRootFolderNameInZip(entryFile.getParent());
                setCompressionMethod(entryName, zipParameters);
                zipFile.addFolder(parent, zipParameters);
            }
        }
        else {
            String entryName = parent.getAbsolutePath().replace(rootDir,"").substring(1);
            entryName = entryName.replaceAll("\\\\","/");
            File entryFile = new File(entryName);
            zipParameters.setRootFolderNameInZip(entryFile.getParent());
            setCompressionMethod(entryName, zipParameters);
            zipFile.addFile(parent, zipParameters);
        }
    }
    /**
     * Compress files to apk
     */
    public static void compressToApk(String srcDir, String destFile) {
        ZipFile zipFile = null;
        try {
            zipFile = new ZipFile(destFile);
            File dir = new File(srcDir);
            addEntry(zipFile, dir.getAbsolutePath(), dir);
            List<FileHeader> fileHeaders = zipFile.getFileHeaders();
            for (FileHeader fileHeader : fileHeaders) {
                String fileName = fileHeader.getFileName();
                if (fileName.contains(RENAME_SUFFIX)) {
                    String newFileName = fileName.replaceAll(RENAME_SUFFIX + "\\d+$", "");
                    zipFile.renameFile(fileHeader, newFileName);
                    LogUtils.noisy("compress file name restore: %s -> %s", fileName, newFileName);
                }
            }

        } catch (Exception e) {
            e.printStackTrace();
        } finally {
            IoUtils.close(zipFile);
        }
    }

    /**
     * Unzip apk. Every entry name is validated against the destination
     * directory before anything is written for that entry; a traversing
     * entry aborts extraction with IOException (fail closed).
     */
    public static void extractAPK(String zipFilePath, String destDir) throws IOException {
        Path base = prepareDestDir(destDir);
        Map<String, Integer> zipEntryNameMap = new HashMap<>();
        long[] totalBytes = {0};
        int entryCount = 0;
        try (ZipInputStream zipInputStream = new ZipInputStream(new FileInputStream(zipFilePath))) {
            ZipEntry zipEntry;
            while ((zipEntry = zipInputStream.getNextEntry()) != null) {
                if (++entryCount > maxEntries) {
                    throw new IOException("Zip archive has too many entries: " + entryCount);
                }
                String zipEntryName = zipEntry.getName();
                // Validate the raw name first, even for directory entries.
                resolveEntryPath(base, zipEntryName);
                checkDeclaredSize(zipEntryName, zipEntry.getSize(), zipEntry.getCompressedSize(),
                        new long[]{totalBytes[0]});
                CompressionMethod compressionMethod = CompressionMethod.getCompressionMethodFromCode(zipEntry.getMethod());
                compressedLevelMap.put(zipEntryName, compressionMethod);
                String lowerCase = zipEntryName.toLowerCase(Locale.US);
                String finalFileName = zipEntryName;
                if (zipEntryNameMap.get(lowerCase) != null) {
                    int num = zipEntryNameMap.get(lowerCase) + 1;
                    finalFileName = zipEntryName + RENAME_SUFFIX + num;
                    zipEntryNameMap.put(lowerCase, num);
                } else {
                    zipEntryNameMap.put(lowerCase, 0);
                }
                Path target = resolveEntryPath(base, finalFileName);
                checkNoSymlinkComponents(base, target);
                if (zipEntry.isDirectory()) {
                    Files.createDirectories(target);
                    continue;
                }
                Files.createDirectories(target.getParent());
                checkNoSymlinkComponents(base, target);
                if (Files.isSymbolicLink(target)) {
                    throw new IOException("Zip entry path is a symbolic link: " + zipEntryName);
                }
                copyEntry(zipInputStream, target, zipEntryName, totalBytes);
            }
        }
    }

    /**
     * Unzip a single file. The entry name must resolve inside destDir.
     */
    public static void extractFile(String zipFilePath, String fileName, String destDir) throws IOException {
        Path base = prepareDestDir(destDir);
        Path target = resolveEntryPath(base, fileName);
        try (ZipFile zipFile = new ZipFile(zipFilePath)) {
            FileHeader fileHeader = zipFile.getFileHeader(fileName);
            if (fileHeader == null) {
                throw new FileNotFoundException("Zip entry not found: " + fileName);
            }
            checkDeclaredSize(fileName, fileHeader.getUncompressedSize(),
                    fileHeader.getCompressedSize(), new long[]{0});
            checkNoSymlinkComponents(base, target);
            if (fileHeader.isDirectory()) {
                Files.createDirectories(target);
                return;
            }
            Files.createDirectories(target.getParent());
            checkNoSymlinkComponents(base, target);
            if (Files.isSymbolicLink(target)) {
                throw new IOException("Zip entry path is a symbolic link: " + fileName);
            }
            try (InputStream in = zipFile.getInputStream(fileHeader)) {
                copyEntry(in, target, fileName, new long[]{0});
            }
        } catch (ZipException e) {
            throw new IOException("Failed to extract zip entry: " + fileName, e);
        }
    }


    /**
     * Compress to common zip file
     */
    public static void compress(List<File> files, String destFile, Map<String, CompressionMethod> rulesMap) {
        if (files == null) {
            return;
        }
        ZipFile zipFile = null;
        try {
            zipFile = new ZipFile(destFile);
            for (File f : files) {
                ZipParameters zipParameters = new ZipParameters();
                if(rulesMap != null) {
                    for (String key : rulesMap.keySet()) {
                        if (f.getName().matches(key)) {
                            zipParameters.setCompressionMethod(rulesMap.get(key));
                            break;
                        }
                    }
                }
                if (f.isDirectory()) {
                    zipFile.addFolder(f.getAbsoluteFile(), zipParameters);
                } else {
                    zipFile.addFile(f.getAbsoluteFile(), zipParameters);
                }
            }
        } catch (Exception e) {
            e.printStackTrace();
        } finally {
            IoUtils.close(zipFile);
        }
    }

    /**
     * unzip
     *
     * <p>All entry names and declared sizes are validated before the
     * destination directory is touched, so a malicious APK/AAB (path
     * traversal, absolute path, zip bomb) aborts with IOException and
     * nothing is extracted.
     *
     * @param zipPath apk/aab path
     * @param dirPath unzip dir path
     */
    public static void unZip(String zipPath, String dirPath) throws IOException {
        Path base = Paths.get(dirPath).toAbsolutePath().normalize();
        try (java.util.zip.ZipFile zipFile = new java.util.zip.ZipFile(new File(zipPath))) {
            List<ZipEntry> entries = new ArrayList<>();
            Enumeration<? extends ZipEntry> enumeration = zipFile.entries();
            long[] declaredTotal = {0};
            while (enumeration.hasMoreElements()) {
                ZipEntry zipEntry = enumeration.nextElement();
                if (entries.size() >= maxEntries) {
                    throw new IOException("Zip archive has too many entries: " + (entries.size() + 1));
                }
                resolveEntryPath(base, zipEntry.getName());
                checkDeclaredSize(zipEntry.getName(), zipEntry.getSize(),
                        zipEntry.getCompressedSize(), declaredTotal);
                entries.add(zipEntry);
            }
            Path existingAncestor = base;
            while (existingAncestor != null && !Files.exists(existingAncestor)) {
                existingAncestor = existingAncestor.getParent();
            }
            long usable = existingAncestor == null ? Long.MAX_VALUE
                    : Files.getFileStore(existingAncestor).getUsableSpace();
            if (declaredTotal[0] > usable) {
                throw new IOException("Zip archive expands beyond free disk space: "
                        + declaredTotal[0] + " bytes");
            }

            if (Files.isSymbolicLink(base)) {
                // Delete the link itself, never the directory it points to.
                Files.delete(base);
            } else if (Files.exists(base)) {
                FileUtils.deleteRecurse(base.toFile());
                if (Files.exists(base)) {
                    throw new IOException("Cannot clear unzip directory: " + base);
                }
            }
            Files.createDirectories(base);
            Path realBase = base.toRealPath();

            long[] totalBytes = {0};
            for (ZipEntry zipEntry : entries) {
                String name = zipEntry.getName();
                if (name.startsWith("META-INF/") && isSignatureMetaInfFile(name)) {
                    continue;
                }
                Path target = resolveEntryPath(realBase, name);
                checkNoSymlinkComponents(realBase, target);
                if (zipEntry.isDirectory()) {
                    Files.createDirectories(target);
                    continue;
                }
                if (Files.exists(target, LinkOption.NOFOLLOW_LINKS)) {
                    String fileName = target.getFileName().toString();
                    int count = 1;
                    for (String v : resConflictFiles.values()) {
                        if (v.equalsIgnoreCase(fileName)) {
                            count++;
                        }
                    }
                    String rename;
                    do {
                        rename = count + fileName;
                        target = target.getParent().resolve(rename);
                        count++;
                    } while (Files.exists(target, LinkOption.NOFOLLOW_LINKS));
                    resConflictFiles.put(rename, fileName);
                }
                Files.createDirectories(target.getParent());
                checkNoSymlinkComponents(realBase, target);
                if (zipEntry.getCompressedSize() == zipEntry.getSize() && zipEntry.getSize() >= 0) {
                    doNotCompress.add(realBase.relativize(target).toString());
                }
                try (InputStream is = zipFile.getInputStream(zipEntry)) {
                    copyEntry(is, target, name, totalBytes);
                }
            }
        }
    }

    /**
     * zip apk/aab
     *
     * @param dirPath apk/aab unzip dir path
     * @param zipPath zip apk path
     */
    public static void zip(String dirPath, String zipPath, boolean smaller) {
        if(smaller) {
            doNotCompress.removeAll(biggerFileList);
        }
        ZipOutputStream zos = null;
        try {
            File zip = new File(zipPath);
            if(zip.exists()) {
                zip.delete();
            }
            CheckedOutputStream cos = new CheckedOutputStream(Files.newOutputStream(zip.toPath()), new CRC32());
            zos = new ZipOutputStream(cos);
            for (int i = 0; i < doNotCompress.size(); i++) {
                String check = doNotCompress.get(i);
                check = check.replaceAll("/", Matcher.quoteReplacement(File.separator));
                doNotCompress.set(i, check);
            }
            File dir = new File(dirPath);
            compress(dir, zos, "", doNotCompress, resConflictFiles);
            zos.flush();
        } catch (Exception e) {
            e.printStackTrace();
        } finally {
            IoUtils.close(zos);
        }
    }

    private static void compress(File srcFile, ZipOutputStream zos, String basePath,
                                 List<String> doNotCompress, Map<String, String> resConflictFiles) throws Exception {
        if (srcFile.isDirectory()) {
            compressDir(srcFile, zos, basePath, doNotCompress, resConflictFiles);
        } else {
            compressFile(srcFile, zos, basePath, doNotCompress, resConflictFiles);
        }
    }

    private static void compressDir(File dir, ZipOutputStream zos, String basePath,
                                    List<String> doNotCompress, Map<String, String> resConflictFiles) throws Exception {
        File[] files = dir.listFiles();
        if (files == null) {
            return;
        }
        if (files.length == 0) {
            String entryName = basePath + dir.getName() + "/";
            ZipEntry entry = new ZipEntry(entryName);
            zos.putNextEntry(entry);
            zos.closeEntry();
        }
        for (File file : files) {
            compress(file, zos, basePath + dir.getName() + "/", doNotCompress, resConflictFiles);
        }
    }

    private static void compressFile(File file, ZipOutputStream zos, String dir,
                                     List<String> doNotCompress, Map<String, String> resConflictFiles) throws Exception {
        String fileName = file.getName();
        if (resConflictFiles.containsKey(fileName)) {
            fileName = resConflictFiles.get(fileName);
        }
        String dirName = dir + fileName;
        // Keep META-INF/services for ServiceLoader (e.g. kotlinx.coroutines Main dispatcher),
        // but exclude old signature files to avoid resign conflicts.
        if (dirName.contains(META_INF_NAME) && isSignatureMetaInfFile(dirName)) {
            return;
        }
        String[] dirNameNew = dirName.split("/");

        StringBuilder buffer = new StringBuilder();

        if (dirNameNew.length > 1) {
            for (int i = 1; i < dirNameNew.length; i++) {
                buffer.append("/");
                buffer.append(dirNameNew[i]);

            }
        } else {
            buffer.append("/");
        }

        ZipEntry entry = new ZipEntry(buffer.substring(1));
        String rawPath = file.getAbsolutePath();
        int index = rawPath.indexOf(dirNameNew[0]);
        if (index != -1 && doNotCompress.contains(rawPath.substring(index + 1 + dirNameNew[0].length()))) {
            entry.setMethod(ZipEntry.STORED);
            entry.setSize(file.length());
            entry.setCrc(calFileCRC32(file));
        }
        zos.putNextEntry(entry);
        try (BufferedInputStream bis = new BufferedInputStream(new FileInputStream(file))) {
            int count;
            byte[] data = new byte[1024];
            while ((count = bis.read(data, 0, 1024)) != -1) {
                zos.write(data, 0, count);
            }
        }
        zos.closeEntry();
    }

    private static long calFileCRC32(File file) throws IOException {
        try (FileInputStream fi = new FileInputStream(file);
             CheckedInputStream checksum = new CheckedInputStream(fi, new CRC32());
             BufferedInputStream in = new BufferedInputStream(checksum)) {
            while (in.read() != -1);
            return checksum.getChecksum().getValue();
        }
    }
}
