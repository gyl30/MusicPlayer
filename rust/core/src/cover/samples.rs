//! 复现 QRandomGenerator(seed) 为封面用到的前 24 个采样。
//! std::seed_seq 单元素种子，随后为 MT19937 的第一批输出。
use std::num::Wrapping;

pub(super) fn generate(seed: u32) -> [u32; 24] {
    const N: usize = 624;
    let mut state = [Wrapping(0x8b8b8b8bu32); N];
    for i in 0..N {
        let (p, q, prev) = ((i + 306) % N, (i + 317) % N, (i + N - 1) % N);
        let x = state[i] ^ state[p] ^ state[prev];
        let a = Wrapping(1664525) * (x ^ (x >> 27));
        let b = a
            + Wrapping(i as u32)
            + Wrapping(match i {
                0 => 1,
                1 => seed,
                _ => 0,
            });
        state[p] += a;
        state[q] += b;
        state[i] = b;
    }
    for i in 0..N {
        let (p, q, prev) = ((i + 306) % N, (i + 317) % N, (i + N - 1) % N);
        let x = state[i] + state[p] + state[prev];
        let a = Wrapping(1566083941) * (x ^ (x >> 27));
        let b = a - Wrapping(i as u32);
        state[p] ^= a;
        state[q] ^= b;
        state[i] = b;
    }
    std::array::from_fn(|i| {
        let x = (state[i].0 & 0x80000000) | (state[i + 1].0 & 0x7fffffff);
        let mut y = state[i + 397].0 ^ (x >> 1) ^ if x & 1 != 0 { 0x9908b0df } else { 0 };
        y ^= y >> 11;
        y ^= (y << 7) & 0x9d2c5680;
        y ^= (y << 15) & 0xefc60000;
        y ^ (y >> 18)
    })
}

#[test]
fn matches_qt_seeded_generator() {
    assert_eq!(
        &generate(123456)[..6],
        &[
            1586947941, 697723838, 2564282911, 3234494269, 1882860198, 1556238254
        ]
    );
}
