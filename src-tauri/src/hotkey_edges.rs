use std::collections::{HashMap, HashSet};

#[derive(Default)]
pub(crate) struct ReleaseEdges {
    previous: HashMap<i32, bool>,
    armed: HashSet<i32>,
    initialized: bool,
}

impl ReleaseEdges {
    pub(crate) fn reset(&mut self) {
        *self = Self::default();
    }

    pub(crate) fn observe(&mut self, key: i32, pressed: bool) -> bool {
        let was_down = self.previous.insert(key, pressed).unwrap_or(false);
        if pressed && !was_down {
            self.armed.insert(key);
        }
        !pressed && was_down && self.armed.remove(&key)
    }

    pub(crate) fn suppress(&mut self, key: i32, pressed: bool) {
        self.previous.insert(key, pressed);
        self.armed.remove(&key);
    }

    pub(crate) fn sample(&mut self, down: &HashMap<i32, bool>) -> HashSet<i32> {
        let mut released = HashSet::new();
        if self.initialized {
            for (&key, &pressed) in down {
                let Some(was_down) = self.previous.get(&key).copied() else {
                    continue;
                };
                if pressed && !was_down {
                    self.armed.insert(key);
                } else if !pressed && was_down && self.armed.remove(&key) {
                    released.insert(key);
                }
            }
        }
        // A held key at startup, after capture, or after rebinding has no
        // observed press in this configuration and must not execute on release.
        self.armed.retain(|key| down.contains_key(key));
        self.previous.clone_from(down);
        self.initialized = true;
        released
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn keys(down: bool) -> HashMap<i32, bool> {
        HashMap::from([(0x74, down)])
    }

    #[test]
    fn long_hold_emits_once_on_release() {
        let mut edges = ReleaseEdges::default();
        assert!(edges.sample(&keys(false)).is_empty());
        for _ in 0..500 {
            assert!(edges.sample(&keys(true)).is_empty());
        }
        assert_eq!(edges.sample(&keys(false)), HashSet::from([0x74]));
        for _ in 0..500 {
            assert!(edges.sample(&keys(false)).is_empty());
        }
        assert!(edges.sample(&keys(true)).is_empty());
        assert_eq!(edges.sample(&keys(false)), HashSet::from([0x74]));
    }

    #[test]
    fn held_key_at_startup_or_after_capture_is_ignored() {
        let mut edges = ReleaseEdges::default();
        assert!(edges.sample(&keys(true)).is_empty());
        assert!(edges.sample(&keys(false)).is_empty());
        assert!(edges.sample(&keys(true)).is_empty());
        edges.reset();
        assert!(edges.sample(&keys(true)).is_empty());
        assert!(edges.sample(&keys(false)).is_empty());
        assert!(edges.sample(&keys(true)).is_empty());
        assert_eq!(edges.sample(&keys(false)), HashSet::from([0x74]));
    }

    #[test]
    fn removed_binding_cannot_leave_an_armed_key() {
        let mut edges = ReleaseEdges::default();
        edges.sample(&keys(false));
        edges.sample(&keys(true));
        assert!(edges.sample(&HashMap::new()).is_empty());
        assert!(edges.sample(&keys(false)).is_empty());
    }

    #[test]
    fn simultaneous_releases_are_independent() {
        let mut edges = ReleaseEdges::default();
        edges.sample(&HashMap::from([(1, false), (2, false)]));
        edges.sample(&HashMap::from([(1, true), (2, true)]));
        assert_eq!(edges.sample(&HashMap::from([(1, false), (2, true)])), HashSet::from([1]));
        assert_eq!(edges.sample(&HashMap::from([(1, false), (2, false)])), HashSet::from([2]));
    }

    #[test]
    fn tap_between_polls_is_not_lost_or_repeated() {
        let mut edges = ReleaseEdges::default();
        edges.sample(&keys(false));
        assert!(!edges.observe(0x74, true));
        for _ in 0..50 { assert!(!edges.observe(0x74, true)); }
        assert!(edges.observe(0x74, false));
        assert!(!edges.observe(0x74, false));
        assert!(!edges.observe(0x74, true));
        assert!(edges.observe(0x74, false));
    }

    #[test]
    fn seeded_held_key_is_not_armed_by_auto_repeat() {
        let mut edges = ReleaseEdges::default();
        edges.sample(&keys(true));
        assert!(!edges.observe(0x74, true));
        assert!(!edges.observe(0x74, false));
        assert!(!edges.observe(0x74, true));
        assert!(edges.observe(0x74, false));
    }

    #[test]
    fn captured_press_does_not_arm_on_auto_repeat_after_capture() {
        let mut edges = ReleaseEdges::default();
        edges.sample(&keys(false));
        edges.suppress(0x74, true);
        assert!(!edges.observe(0x74, true));
        assert!(!edges.observe(0x74, false));
        assert!(!edges.observe(0x74, true));
        assert!(edges.observe(0x74, false));
        assert!(!edges.observe(0x74, true));
        edges.suppress(0x74, false);
        assert!(!edges.observe(0x74, false));
    }

    #[test]
    fn merged_modifier_releases_only_after_both_sides_are_up() {
        let mut edges = ReleaseEdges::default();
        edges.sample(&HashMap::from([(0x10, false)]));
        assert!(!edges.observe(0x10, true));
        assert!(!edges.observe(0x10, true));
        assert!(!edges.observe(0x10, true));
        assert!(edges.observe(0x10, false));
        assert!(!edges.observe(0x10, false));
    }
}
