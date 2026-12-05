use std::{future::Future, time::Duration};

use serde::Serialize;
use tokio::task::JoinSet;

pub const INTERVAL: Duration = Duration::from_millis(1750);
pub const OFFLINE_GRACE: Duration = Duration::from_secs(4);

#[derive(Clone, Copy, Debug, Eq, Ord, PartialEq, PartialOrd, Serialize)]
#[serde(rename_all = "snake_case")]
pub enum Status {
    Online,
    NeedsSignIn,
    Offline,
}

pub async fn publish_completed<T, F>(jobs: impl IntoIterator<Item = F>, mut publish: impl FnMut(T))
where
    T: Send + 'static,
    F: Future<Output = T> + Send + 'static,
{
    let mut pending = JoinSet::new();
    let mut jobs = jobs.into_iter();
    loop {
        for job in jobs.by_ref().take(12 - pending.len()) {
            pending.spawn(job);
        }
        let Some(result) = pending.join_next().await else {
            break;
        };
        if let Ok(value) = result {
            publish(value);
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[tokio::test]
    async fn a_slow_host_does_not_delay_a_live_one() {
        let (send, mut receive) = tokio::sync::mpsc::channel(2);
        let (release, hung) = tokio::sync::oneshot::channel::<()>();
        let task = tokio::spawn(publish_completed(
            [Some(hung), None].map(|wait| async move {
                if let Some(wait) = wait {
                    let _ = wait.await;
                    1
                } else {
                    2
                }
            }),
            move |result| {
                let _ = send.try_send(result);
            },
        ));
        assert_eq!(receive.recv().await, Some(2));
        release.send(()).unwrap();
        assert_eq!(receive.recv().await, Some(1));
        task.await.unwrap();
    }
}
