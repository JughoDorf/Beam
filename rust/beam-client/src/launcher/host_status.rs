pub(super) use beam_client_core::status::{INTERVAL, OFFLINE_GRACE, publish_completed};

pub(super) enum Edit {
    Remove(usize),
    Insert(usize, usize),
    Update(usize, usize),
}

/// Update existing rows in place and move a row only when its position in the
/// filtered and grouped list changes.
pub(super) fn edits<T: PartialEq>(
    old: &[T],
    new: &[T],
    same_id: impl Fn(&T, &T) -> bool,
) -> Vec<Edit> {
    let mut edits = Vec::new();
    let mut old = old.iter().collect::<Vec<_>>();
    for index in (0..old.len()).rev() {
        if !new.iter().any(|entry| same_id(old[index], entry)) {
            old.remove(index);
            edits.push(Edit::Remove(index));
        }
    }
    for (index, entry) in new.iter().enumerate() {
        if old.get(index).is_some_and(|prior| same_id(prior, entry)) {
            if old[index] != entry {
                edits.push(Edit::Update(index, index));
            }
        } else {
            if let Some(position) = old[index..].iter().position(|prior| same_id(prior, entry)) {
                let position = index + position;
                old.remove(position);
                edits.push(Edit::Remove(position));
            }
            old.insert(index, entry);
            edits.push(Edit::Insert(index, index));
        }
    }
    edits
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn status_updates_do_not_remove_or_reinsert_existing_cards() {
        let ready = [("a", "В сети"), ("b", "Нужен вход"), ("c", "В сети")];
        let changed = [("a", "Нужен вход"), ("b", "В сети"), ("c", "В сети")];
        assert!(matches!(
            edits(&ready, &changed, |a, b| a.0 == b.0).as_slice(),
            [Edit::Update(0, 0), Edit::Update(1, 1)]
        ));
    }

    #[test]
    fn ready_host_moves_above_pending_hosts_without_duplicating_rows() {
        let before = [("a", false), ("b", false), ("c", false)];
        let ready = [("c", true), ("a", false), ("b", false)];
        assert!(matches!(
            edits(&before, &ready, |a, b| a.0 == b.0).as_slice(),
            [Edit::Remove(2), Edit::Insert(0, 0)]
        ));
    }
}
