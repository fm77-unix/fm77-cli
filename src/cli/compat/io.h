/*
 * fm77-cli: minimal <io.h> compatibility shim for POSIX hosts.
 *
 * The original emulator framework (Takeda.Toshiya's skeleton) includes
 * <io.h> unconditionally for a handful of MSVC runtime helpers.  This
 * header is found first via the compiler include path on macOS/Linux and
 * maps those helpers to their POSIX equivalents.  It is never used in
 * Windows builds.
 */
#ifndef FM77CLI_COMPAT_IO_H
#define FM77CLI_COMPAT_IO_H

#include <unistd.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <strings.h>

/* MSVC-style access() flags are the same values on POSIX. */
#ifndef _access
#define _access path_access
#endif

static inline int path_access(const char *path, int mode)
{
    return access(path, mode);
}

#ifndef _chmod
#define _chmod chmod
#endif
#ifndef _unlink
#define _unlink unlink
#endif

#endif /* FM77CLI_COMPAT_IO_H */
