//! One foreground editor and one cooperative writer per document.
use super::*;
use alloc::{boxed::Box, sync::Arc};
use core::{
    ptr,
    sync::atomic::{AtomicPtr, Ordering},
};

// Each swap transfers sole ownership of a Box. No references into the
// editor, its stack or its UI context are accessible to the writer.
pub(super) struct Slot<T: Send>(AtomicPtr<T>);

impl<T: Send> Default for Slot<T> {
    fn default() -> Self {
        Self(AtomicPtr::new(ptr::null_mut()))
    }
}
impl<T: Send> Slot<T> {
    pub(super) fn swap(&self, value: Option<T>) -> Option<T> {
        let new = value.map_or(ptr::null_mut(), |v| Box::into_raw(Box::new(v)));
        let old = self.0.swap(new, Ordering::AcqRel);
        if old.is_null() {
            None
        } else {
            Some(unsafe { *Box::from_raw(old) })
        }
    }
}
impl<T: Send> Drop for Slot<T> {
    fn drop(&mut self) {
        self.swap(None);
    }
}

#[derive(Default)]
pub(super) struct Mailbox {
    queued: Slot<Rope>,
    done: Slot<Report>,
}

pub(super) struct Report {
    pub path: String,
    pub saved: Option<Rope>,
    pub error: Option<&'static str>,
}

pub(super) struct Request {
    pub path: String,
    pub format: document::Encoding,
    pub expected: Option<Rope>,
    pub snapshot: Rope,
    pub save_as: bool,
    pub mail: Arc<Mailbox>,
}

impl Mailbox {
    pub fn queue(&self, snapshot: Rope) {
        self.queued.swap(Some(snapshot));
    }

    pub fn completion(&self) -> Option<Report> {
        self.done.swap(None)
    }
}

impl Request {
    pub fn run(mut self, mut write: impl FnMut(&Request) -> Result<(), &'static str>) {
        let mut saved = None;
        let error = loop {
            if let Err(err) = write(&self) {
                break Some(err);
            }
            saved = Some(self.snapshot.clone());
            // No blocking or yielding between the final queue check and
            // publication. The UI likewise consumes completion before queueing.
            match self.mail.queued.swap(None) {
                Some(next) if !next.is_instance(&self.snapshot) => {
                    self.expected = Some(self.snapshot);
                    self.snapshot = next;
                    self.save_as = false;
                }
                _ => break None,
            }
        };
        self.mail.done.swap(Some(Report {
            path: self.path,
            saved,
            error,
        }));
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    fn request() -> Request {
        Request {
            path: "/sd/test.md".into(),
            format: Default::default(),
            expected: None,
            snapshot: Rope::from_str("first"),
            save_as: true,
            mail: Arc::default(),
        }
    }

    #[test]
    fn coalesces_requests_and_checks_last_success() {
        let task = request();
        let mail = task.mail.clone();
        let mut calls = 0;
        task.run(|req| {
            calls += 1;
            if calls == 1 {
                assert!(req.save_as);
                mail.queue(Rope::from_str("second"));
                mail.queue(Rope::from_str("third"));
            } else {
                assert!(!req.save_as);
                assert_eq!(req.expected.as_ref().unwrap(), "first");
                assert_eq!(req.format.encode(&req.snapshot).unwrap(), b"third");
                return Err("conflict");
            }
            Ok(())
        });
        let result = mail.completion().unwrap();
        assert_eq!(calls, 2);
        assert_eq!(result.saved.unwrap(), "first");
        assert_eq!(result.path, "/sd/test.md");
        assert_eq!(result.error, Some("conflict"));
        assert!(mail.completion().is_none());
    }

    #[test]
    fn failure_never_marks_requested_snapshot_saved() {
        let task = request();
        let mail = task.mail.clone();
        mail.queue(Rope::from_str("later"));
        task.run(|_| Err("disk full"));
        let report = mail.completion().unwrap();
        assert!(report.saved.is_none());
        assert_eq!(report.error, Some("disk full"));
    }
}
