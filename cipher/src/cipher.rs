// Whitebox AES-128 CTR mode runtime.
// The round logic mirrors balena/aes-whitebox aes_whitebox.cc.

use crate::{MBL, NR, TBOXES_LAST, TYBOXES, XOR};

fn shift_rows(state: &mut [u8; 16]) {
    const SHIFTS: [usize; 16] = [
        0, 5, 10, 15, 4, 9, 14, 3, 8, 13, 2, 7, 12, 1, 6, 11,
    ];
    let input = *state;
    for i in 0..16 {
        state[i] = input[SHIFTS[i]];
    }
}

fn xor_combine(r: usize, base: usize, aa: u32, bb: u32, cc: u32, dd: u32) -> [u8; 4] {
    let mut result = [0u8; 4];
    for k in 0..4 {
        let high_shift = 28 - k * 8;
        let low_shift = 24 - k * 8;
        let n0 = XOR[r][base + k * 6][((aa >> high_shift) & 0xf) as usize]
            [((bb >> high_shift) & 0xf) as usize];
        let n1 = XOR[r][base + k * 6 + 1][((cc >> high_shift) & 0xf) as usize]
            [((dd >> high_shift) & 0xf) as usize];
        let n2 = XOR[r][base + k * 6 + 2][((aa >> low_shift) & 0xf) as usize]
            [((bb >> low_shift) & 0xf) as usize];
        let n3 = XOR[r][base + k * 6 + 3][((cc >> low_shift) & 0xf) as usize]
            [((dd >> low_shift) & 0xf) as usize];
        result[k] = (XOR[r][base + k * 6 + 4][n0 as usize][n1 as usize] << 4)
            | XOR[r][base + k * 6 + 5][n2 as usize][n3 as usize];
    }
    result
}

fn cipher(state: &mut [u8; 16]) {
    for r in 0..NR - 1 {
        shift_rows(state);
        for j in 0..4 {
            let base = j * 24;
            let aa = TYBOXES[r][j * 4][state[j * 4] as usize];
            let bb = TYBOXES[r][j * 4 + 1][state[j * 4 + 1] as usize];
            let cc = TYBOXES[r][j * 4 + 2][state[j * 4 + 2] as usize];
            let dd = TYBOXES[r][j * 4 + 3][state[j * 4 + 3] as usize];
            let out = xor_combine(r, base, aa, bb, cc, dd);
            for k in 0..4 {
                state[j * 4 + k] = out[k];
            }

            let aa = MBL[r][j * 4][state[j * 4] as usize];
            let bb = MBL[r][j * 4 + 1][state[j * 4 + 1] as usize];
            let cc = MBL[r][j * 4 + 2][state[j * 4 + 2] as usize];
            let dd = MBL[r][j * 4 + 3][state[j * 4 + 3] as usize];
            let out = xor_combine(r, base, aa, bb, cc, dd);
            for k in 0..4 {
                state[j * 4 + k] = out[k];
            }
        }
    }

    shift_rows(state);
    for i in 0..16 {
        state[i] = TBOXES_LAST[i][state[i] as usize];
    }
}

fn increment_counter(counter: &mut [u8; 16]) {
    for j in (0..16).rev() {
        counter[j] = counter[j].wrapping_add(1);
        if counter[j] != 0 {
            break;
        }
    }
}

pub(crate) fn crypt_ctr(nonce: &[u8; 16], input: &[u8], output: &mut [u8]) {
    debug_assert_eq!(input.len(), output.len());
    let mut counter = *nonce;
    let mut offset = 0usize;
    while offset < input.len() {
        let mut block = counter;
        cipher(&mut block);
        increment_counter(&mut counter);
        let block_len = core::cmp::min(16, input.len() - offset);
        for i in 0..block_len {
            output[offset + i] = input[offset + i] ^ block[i];
        }
        offset += block_len;
    }
}
