// Whitebox AES-128 table generator.
// Ported from balena/aes-whitebox (aes_whitebox_compiler.cc, BSD-style license).

pub(crate) const NR: usize = 10;
const NK: usize = 4;

const SBOX: [u8; 256] = [
    0x63, 0x7c, 0x77, 0x7b, 0xf2, 0x6b, 0x6f, 0xc5, 0x30, 0x01, 0x67, 0x2b, 0xfe, 0xd7, 0xab, 0x76,
    0xca, 0x82, 0xc9, 0x7d, 0xfa, 0x59, 0x47, 0xf0, 0xad, 0xd4, 0xa2, 0xaf, 0x9c, 0xa4, 0x72, 0xc0,
    0xb7, 0xfd, 0x93, 0x26, 0x36, 0x3f, 0xf7, 0xcc, 0x34, 0xa5, 0xe5, 0xf1, 0x71, 0xd8, 0x31, 0x15,
    0x04, 0xc7, 0x23, 0xc3, 0x18, 0x96, 0x05, 0x9a, 0x07, 0x12, 0x80, 0xe2, 0xeb, 0x27, 0xb2, 0x75,
    0x09, 0x83, 0x2c, 0x1a, 0x1b, 0x6e, 0x5a, 0xa0, 0x52, 0x3b, 0xd6, 0xb3, 0x29, 0xe3, 0x2f, 0x84,
    0x53, 0xd1, 0x00, 0xed, 0x20, 0xfc, 0xb1, 0x5b, 0x6a, 0xcb, 0xbe, 0x39, 0x4a, 0x4c, 0x58, 0xcf,
    0xd0, 0xef, 0xaa, 0xfb, 0x43, 0x4d, 0x33, 0x85, 0x45, 0xf9, 0x02, 0x7f, 0x50, 0x3c, 0x9f, 0xa8,
    0x51, 0xa3, 0x40, 0x8f, 0x92, 0x9d, 0x38, 0xf5, 0xbc, 0xb6, 0xda, 0x21, 0x10, 0xff, 0xf3, 0xd2,
    0xcd, 0x0c, 0x13, 0xec, 0x5f, 0x97, 0x44, 0x17, 0xc4, 0xa7, 0x7e, 0x3d, 0x64, 0x5d, 0x19, 0x73,
    0x60, 0x81, 0x4f, 0xdc, 0x22, 0x2a, 0x90, 0x88, 0x46, 0xee, 0xb8, 0x14, 0xde, 0x5e, 0x0b, 0xdb,
    0xe0, 0x32, 0x3a, 0x0a, 0x49, 0x06, 0x24, 0x5c, 0xc2, 0xd3, 0xac, 0x62, 0x91, 0x95, 0xe4, 0x79,
    0xe7, 0xc8, 0x37, 0x6d, 0x8d, 0xd5, 0x4e, 0xa9, 0x6c, 0x56, 0xf4, 0xea, 0x65, 0x7a, 0xae, 0x08,
    0xba, 0x78, 0x25, 0x2e, 0x1c, 0xa6, 0xb4, 0xc6, 0xe8, 0xdd, 0x74, 0x1f, 0x4b, 0xbd, 0x8b, 0x8a,
    0x70, 0x3e, 0xb5, 0x66, 0x48, 0x03, 0xf6, 0x0e, 0x61, 0x35, 0x57, 0xb9, 0x86, 0xc1, 0x1d, 0x9e,
    0xe1, 0xf8, 0x98, 0x11, 0x69, 0xd9, 0x8e, 0x94, 0x9b, 0x1e, 0x87, 0xe9, 0xce, 0x55, 0x28, 0xdf,
    0x8c, 0xa1, 0x89, 0x0d, 0xbf, 0xe6, 0x42, 0x68, 0x41, 0x99, 0x2d, 0x0f, 0xb0, 0x54, 0xbb, 0x16,
];

const RCON: [u32; 15] = [
    0x01000000, 0x02000000, 0x04000000, 0x08000000, 0x10000000,
    0x20000000, 0x40000000, 0x80000000, 0x1b000000, 0x36000000,
    0x6c000000, 0xd8000000, 0xab000000, 0x4d000000, 0x9a000000,
];

const INV_SHIFT_ROWS_TAB: [usize; 16] = [
    0, 13, 10, 7,
    4, 1, 14, 11,
    8, 5, 2, 15,
    12, 9, 6, 3,
];

pub(crate) struct WhiteboxTables {
    pub(crate) tyboxes: Vec<Vec<[u32; 256]>>,
    pub(crate) tboxes_last: [[u8; 256]; 16],
    pub(crate) mbl: Vec<Vec<[u32; 256]>>,
}

struct Rng {
    state: u64,
}

impl Rng {
    fn new(seed: u64) -> Self {
        Rng {
            state: if seed == 0 { 0x9e3779b97f4a7c15 } else { seed },
        }
    }

    fn next_u64(&mut self) -> u64 {
        self.state = self.state.wrapping_add(0x9e3779b97f4a7c15);
        let mut z = self.state;
        z = (z ^ (z >> 30)).wrapping_mul(0xbf58476d1ce4e5b9);
        z = (z ^ (z >> 27)).wrapping_mul(0x94d049bb133111eb);
        z ^ (z >> 31)
    }
}

