/// The uid the kernel stamps on files this process creates. A PS5 payload runs with real uid 1
/// and effective uid 0, so ownership checks on directories it created must use this, not getuid.
#[cfg(unix)]
pub fn file_owner_uid() -> libc::uid_t {
    // SAFETY: geteuid(2) takes no arguments, touches no memory and cannot fail.
    unsafe { libc::geteuid() }
}

#[cfg(test)]
mod tests {
    use super::file_owner_uid;
    use std::os::unix::fs::MetadataExt;

    #[test]
    fn created_dir_is_owned_by_file_owner_uid() {
        let dir = std::env::temp_dir().join(format!(
            "ps5compat-rs-owner-{}-{}",
            std::process::id(),
            0u32
        ));
        std::fs::create_dir(&dir).unwrap();
        let uid = std::fs::metadata(&dir).unwrap().uid();
        let _ = std::fs::remove_dir(&dir);
        assert_eq!(uid, file_owner_uid());
    }
}
