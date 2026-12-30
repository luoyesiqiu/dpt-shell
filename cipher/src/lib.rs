// Whitebox AES-128 CTR library used by dpt.jar to encrypt the shell config.
// Tables are generated at build time for the key supplied by Gradle.

#![cfg_attr(not(test), no_std)]

mod cipher;

#[cfg(not(test))]
#[panic_handler]
fn panic(_info: &core::panic::PanicInfo) -> ! {
    loop {}
}

include!(concat!(env!("OUT_DIR"), "/whitebox_tables.rs"));

#[no_mangle]
pub unsafe extern "C" fn dpt_aes_encrypt_ctr(
    nonce: *const u8,
    input: *const u8,
    len: u32,
    output: *mut u8,
) -> i32 {
    ctr_entry(nonce, input, len, output)
}

// JNI entry point for Android/Termux, where JNA cannot load its glibc dispatch library.
#[cfg(target_os = "android")]
mod android_jni {
    use core::ffi::c_void;

    type GetByteArrayElementsFn =
        unsafe extern "C" fn(*mut *const c_void, *mut c_void, *mut u8) -> *mut i8;
    type ReleaseByteArrayElementsFn =
        unsafe extern "C" fn(*mut *const c_void, *mut c_void, *mut i8, i32);

    // Indices in JNINativeInterface_ from jni.h.
    const GET_BYTE_ARRAY_ELEMENTS_INDEX: usize = 184;
    const RELEASE_BYTE_ARRAY_ELEMENTS_INDEX: usize = 192;
    const JNI_ABORT: i32 = 2;

    #[no_mangle]
    pub unsafe extern "C" fn Java_com_luoye_dpt_util_WhiteboxCrypto_nativeEncryptCtr(
        env: *mut *const c_void,
        _clazz: *mut c_void,
        nonce: *mut c_void,
        input: *mut c_void,
        len: i32,
        output: *mut c_void,
    ) -> i32 {
        if env.is_null() || nonce.is_null() || len < 0 {
            return -1;
        }
        if len == 0 {
            return 0;
        }
        if input.is_null() || output.is_null() {
            return -1;
        }

        let table = *env as *const *const c_void;
        let get_elements = core::mem::transmute::<*const c_void, GetByteArrayElementsFn>(
            *table.add(GET_BYTE_ARRAY_ELEMENTS_INDEX),
        );
        let release_elements = core::mem::transmute::<*const c_void, ReleaseByteArrayElementsFn>(
            *table.add(RELEASE_BYTE_ARRAY_ELEMENTS_INDEX),
        );

        let nonce_elems = get_elements(env, nonce, core::ptr::null_mut());
        if nonce_elems.is_null() {
            return -1;
        }
        let input_elems = get_elements(env, input, core::ptr::null_mut());
        if input_elems.is_null() {
            release_elements(env, nonce, nonce_elems, JNI_ABORT);
            return -1;
        }
        let output_elems = get_elements(env, output, core::ptr::null_mut());
        if output_elems.is_null() {
            release_elements(env, nonce, nonce_elems, JNI_ABORT);
            release_elements(env, input, input_elems, JNI_ABORT);
            return -1;
        }

        let ret = crate::dpt_aes_encrypt_ctr(
            nonce_elems as *const u8,
            input_elems as *const u8,
            len as u32,
            output_elems as *mut u8,
        );

        release_elements(env, nonce, nonce_elems, JNI_ABORT);
        release_elements(env, input, input_elems, JNI_ABORT);
        release_elements(env, output, output_elems, if ret == 0 { 0 } else { JNI_ABORT });
        ret
    }
}

unsafe fn ctr_entry(
    nonce: *const u8,
    input: *const u8,
    len: u32,
    output: *mut u8,
) -> i32 {
    if nonce.is_null() {
        return -1;
    }
    if len == 0 {
        return 0;
    }
    if input.is_null() || output.is_null() {
        return -1;
    }
    let nonce = &*(nonce as *const [u8; 16]);
    let input = core::slice::from_raw_parts(input, len as usize);
    let output = core::slice::from_raw_parts_mut(output, len as usize);
    cipher::crypt_ctr(nonce, input, output);
    0
}

#[cfg(test)]
mod tests {
    use super::*;

    fn hex(input: &str) -> Vec<u8> {
        (0..input.len() / 2)
            .map(|i| u8::from_str_radix(&input[i * 2..i * 2 + 2], 16).unwrap())
            .collect()
    }

    fn run(op: unsafe extern "C" fn(*const u8, *const u8, u32, *mut u8) -> i32,
           nonce: &[u8], input: &[u8]) -> Vec<u8> {
        let mut out = vec![0u8; input.len()];
        let ret = unsafe { op(nonce.as_ptr(), input.as_ptr(), input.len() as u32, out.as_mut_ptr()) };
        assert_eq!(ret, 0);
        out
    }

    #[test]
    fn ctr_roundtrip() {
        let nonce = [0u8; 16];
        let plain = b"dpt-shell shell config payload!";
        let encrypted = run(dpt_aes_encrypt_ctr, &nonce, plain);
        // CTR is symmetric: applying the same operation recovers the plaintext.
        let decrypted = run(dpt_aes_encrypt_ctr, &nonce, &encrypted);
        assert_eq!(decrypted, plain);
    }

    #[test]
    fn nist_ctr_vector() {
        if std::env::var("DPT_WHITEBOX_NIST_TEST").is_err() {
            return;
        }
        let nonce = hex("f0f1f2f3f4f5f6f7f8f9fafbfcfdfeff");
        let plain = hex("6bc1bee22e409f96e93d7e117393172aae2d8a571e03ac9c9eb76fac45af8e5130c81c46a35ce411e5fbc1191a0a52eff69f2445df4f9b17ad2b417be66c3710");
        let expected = hex("874d6191b620e3261bef6864990db6ce9806f66b7970fdff8617187bb9fffdff5ae4df3edbd5d35e5b4f09020db03eab1e031dda2fbe03d1792170a0f3009cee");
        let actual = run(dpt_aes_encrypt_ctr, &nonce, &plain);
        assert_eq!(actual, expected);
    }
}
