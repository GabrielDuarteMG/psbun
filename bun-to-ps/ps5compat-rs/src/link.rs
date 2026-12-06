/// Path a link at `link_path` with text `target` points to, without touching the file system:
/// an absolute target as is; a relative one joined to link_path's directory ("." when it has
/// no '/', "/" when the link sits in "/"). None for an empty target or one containing NUL.
/// Same rule as ps5compat_bin_shim_resolve (binshim.c) minus realpath.
pub fn join_link_target(link_path: &[u8], target: &[u8]) -> Option<Vec<u8>> {
    if target.is_empty() || target.contains(&0) {
        return None;
    }
    if target.first() == Some(&b'/') {
        return Some(target.to_vec());
    }
    let dir = match link_path.iter().rposition(|b| *b == b'/') {
        None => b".".as_slice(),
        Some(0) => b"/",
        Some(i) => &link_path[..i],
    };
    let mut out = Vec::with_capacity(dir.len() + 1 + target.len());
    out.extend_from_slice(dir);
    if dir != b"/" {
        out.push(b'/');
    }
    out.extend_from_slice(target);
    Some(out)
}

#[cfg(test)]
mod tests {
    use super::join_link_target;

    fn join(link: &str, target: &[u8]) -> Option<Vec<u8>> {
        join_link_target(link.as_bytes(), target)
    }

    #[test]
    fn relative_target_joins_the_link_directory() {
        assert_eq!(
            join("/p/node_modules/.bin/x", b"../semver/bin/semver.js").as_deref(),
            Some(b"/p/node_modules/.bin/../semver/bin/semver.js".as_slice())
        );
    }

    #[test]
    fn absolute_target_is_unchanged() {
        assert_eq!(
            join("/p/.bin/x", b"/abs/cli.js").as_deref(),
            Some(b"/abs/cli.js".as_slice())
        );
    }

    #[test]
    fn link_in_root() {
        assert_eq!(join("/x", b"t").as_deref(), Some(b"/t".as_slice()));
    }

    #[test]
    fn relative_link_path() {
        assert_eq!(
            join(".bin/x", b"../a").as_deref(),
            Some(b".bin/../a".as_slice())
        );
    }

    #[test]
    fn link_with_no_slash() {
        assert_eq!(join("x", b"a").as_deref(), Some(b"./a".as_slice()));
    }

    #[test]
    fn link_path_with_trailing_slash() {
        assert_eq!(join("/a/", b"t").as_deref(), Some(b"/a/t".as_slice()));
    }

    #[test]
    fn empty_target() {
        assert_eq!(join("/a/x", b""), None);
    }

    #[test]
    fn target_containing_nul() {
        assert_eq!(join("/a/x", b"a\0b"), None);
    }
}
