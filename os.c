#include <sys/mman.h>

void *os_alloc(isize size) {
    void *ptr = mmap(NULL, (size_t)size, PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    return ptr == MAP_FAILED ? NULL : ptr;
}

void os_free(void *ptr, isize size) {
    if (ptr) munmap(ptr, (size_t)size);
}
