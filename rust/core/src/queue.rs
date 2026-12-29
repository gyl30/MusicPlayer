//! 播放顺序独立于正在浏览的歌单、搜索结果和选择。
use crate::{Mode, TrackId};
use rand::seq::SliceRandom;
use std::collections::HashSet;

#[derive(PartialEq, Eq, Clone, Copy)]
pub enum Advance {
    Previous,
    Next,
    Finished,
}

#[derive(Default)]
pub struct Order {
    original: Vec<TrackId>,
    shuffled: Vec<TrackId>,
    next_round: Option<TrackId>,
    removed_position: Option<usize>,
}

impl Order {
    pub fn reset(&mut self, ids: Vec<TrackId>) {
        self.original = ids;
        self.reset_shuffle();
        self.removed_position = None;
    }

    pub fn reset_shuffle(&mut self) {
        self.shuffled.clear();
        self.next_round = None;
    }

    pub fn update_library(&mut self, ids: Vec<TrackId>, current: TrackId, mode: Mode) {
        // 第一次切歌前也可能已删除当前曲目。先确定播放顺序，再移除不可用项。
        if mode == Mode::Shuffle && self.shuffled.is_empty() {
            self.shuffle(current);
        }
        self.update(ids, current, true);
    }

    pub fn update(&mut self, ids: Vec<TrackId>, current: TrackId, library: bool) {
        if ids == self.original {
            return;
        }
        if !library && ids.contains(&current) {
            self.reset(ids);
            return;
        }
        let available: HashSet<_> = ids.iter().copied().collect();
        // 音乐库播放时沿用建队时的分组顺序，移除的歌曲不再进入下一轮。
        // 当前曲目可能在上次更新就已移除，后续删除仍要扣除分界点前消失的曲目。
        let order = if library && !self.shuffled.is_empty() {
            &self.shuffled
        } else {
            &self.original
        };
        self.removed_position = if available.contains(&current) {
            None
        } else {
            order
                .iter()
                .position(|t| *t == current)
                .or(self.removed_position)
                .map(|i| order[..i].iter().filter(|t| available.contains(t)).count())
        };
        if library {
            let previous_len = self.original.len();
            self.original.retain(|id| available.contains(id));
            self.shuffled.retain(|id| available.contains(id));
            if previous_len != self.original.len() {
                self.next_round = None;
            }
        } else {
            self.original = ids;
            self.reset_shuffle();
        }
    }

    fn shuffle(&mut self, first: TrackId) {
        self.next_round = None;
        self.shuffled.clone_from(&self.original);
        self.shuffled.shuffle(&mut rand::rng());
        if let Some(index) = self.shuffled.iter().position(|t| *t == first) {
            self.shuffled.swap(0, index);
        }
    }

    pub fn upcoming(&mut self, current: TrackId, mode: Mode) -> Option<TrackId> {
        self.select(current, mode, Advance::Finished, false)
    }

    pub fn adjacent(&mut self, current: TrackId, mode: Mode, action: Advance) -> Option<TrackId> {
        self.select(current, mode, action, true)
    }

