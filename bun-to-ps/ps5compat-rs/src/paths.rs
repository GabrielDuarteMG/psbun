/// BUN_INSTALL the PS5Term launchers set (ps5term-run.c, launch.c).
pub const DEFAULT_BUN_INSTALL: &[u8] = b"/data/ps5term/bun";

/// Temp dir when TMPDIR/TMP/TEMP are unset: "<BUN_INSTALL>/tmp" (trailing '/' dropped), else
/// "/data/ps5term/bun/tmp". /tmp is not a known-writable payload path on the PS5.
pub fn default_temp_dir(bun_install: Option<&[u8]>) -> Vec<u8> {
    let base = match bun_install {
        Some(path) if !path.is_empty() => path,
        _ => DEFAULT_BUN_INSTALL,
    };
    let mut end = base.len();
    while end > 0 && base[end - 1] == b'/' {
        end -= 1;
    }
    let mut out = Vec::with_capacity(end + 4);
    out.extend_from_slice(&base[..end]);
    out.extend_from_slice(b"/tmp");
    out
}

#[cfg(test)]
mod tests {
    use super::default_temp_dir;

    fn temp(bun_install: Option<&[u8]>) -> Vec<u8> {
        default_temp_dir(bun_install)
    }

    #[test]
    fn under_bun_install() {
        assert_eq!(temp(Some(b"/data/ps5term/bun")), b"/data/ps5term/bun/tmp");
    }

    #[test]
    fn drops_a_trailing_slash() {
        assert_eq!(temp(Some(b"/x/")), b"/x/tmp");
    }

    #[test]
    fn root_install() {
        assert_eq!(temp(Some(b"/")), b"/tmp");
    }

    #[test]
    fn empty_install_uses_the_default() {
        assert_eq!(temp(Some(b"")), b"/data/ps5term/bun/tmp");
    }

    #[test]
    fn missing_install_uses_the_default() {
        assert_eq!(temp(None), b"/data/ps5term/bun/tmp");
    }
}