fn seed_from_key(key: &[u8]) -> u64 {
    let mut hash: u64 = 0xcbf29ce484222325;
    for &b in key {
        hash ^= b as u64;
        hash = hash.wrapping_mul(0x100000001b3);
    }
    hash
}

struct Gf2Matrix {
    n: usize,
    rows: Vec<u32>,
}

impl Gf2Matrix {
    fn random_invertible(rng: &mut Rng, n: usize) -> (Gf2Matrix, Gf2Matrix) {
        let mask = if n == 32 {
            u32::MAX
        } else {
            (1u32 << n) - 1
        };
        loop {
            let rows: Vec<u32> = (0..n)
                .map(|_| (rng.next_u64() as u32) & mask)
                .collect();
            let matrix = Gf2Matrix { n, rows };
            if let Some(inverse) = matrix.inverse() {
                return (matrix, inverse);
            }
        }
    }

    fn inverse(&self) -> Option<Gf2Matrix> {
        let n = self.n;
        let row_mask = if n == 32 {
            u64::from(u32::MAX)
        } else {
            (1u64 << n) - 1
        };
        let mut aug: Vec<u64> = (0..n)
            .map(|i| (self.rows[i] as u64) | (1u64 << (n + i)))
            .collect();
        for col in 0..n {
            let pivot = (col..n).find(|&r| ((aug[r] >> col) & 1) != 0)?;
            aug.swap(col, pivot);
            for r in 0..n {
                if r != col && ((aug[r] >> col) & 1) != 0 {
                    aug[r] ^= aug[col];
                }
            }
        }
        let rows = (0..n)
            .map(|i| ((aug[i] >> n) & row_mask) as u32)
            .collect();
        Some(Gf2Matrix { n, rows })
    }

    fn mul_scalar(&self, scalar: u64, scalar_bits: usize) -> u64 {
        let mut vector: u64 = 0;
        for j in 0..self.n {
            let bit = (scalar >> (scalar_bits - 1 - j)) & 1;
            vector |= bit << j;
        }
        let mut result_vec: u64 = 0;
        for i in 0..self.n {
            let parity = (u64::from(self.rows[i]) & vector).count_ones() & 1;
            result_vec |= u64::from(parity) << i;
        }
        let mut result: u64 = 0;
        for i in 0..self.n {
            result = (result << 1) | ((result_vec >> i) & 1);
        }
        result
    }
}

fn xtime(x: u8) -> u8 {
    let shifted = x << 1;
    if (x & 0x80) != 0 {
        shifted ^ 0x1b
    } else {
        shifted
    }
}

fn sub_word(word: u32) -> u32 {
    let bytes = word.to_be_bytes();
    u32::from_be_bytes([
        SBOX[bytes[0] as usize],
        SBOX[bytes[1] as usize],
        SBOX[bytes[2] as usize],
        SBOX[bytes[3] as usize],
    ])
}

fn expand_keys(key: &[u8]) -> Vec<u32> {
    let mut w = vec![0u32; 4 * (NR + 1)];
    for i in 0..NK {
        w[i] = u32::from_be_bytes([
            key[4 * i],
            key[4 * i + 1],
            key[4 * i + 2],
            key[4 * i + 3],
        ]);
    }
    for i in NK..4 * (NR + 1) {
        let mut temp = w[i - 1];
        if i % NK == 0 {
            temp = sub_word(temp.rotate_left(8)) ^ RCON[(i - 1) / NK];
        }
        w[i] = w[i - NK] ^ temp;
    }
    w
}

fn add_round_key(state: &mut [u8; 16], round_key: &[u32]) {
    for i in 0..4 {
        for j in 0..4 {
            state[i * 4 + j] ^= ((round_key[i] >> ((3 - j) * 8)) & 0xff) as u8;
        }
    }
}

fn add_round_key_after_shift(state: &mut [u8; 16], round_key: &[u32]) {
    for i in 0..4 {
        for j in 0..4 {
            state[i * 4 + j] ^= ((round_key[(j + i) % 4] >> ((3 - j) * 8)) & 0xff) as u8;
        }
    }
}

fn sub_bytes(state: &mut [u8; 16]) {
    for b in state.iter_mut() {
        *b = SBOX[*b as usize];
    }
}