    fn select(
        &mut self,
        current: TrackId,
        mode: Mode,
        action: Advance,
        advance: bool,
    ) -> Option<TrackId> {
        if mode == Mode::SingleLoop && action == Advance::Finished {
            return Some(current);
        }
        let n = self.original.len();
        if n == 0 {
            return None;
        }
        if self.removed_position.is_some() && self.original.contains(&current) {
            self.removed_position = None;
        }
        let shuffle =
            mode == Mode::Shuffle && (self.removed_position.is_none() || !self.shuffled.is_empty());
        if shuffle && self.shuffled.is_empty() {
            self.shuffle(current);
        }
        let order = if shuffle {
            &self.shuffled
        } else {
            &self.original
        };
        let index = order.iter().position(|t| *t == current);
        let before = index.or(self.removed_position).unwrap_or(0).min(n);
        let pos = if action == Advance::Previous {
            before.checked_sub(1)
        } else {
            Some(before + usize::from(index.is_some())).filter(|i| *i < n)
        };
        if let Some(pos) = pos {
            return Some(order[pos]);
        }
        if !matches!(mode, Mode::ListLoop | Mode::Shuffle) {
            return None;
        }
        if action == Advance::Previous {
            return order.last().copied();
        }
        if shuffle {
            let candidates = (n - usize::from(index.is_some())).max(1);
            let first = *self
                .next_round
                .get_or_insert_with(|| order[rand::random_range(0..candidates)]);
            if advance {
                self.shuffle(first);
            }
            Some(first)
        } else {
            self.original.first().copied()
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn ends_and_single_repeat() {
        let mut order = Order::default();
        order.reset(vec![4, 5]);
        assert_eq!(order.upcoming(5, Mode::ListLoop), Some(4));
        assert_eq!(order.upcoming(5, Mode::SingleLoop), Some(5));
        assert_eq!(order.upcoming(5, Mode::Sequential), None);
        assert_eq!(
            order.adjacent(5, Mode::ListLoop, Advance::Finished),
            Some(4)
        );
        assert_eq!(
            order.adjacent(5, Mode::SingleLoop, Advance::Finished),
            Some(5)
        );
        assert_eq!(order.adjacent(5, Mode::Sequential, Advance::Next), None);
        assert_eq!(order.adjacent(5, Mode::Sequential, Advance::Finished), None);
        assert_eq!(order.adjacent(4, Mode::SingleLoop, Advance::Previous), None);
        assert_eq!(order.adjacent(4, Mode::SingleLoop, Advance::Next), Some(5));
    }

    #[test]
    fn removing_the_preloaded_song_changes_the_next_shuffle_round() {
        for library in [false, true] {
            let mut order = Order::default();
            order.reset(vec![1, 2]);
            assert_eq!(order.upcoming(1, Mode::Shuffle), Some(2));
            assert_eq!(order.upcoming(2, Mode::Shuffle), Some(1));
            order.update(vec![2], 2, library);
            assert_eq!(order.upcoming(2, Mode::Shuffle), Some(2));
            assert_eq!(order.adjacent(2, Mode::Shuffle, Advance::Finished), Some(2));
        }
    }

    #[test]
    fn deleting_first_played_library_song_keeps_one_shuffle_round() {
        for current in 1..=8 {
            let mut order = Order::default();
            order.reset((1..=8).collect());
            let remaining: Vec<_> = (1..=8).filter(|id| *id != current).collect();
            order.update_library(remaining.clone(), current, Mode::Shuffle);
            let last = order
                .adjacent(current, Mode::Shuffle, Advance::Previous)
                .unwrap();
            let mut song = current;
            let mut played = Vec::new();
            for _ in &remaining {
                song = order.adjacent(song, Mode::Shuffle, Advance::Next).unwrap();
                played.push(song);
            }
            assert_eq!(song, last);
            played.sort_unstable();
            assert_eq!(played, remaining);
        }
    }

    #[test]
    fn removed_library_song_keeps_shuffled_neighbors() {
        let mut order = Order {
            original: vec![1, 2, 3, 4, 5],
            shuffled: vec![1, 5, 3, 2, 4],
            ..Order::default()
        };
        order.update_library(vec![1, 2, 4, 5], 3, Mode::Shuffle);
        assert_eq!(order.adjacent(3, Mode::Shuffle, Advance::Previous), Some(5));
        assert_eq!(order.adjacent(3, Mode::Shuffle, Advance::Next), Some(2));
        order.update_library(vec![1, 2, 4], 3, Mode::Shuffle);
        assert_eq!(order.adjacent(3, Mode::Shuffle, Advance::Previous), Some(1));
        assert_eq!(order.adjacent(3, Mode::Shuffle, Advance::Finished), Some(2));
    }

    #[test]
    fn removed_song_keeps_neighbors() {
        let mut order = Order::default();
        order.reset(vec![1, 2, 3, 4, 5]);
        order.update(vec![2, 4, 5], 3, false);
        assert_eq!(order.adjacent(3, Mode::ListLoop, Advance::Next), Some(4));
        assert_eq!(
            order.adjacent(3, Mode::ListLoop, Advance::Previous),
            Some(2)
        );
    }
}

#[cfg(test)]
mod properties {
    use super::*;
    use proptest::prelude::*;

    proptest! {
        #[test]
        fn shuffle_has_history_and_complete_rounds(n in 2i64..65, start in 0i64..65) {
            let mut order = Order::default();
            order.reset((0..n).collect());
            let mut current = start % n;
            for _ in 0..3 {
                let mut seen = HashSet::from([current]);
                for _ in 1..n {
                    let predicted = order.upcoming(current, Mode::Shuffle);
                    let next = order
                        .adjacent(current, Mode::Shuffle, Advance::Next)
                        .unwrap();
                    prop_assert_eq!(predicted, Some(next));
                    order.upcoming(next, Mode::Shuffle);
                    assert_eq!(
                        order.adjacent(next, Mode::Shuffle, Advance::Previous),
                        Some(current)
                    );
                    assert!(seen.insert(next));
                    current = next;
                }
                let predicted = order.upcoming(current, Mode::Shuffle);
                prop_assert_eq!(order.upcoming(current, Mode::Shuffle), predicted);
                let first = order
                    .adjacent(current, Mode::Shuffle, Advance::Finished)
                    .unwrap();
                prop_assert_eq!(predicted, Some(first));
                assert_ne!(current, first);
                current = first;
            }
        }

        #[test]
        fn neighbors_after_removal(
            round in prop::collection::vec(0..=2u8, 1..65),
            index in 0..64usize,
            library in any::<bool>(),
        ) {
            let current = (index % round.len()) as TrackId + 1;
            let original: Vec<_> = (1..=round.len() as TrackId).collect();
            let survivors = |step| original.iter().copied().zip(&round)
                .filter_map(|(id, &last)| (last >= step).then_some(id)).collect::<Vec<_>>();
            let first = survivors(1);
            let remaining = survivors(2);
            let mut order = Order::default();
            order.reset(original);
            order.update(first, current, library);
            order.update(remaining.clone(), current, library);

            let next = remaining.iter().copied().find(|id| *id > current);
            let prev = remaining.iter().rev().copied().find(|id| *id < current);
            for mode in [Mode::Sequential, Mode::SingleLoop, Mode::ListLoop, Mode::Shuffle] {
                if mode == Mode::Shuffle && remaining.contains(&current) {
                    continue;
                }
                let (prev, next) = if matches!(mode, Mode::ListLoop | Mode::Shuffle) {
                    (prev.or(remaining.last().copied()), next.or(remaining.first().copied()))
                } else {
                    (prev, next)
                };
                let finished = if mode == Mode::SingleLoop {
                    Some(current)
                } else {
                    next
                };
                prop_assert_eq!(order.upcoming(current, mode), finished);
                prop_assert_eq!(order.adjacent(current, mode, Advance::Previous), prev);
                prop_assert_eq!(order.adjacent(current, mode, Advance::Next), next);
                prop_assert_eq!(order.adjacent(current, mode, Advance::Finished), finished);
            }
        }
    }
}
