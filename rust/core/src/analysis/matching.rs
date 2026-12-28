use super::Measurement;
use crate::TrackId;
use std::{
    collections::HashMap,
    sync::{
        Arc,
        atomic::{AtomicBool, Ordering},
    },
};

// 先用分散的采样点对齐，再检查整段指纹。短片段、静音或只相同的副歌不能触发合并。
fn similar(a: &[u32], b: &[u32]) -> bool {
    let n = a.len().min(b.len());
    if n < 360 || a.len().abs_diff(b.len()) > 80.min(n / 10) {
        return false;
    }
    let mut best = (90, 0, 0);
    for shift in -64_i32..=64 {
        let x = (-shift).max(0) as usize;
        let y = shift.max(0) as usize;
        let len = (a.len() - x).min(b.len() - y);
        let mut diff = 0;
        for k in 1..14 {
            let at = len * k / 14;
            diff += (a[x + at] ^ b[y + at]).count_ones();
            if diff >= best.0 {
                break;
            }
        }
        if diff < best.0 {
            best = (diff, x, y)
        }
    }
    let (score, x, y) = best;
    if score >= 90 {
        return false;
    }
    let len = (a.len() - x).min(b.len() - y);
    let mut total = 0;
    for k in 0..8 {
        let start = k * len / 8;
        let end = (k + 1) * len / 8;
        let diff = (start..end)
            .map(|p| (a[x + p] ^ b[y + p]).count_ones() as usize)
            .sum::<usize>();
        if diff * 100 > 32 * (end - start) * 22 {
            return false;
        }
        total += diff;
    }
    total * 100 <= 32 * len * 12
}

pub(super) fn groups(
    items: &HashMap<TrackId, Arc<Measurement>>,
    cancel: &AtomicBool,
) -> Vec<Vec<TrackId>> {
    let mut tracks: Vec<_> = items
        .iter()
        .map(|(&id, m)| {
            let fp = m
                .raw
                .as_chunks::<4>()
                .0
                .iter()
                .map(|c| u32::from_ne_bytes(*c))
                .collect::<Vec<_>>();
            (id, &m.info, fp)
        })
        .collect();
    tracks.sort_by_key(|(id, _, fp)| (fp.len(), *id));
    // 新成员必须与组内每一份录音都匹配，不沿相似关系传递。
    let mut sets: Vec<Vec<usize>> = Vec::new();
    let mut first = 0;
    for (i, (_, info, fp)) in tracks.iter().enumerate() {
        if cancel.load(Ordering::Relaxed) {
            return vec![];
        }
        while first < sets.len() && tracks[sets[first][0]].2.len() + 80 < fp.len() {
            first += 1
        }
        let group = sets[first..].iter_mut().find(|g| {
            g.iter().all(|&j| {
                let (_, other, b) = &tracks[j];
                info.hash == other.hash || (info.peak > -70. && other.peak > -70. && similar(fp, b))
            })
        });
        if let Some(g) = group {
            g.push(i)
        } else {
            sets.push(vec![i])
        }
    }
    sets.into_iter()
        .filter(|g| g.len() > 1)
        .map(|g| g.into_iter().map(|i| tracks[i].0).collect())
        .collect()
}

#[test]
fn recognises_padding_but_rejects_partial_matches() {
    let a: Vec<_> = (0..1000u32)
        .map(|i| i.wrapping_mul(2654435761).rotate_left(i % 31))
        .collect();
    let mut b = vec![1; 14];
    b.extend(a.iter().map(|x| x ^ 3));
    assert!(similar(&a, &b));
    b[200..430].fill(0);
    assert!(!similar(&a, &b));
    assert!(!similar(&a[..20], &a[..20]));
}
