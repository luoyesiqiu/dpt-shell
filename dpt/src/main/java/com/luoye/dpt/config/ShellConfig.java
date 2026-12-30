package com.luoye.dpt.config;

import com.alibaba.fastjson2.JSON;
import com.alibaba.fastjson2.annotation.JSONField;
import org.apache.commons.lang3.StringUtils;
import org.json.JSONObject;

import java.util.Locale;

public class ShellConfig {
    private static final ShellConfig INSTANCE = new ShellConfig();
    private String applicationName;
    private String appComponentFactoryName;

    @JSONField(name = "signature")
    private SignatureConfig signatureConfig;

    @JSONField(name = "shellPkgName")
    private String shellPackageName;

    /**
     * 应用包名，随壳配置一起下发。
     *
     * <p>壳在 app_process 进程（Shizuku / libsu 的 user service）里需要知道
     * 自己属于哪个应用，才能从 java.class.path / /proc/self/maps 里挑出正确的
     * APK —— 那些进程的 classpath 指向的是 Shizuku 自己的 APK，直接取第一个
     * .apk 会算错签名证书，导致自封装块认证失败、进程静默退出。
     *
     * <p>故意不单独导出一个 .so 符号：符号表里多一个语义直白的名字（例如
     * SN_APP_PKG）等于告诉分析者"这里有个和包名相关的东西"。随 config 走，
     * 符号表里不会多出任何东西。
     */
    @JSONField(name = "app_pkg_name")
    private String appPackageName;

    @JSONField(name = "app_sign_sha256")
    private String appSignSha256;

    @JSONField(name = "dex_sign")
    private String dexSign;

    @JSONField(name = "junk_cls_name")
    private String junkClassName;

    // Same 32-byte key as native read_shell_config aes_key. Not written to JSON.
    @JSONField(serialize = false)
    private byte[] insnsCryptKey;

    // One int, each bit is a switch (1 = disable). See Const.FLAG_DISABLE_*
    @JSONField(name = "risk_check_flags")
    private int riskCheckFlags;

    @JSONField(name = "key_part")
    private String keyPart;

    private ShellConfig() {
    }

    public static class SignatureConfig {
        public String getKeystore() {
            return keystore;
        }

        public void setKeystore(String keystore) {
            this.keystore = keystore;
        }

        public String getAlias() {
            return alias;
        }

        public void setAlias(String alias) {
            this.alias = alias;
        }

        public String getStorePassword() {
            return storePassword;
        }

        public void setStorePassword(String storePassword) {
            this.storePassword = storePassword;
        }

        public String getKeyPassword() {
            return keyPassword;
        }

        public void setKeyPassword(String keyPassword) {
            this.keyPassword = keyPassword;
        }

        @JSONField(name = "keystore")
        private String keystore;
        @JSONField(name = "alias")
        private String alias;
        @JSONField(name = "storepass")
        private String storePassword;
        @JSONField(name = "keypass")
        private String keyPassword;

        public SignatureConfig() {
        }

        @Override
        public String toString() {
            return JSON.toJSONString(this);
        }
    }

    public String getShellPackageName() {
        return shellPackageName;
    }

    public void setShellPackageName(String shellPackageName) {
        this.shellPackageName = shellPackageName;
    }

    public void init(String shellPackageName) {
        ShellConfig shellConfig = getInstance();
        shellConfig.setShellPackageName(shellPackageName);
        init(shellConfig);
    }

    public void init(ShellConfig shellConfig) {
        this.shellPackageName = StringUtils.isBlank(shellConfig.getShellPackageName()) ? Const.DEFAULT_SHELL_PACKAGE_NAME : shellConfig.getShellPackageName();
        this.signatureConfig = shellConfig.getSignatureConfig();
        this.appSignSha256 = shellConfig.getAppSignSha256();
        this.riskCheckFlags = shellConfig.getRiskCheckFlags();
    }

    public String getSlashShellPackageName() {
        return getShellPackageName().replaceAll("\\.", "/");
    }

    public String getAppComponentFactoryName() {
        return appComponentFactoryName;
    }

    public void setAppComponentFactoryName(String appComponentFactoryName) {
        this.appComponentFactoryName = appComponentFactoryName;
    }

    public String getApplicationName() {
        return applicationName;
    }

    public void setApplicationName(String applicationName) {
        this.applicationName = applicationName;
    }

    public SignatureConfig getSignatureConfig() {
        return signatureConfig;
    }

    public void setSignatureConfig(SignatureConfig signatureConfig) {
        this.signatureConfig = signatureConfig;
    }

    public String getAppSignSha256() {
        return appSignSha256;
    }

    public void setAppSignSha256(String appSignSha256) {
        this.appSignSha256 = appSignSha256;
    }


    public String getDexSign() {
        return dexSign;
    }

    public void setDexSign(String dexSign) {
        this.dexSign = dexSign;
    }

    public String getJunkClassName() {
        return junkClassName;
    }

    public void setJunkClassName(String junkClassName) {
        this.junkClassName = junkClassName;
    }

    public byte[] getInsnsCryptKey() {
        return insnsCryptKey;
    }

    public void setInsnsCryptKey(byte[] insnsCryptKey) {
        this.insnsCryptKey = insnsCryptKey;
    }

    public int getRiskCheckFlags() {
        return riskCheckFlags;
    }

    public void setRiskCheckFlags(int riskCheckFlags) {
        this.riskCheckFlags = riskCheckFlags;
    }

    public String getKeyPart() {
        return keyPart;
    }

    public void setKeyPart(String keyPart) {
        this.keyPart = keyPart;
    }

    public String getJniSlashClassName() {
        return String.format(Locale.US, "%s/%s",
                getSlashShellPackageName(),
                Const.KEY_JNI_BASE_CLASS_NAME
        );
    }

    public String getJniClassNameSig() {
        return String.format(Locale.US, "L%s;", getJniSlashClassName());
    }

    /** config JSON 里应用包名的键名。native 侧用同一个字符串读取。 */
    public static final String AY_KEY_PKG = "app_pkg_name";

    public String getAppPackageName() {
        return appPackageName;
    }

    public void setAppPackageName(String appPackageName) {
        this.appPackageName = appPackageName;
    }

    public String toJson() {
        JSONObject jsonObject = new JSONObject();
        jsonObject.put("app_name", getApplicationName());
        jsonObject.put("acf_name", getAppComponentFactoryName());
        String jniClassName = getJniSlashClassName();
        jsonObject.put("jni_cls_name", jniClassName);
        if (!StringUtils.isBlank(getAppSignSha256())) {
            jsonObject.put("app_sign_sha256", getAppSignSha256());
        }
        jsonObject.put("dex_sign", getDexSign());
        jsonObject.put("junk_cls_name", getJunkClassName());
        jsonObject.put("risk_check_flags", getRiskCheckFlags());
        jsonObject.put(AY_KEY_PKG, getAppPackageName());
        jsonObject.put("key_part", getKeyPart());
        return jsonObject.toString();
    }

    public static ShellConfig getInstance() {
        return INSTANCE;
    }

    @Override
    public String toString() {
        return JSON.toJSONString(this);
    }
}
