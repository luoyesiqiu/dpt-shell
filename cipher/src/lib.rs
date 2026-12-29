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
