//! Incremental exact min/max indices. Store offsets within complete blocks so
//! removing old aligned blocks never requires rewriting the remaining indices.
use super::{decimate_minmax, InnerStore, StudioProfile};

const STEPS: [usize; 3] = [64, 1024, 16384];
pub(super) const TRIM: usize = 65536;

#[derive(Default)]
struct Channel {
    levels: [Vec<(u16, u16)>; 3],
}

#[derive(Default)]
pub(super) struct Index {
    channels: Vec<Channel>,
}

impl InnerStore {
    pub(super) fn index_samples(&mut self) {
        self.envelope
            .update(self.columns.len(), self.columns.iter());
    }

    pub(super) fn index_math(&mut self, profile: &StudioProfile) {
        self.math_envelope.update(
            profile.math_channels.len(),
            profile
                .math_channels
                .iter()
                .map(|m| &self.cached_math[&m.id]),
        );
    }
}

impl Index {
    fn update<'a>(&mut self, count: usize, data: impl Iterator<Item = &'a Vec<f32>>) {
        self.channels.resize_with(count, Channel::default);
        for (ch, y) in self.channels.iter_mut().zip(data) {
            for (level, size) in STEPS.into_iter().enumerate() {
                let count = y.len() / size;
                while ch.levels[level].len() < count {
                    let start = ch.levels[level].len() * size;
                    let (lo, hi) = ch.extrema(y, start, start + size, level);
                    ch.levels[level].push(((lo - start) as u16, (hi - start) as u16));
                }
            }
        }
    }
}

impl Channel {
    fn extrema(&self, y: &[f32], start: usize, end: usize, levels: usize) -> (usize, usize) {
        let (mut lo, mut hi) = (start, start);
        let mut pos = start;
        while pos < end {
            let mut step = 1;
            let (mut a, mut b) = (pos, pos);
            if pos % STEPS[0] == 0 {
                for lev in (0..levels).rev() {
                    let size = STEPS[lev];
                    if pos % size != 0 || pos + size > end {
                        continue;
                    }
                    if let Some(&(min, max)) = self.levels[lev].get(pos / size) {
                        a += min as usize;
                        b += max as usize;
                        step = size;
                        break;
                    }
                }
            }
            if y[a] < y[lo] {
                lo = a;
            }
            if y[b] > y[hi] {
                hi = b;
            }
            pos += step;
        }
        (lo, hi)
    }
}

impl Index {
    pub(super) fn discard(&mut self, count: usize) {
        for ch in &mut self.channels {
            for (level, step) in ch.levels.iter_mut().zip(STEPS) {
                level.drain(..(count / step).min(level.len()));
            }
        }
    }

    pub(super) fn query(
        &self,
        t: &[f64],
        y: &[f32],
        channel: usize,
        first: usize,
        end: usize,
        buckets: usize,
    ) -> (Vec<f64>, Vec<f32>) {
        let n = end - first;
        if n < buckets * STEPS[0] * 2 || buckets == 0 || channel >= self.channels.len() {
            return decimate_minmax(&t[first..end], &y[first..end], buckets);
        }
        let ch = &self.channels[channel];
        let mut times = Vec::with_capacity(2 * buckets + 2);
        let mut values = Vec::with_capacity(2 * buckets + 2);
        let mut prev = usize::MAX;
        let mut push = |i: usize| {
            if i != prev {
                times.push(t[i]);
                values.push(y[i]);
                prev = i;
            }
        };
        push(first);
        for b in 0..buckets {
            let a = first + b * n / buckets;
            let z = first + (b + 1) * n / buckets;
            let (lo, hi) = ch.extrema(y, a, z, STEPS.len());
            push(lo.min(hi));
            push(lo.max(hi));
        }
        push(end - 1);
        (times, values)
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn envelope_matches_full_scan_after_incremental_append_and_wrap() {
        let mut st = InnerStore::new(5000.);
        st.max_frames = TRIM * 2;
        st.columns.push(Vec::new());
        for len in [55, 120013, TRIM * 3 + 529] {
            for i in st.timestamps.len()..len {
                st.timestamps.push(i as f64 / 5000.);
                st.columns[0].push(if i % 8423 == 0 {
                    9050.
                } else {
                    ((2317 * i) % 1223) as f32 - 500.
                });
            }
            st.index_samples();
            st.enforce_ring_cap();
            let t = &st.timestamps;
            let y = &st.columns[0];
            for width in [1, 9, 101, 700, 1200] {
                let end = t.len() - 3;
                assert_eq!(
                    st.envelope.query(t, y, 0, 7, end, width),
                    decimate_minmax(&t[7..end], &y[7..end], width)
                );
            }
        }
    }
}
