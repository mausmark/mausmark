// Platform services: depends on base.h + os.h, never parser or consumers.
// The runtime's only file that includes OS headers. On macOS these
// resolve to libSystem's syscall wrappers (raw syscalls are unsupported on
// darwin); the freestanding core does not use those wrappers.
#include <sys/mman.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>

void *os_alloc(isize size) {
    void *ptr = mmap(NULL, (size_t)size, PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    return ptr == MAP_FAILED ? NULL : ptr;
}

void os_free(void *ptr, isize size) {
    if (ptr) munmap(ptr, (size_t)size);
}

void os_decommit(void *ptr, isize size) {
    // Darwin: MADV_FREE is the effective decommit (MADV_DONTNEED is a no-op on
    // mach VM). The mapping is kept; pages become reclaimable under memory
    // pressure. Contents are NOT zeroed — a page not yet reclaimed keeps its old
    // bytes on the next write, so a reused arena must overwrite before reading
    // (arena_alloc zeroes; arena_alloc_nozero callers write every byte first).
    if (ptr && size > 0) madvise(ptr, (size_t)size, MADV_FREE);
}

static int file_fd(File f) { return (int)f.v - 1; }

// open(2) needs a NUL-terminated path; the terminator exists only here, on
// this stack copy, right before the syscall.
static File os_open_flags(String path, int flags, int mode) {
    File h = {0};
    char buf[1024];
    if (path.len <= 0 || path.len >= countof(buf)) return h;
    mem_copy(buf, path.data, path.len);
    buf[path.len] = '\0';
    int fd = open(buf, flags, mode);
    if (fd != -1) h.v = (u64)fd + 1;
    return h;
}

File os_open_read(String path) {
    return os_open_flags(path, O_RDONLY, 0);
}

File os_create(String path) {
    return os_open_flags(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
}

String os_map_read(File f) {
    String s = {0};
    struct stat st;
    if (fstat(file_fd(f), &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0) return s;
    void *p = mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, file_fd(f), 0);
    if (p == MAP_FAILED) return s;
    s.data = p;
    s.len = (isize)st.st_size;
    return s;
}

isize os_read(File f, u8 *buf, isize cap) {
    for (;;) {
        ssize_t n = read(file_fd(f), buf, (size_t)cap);
        if (n >= 0) return (isize)n;
        if (errno != EINTR) return -1;
    }
}

b32 os_write(File f, String s) {
    isize off = 0;
    while (off < s.len) {
        ssize_t n = write(file_fd(f), s.data + off, (size_t)(s.len - off));
        if (n < 0) {
            if (errno == EINTR) continue;
            return 0;
        }
        off += (isize)n;
    }
    return 1;
}

void os_close(File f) {
    if (file_valid(f)) close(file_fd(f));
}