pub(crate) fn generate(key: &[u8]) -> WhiteboxTables {
    assert_eq!(key.len(), 16, "AES-128 key must be 16 bytes");
    let round_key = expand_keys(key);

    let mut tboxes = vec![vec![[0u8; 256]; 16]; NR];
    for r in 0..NR {
        for x in 0..256 {
            let mut state = [x as u8; 16];
            add_round_key_after_shift(&mut state, &round_key[r * 4..r * 4 + 4]);
            sub_bytes(&mut state);
            if r == NR - 1 {
                add_round_key(&mut state, &round_key[4 * NR..4 * NR + 4]);
            }
            for i in 0..16 {
                tboxes[r][i][x] = state[i];
            }
        }
    }

    let mut ty = [[[0u8; 4]; 256]; 4];
    for x in 0..256 {
        let xb = x as u8;
        let x2 = xtime(xb);
        let x3 = x2 ^ xb;
        ty[0][x] = [x2, x3, xb, xb];
        ty[1][x] = [xb, x2, x3, xb];
        ty[2][x] = [xb, xb, x2, x3];
        ty[3][x] = [x3, xb, xb, x2];
    }

    let mut tyboxes: Vec<Vec<[u32; 256]>> = vec![vec![[0u32; 256]; 16]; NR - 1];
    let mut mbl: Vec<Vec<[u32; 256]>> = vec![vec![[0u32; 256]; 16]; NR - 1];
    let mut tboxes_last = [[0u8; 256]; 16];

    for r in 0..NR - 1 {
        for x in 0..256 {
            for j in 0..4 {
                for i in 0..4 {
                    let index = j * 4 + i;
                    let t = tboxes[r][index][x] as usize;
                    let v0 = u32::from(ty[0][t][i]);
                    let v1 = u32::from(ty[1][t][i]);
                    let v2 = u32::from(ty[2][t][i]);
                    let v3 = u32::from(ty[3][t][i]);
                    tyboxes[r][index][x] = (v0 << 24) | (v1 << 16) | (v2 << 8) | v3;
                    mbl[r][index][x] = (x as u32) << ((3 - i) * 8);
                }
            }
        }
    }
    for x in 0..256 {
        for i in 0..16 {
            tboxes_last[i][x] = tboxes[NR - 1][i][x];
        }
    }

    let mut rng = Rng::new(seed_from_key(key));

    let mut mb = Vec::with_capacity(NR - 1);
    let mut inv_mb = Vec::with_capacity(NR - 1);
    for _ in 0..NR - 1 {
        let mut round_mb = Vec::with_capacity(4);
        let mut round_inv = Vec::with_capacity(4);
        for _ in 0..4 {
            let (matrix, inverse) = Gf2Matrix::random_invertible(&mut rng, 32);
            round_mb.push(matrix);
            round_inv.push(inverse);
        }
        mb.push(round_mb);
        inv_mb.push(round_inv);
    }
    for r in 0..NR - 1 {
        for i in 0..16 {
            let matrix = &mb[r][i >> 2];
            let inverse = &inv_mb[r][i >> 2];
            for x in 0..256 {
                tyboxes[r][i][x] = matrix.mul_scalar(u64::from(tyboxes[r][i][x]), 32) as u32;
                mbl[r][i][x] = inverse.mul_scalar(u64::from(mbl[r][i][x]), 32) as u32;
            }
        }
    }

    let mut l = Vec::with_capacity(NR - 1);
    let mut inv_l = Vec::with_capacity(NR - 1);
    for _ in 0..NR - 1 {
        let mut round_l = Vec::with_capacity(16);
        let mut round_inv = Vec::with_capacity(16);
        for _ in 0..16 {
            let (matrix, inverse) = Gf2Matrix::random_invertible(&mut rng, 8);
            round_l.push(matrix);
            round_inv.push(inverse);
        }
        l.push(round_l);
        inv_l.push(round_inv);
    }

    for r in 0..NR - 1 {
        if r > 0 {
            for i in 0..16 {
                let old = tyboxes[r][i];
                for x in 0..256 {
                    let index = inv_l[r - 1][i].mul_scalar(x as u64, 8) as usize;
                    tyboxes[r][i][x] = old[index];
                }
            }
        }
        for j in 0..4 {
            for x in 0..256 {
                let outs = [
                    mbl[r][j * 4][x],
                    mbl[r][j * 4 + 1][x],
                    mbl[r][j * 4 + 2][x],
                    mbl[r][j * 4 + 3][x],
                ];
                for k in 0..4 {
                    let value = outs[k];
                    let b0 = u64::from((value >> 24) & 0xff);
                    let b1 = u64::from((value >> 16) & 0xff);
                    let b2 = u64::from((value >> 8) & 0xff);
                    let b3 = u64::from(value & 0xff);
                    mbl[r][j * 4 + k][x] = (mul_u8(&l[r][INV_SHIFT_ROWS_TAB[j * 4]], b0) << 24)
                        | (mul_u8(&l[r][INV_SHIFT_ROWS_TAB[j * 4 + 1]], b1) << 16)
                        | (mul_u8(&l[r][INV_SHIFT_ROWS_TAB[j * 4 + 2]], b2) << 8)
                        | mul_u8(&l[r][INV_SHIFT_ROWS_TAB[j * 4 + 3]], b3);
                }
            }
        }
    }

    for i in 0..16 {
        let old = tboxes_last[i];
        for x in 0..256 {
            let index = inv_l[NR - 2][i].mul_scalar(x as u64, 8) as usize;
            tboxes_last[i][x] = old[index];
        }
    }

    WhiteboxTables {
        tyboxes,
        tboxes_last,
        mbl,
    }
}

fn mul_u8(matrix: &Gf2Matrix, value: u64) -> u32 {
    matrix.mul_scalar(value, 8) as u32
}
