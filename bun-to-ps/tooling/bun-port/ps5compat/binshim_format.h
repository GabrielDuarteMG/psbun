/* PS5Term - ps5compat Bun bin shim format, header-only so C and C++ share it. GPL-3.0-or-later.
 *
 * /data on the PS5 is a nullfs where symlink() and link() fail with EOPNOTSUPP, so Bun writes
 * a bin shim where it would create a bin symlink, and posix_spawn (spawn.c) runs the shim's
 * target in bun.elf. The file is 0755 and holds exactly three lines:
 *   #!/usr/bin/env bun
 *   // bun-ps5-bin-shim <target>
 *   require(require("path").resolve(__dirname, "<target>"));
 * <target> is the symlink text Bun would have used (relative to the shim's directory, or
 * absolute): 1 to 1023 bytes, none of '"', '\\', '\n', '\r', NUL. Line 3 only serves
 * "bun ./node_modules/.bin/x"; spawn.c never executes it. */
#ifndef PS5COMPAT_BINSHIM_FORMAT_H
#define PS5COMPAT_BINSHIM_FORMAT_H

#include <stddef.h>
#include <string.h>

#define PS5COMPAT_BIN_SHIM_HEADER "#!/usr/bin/env bun\n// bun-ps5-bin-shim "
#define PS5COMPAT_BIN_SHIM_TARGET_MAX 1023
#define PS5COMPAT_BIN_SHIM_READ_MAX 2048

static inline int ps5compat_bin_shim_valid_target(const char *target, size_t length)
{
    if (length < 1 || length > PS5COMPAT_BIN_SHIM_TARGET_MAX)
        return 0;
    for (size_t i = 0; i < length; i++)
        if (target[i] == '"' || target[i] == '\\' || target[i] == '\n' || target[i] == '\r' ||
            target[i] == '\0')
            return 0;
    return 1;
}

/* Target length on success (*target points into bytes), -1 when bytes are not a shim. */
static inline ptrdiff_t ps5compat_bin_shim_parse_bytes(const void *bytes, size_t size,
                                                       const char **target)
{
    const size_t header = sizeof PS5COMPAT_BIN_SHIM_HEADER - 1;
    if (!bytes || size <= header || memcmp(bytes, PS5COMPAT_BIN_SHIM_HEADER, header))
        return -1;
    const char *start = (const char *)bytes + header;
    size_t rest = size - header;
    const char *end = (const char *)memchr(start, '\n',
                                           rest < PS5COMPAT_BIN_SHIM_TARGET_MAX + 1
                                               ? rest
                                               : PS5COMPAT_BIN_SHIM_TARGET_MAX + 1);
    if (!end || !ps5compat_bin_shim_valid_target(start, (size_t)(end - start)))
        return -1;
    *target = start;
    return end - start;
}

#endif
