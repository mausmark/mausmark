#ifndef MM_OS_H
#define MM_OS_H

// Platform services over base.h types. No document, parser, or renderer types.
// Unity roots include base.h before this header, then os.c for implementation.

void *os_alloc(isize size);
void os_free(void *ptr, isize size);
// Mark pages reclaimable without unmapping them. Old contents may remain
// until reclamation; overwrite each byte before reading it again.
void os_decommit(void *ptr, isize size);

// Opaque OS file handle. Zero value = invalid (zero-is-initialization, like
// the rest of the project). The stored value is fd + 1 so stdin (fd 0) does
// not collide with the invalid handle.
typedef struct { u64 v; } File;

static inline b32 file_valid(File f) { return f.v != 0; }

#define OS_STDIN  ((File){1})
#define OS_STDOUT ((File){2})
#define OS_STDERR ((File){3})

File  os_open_read(String path);           // invalid handle on failure
File  os_create(String path);              // create/truncate for writing
isize os_read(File f, u8 *buf, isize cap); // 0 = EOF, -1 = error
// Whole regular file, mapped read-only; stays valid after os_close. {0} when f
// is not a regular file, is empty, or the map fails -- fall back to os_read.
String os_map_read(File f);
b32   os_write(File f, String s);          // writes all of s or returns 0
void  os_close(File f);

#endif
