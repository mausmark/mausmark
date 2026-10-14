// Source -> native AST (or source -> HTML with --html) against source -> distinct
// destination memcpy, with the same document boundaries on both sides. Inputs,
// destinations, output, and arena are allocated before timing; each iteration
// visits every document once. The copy is a hot-cache floor, not a parse target.
//
//   ./build.sh bench-ast-batch -- [--cm] --list=path/to/files.txt
//   ./build.sh bench-ast-batch -- [--cm] [--html] file.md [file.md ...]
//
// The list contains one path per line (the pinned corpus files.txt files use
// absolute paths). Each result is the median of five ~250-ms repetitions.
#include "base.h"
#include "parser.h"
#include "document.c"
#include "parser.c"
#include "formatter.c"
#include "render.c"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

typedef struct { u8 *src, *dst; isize len; } Input;
static volatile u32 sink;

static u64 ast_hash(const Input *in, isize count, void *arena, isize size, MmDialect dialect) {
    u64 hash = 14695981039346656037ULL;
    for (isize j = 0; j < count; ++j) {
        MmDoc *d = mm_parse((String){in[j].src, in[j].len}, arena, size, dialect);
        if (!d) { fprintf(stderr, "parse failed on document %lld\n", (long long)j); exit(1); }
        hash = (hash ^ (u64)d->node_count) * 1099511628211ULL;
        for (isize k = 0; k < d->node_count; ++k) {
            const MmNode *node = d->nodes + k;
            // Hash logical fields, not potentially unspecified struct padding.
            u64 fields[] = {node->type, node->level, (u16)node->aux,
                            (u32)node->skip, node->text_off, node->text_len};
            for (isize f = 0; f < countof(fields); ++f)
                hash = (hash ^ fields[f]) * 1099511628211ULL;
        }
    }
    return hash;
}

static double seconds(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec * 1e-9;
}

static int cmp_double(const void *pa, const void *pb) {
    double a = *(const double *)pa, b = *(const double *)pb;
    return (a > b) - (a < b);
}

static int add_file(Input **in, isize *count, isize *cap, const char *path, isize *bytes, isize *largest) {
    FILE *f = fopen(path, "rb");
    if (!f) { fprintf(stderr, "cannot open %s\n", path); return 0; }
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return 0; }
    long n = ftell(f);
    if (n < 0 || fseek(f, 0, SEEK_SET) != 0) { fclose(f); return 0; }
    // An empty document still needs a valid byte buffer. It takes part in the
    // batch, just as it does in a real per-file parse.
    u8 *src = malloc((size_t)n + 1), *dst = malloc((size_t)n + 1);
    if (!src || !dst || fread(src, 1, (size_t)n, f) != (size_t)n) {
        fclose(f); free(src); free(dst); return 0;
    }
    fclose(f);
    if (*count == *cap) {
        isize next = *cap ? *cap * 2 : 64;
        Input *grown = realloc(*in, (size_t)next * sizeof(Input));
        if (!grown) { free(src); free(dst); return 0; }
        *in = grown; *cap = next;
    }
    (*in)[(*count)++] = (Input){src, dst, (isize)n};
    *bytes += n;
    if (n > *largest) *largest = n;
    return 1;
}

static int add_list(Input **in, isize *count, isize *cap, const char *path, isize *bytes, isize *largest) {
    FILE *f = fopen(path, "rb");
    if (!f) { fprintf(stderr, "cannot open list %s\n", path); return 0; }
    char *line = NULL;
    size_t size = 0;
    int ok = 1;
    for (;;) {
        ssize_t n = getline(&line, &size, f);
        if (n < 0) break;
        while (n > 0 && (line[n - 1] == '\n' || line[n - 1] == '\r')) line[--n] = 0;
        if (n && !add_file(in, count, cap, line, bytes, largest)) { ok = 0; break; }
    }
    free(line);
    if (ferror(f)) ok = 0;
    fclose(f);
    return ok;
}

static void parse_batch(const Input *in, isize count, void *arena, isize size, MmDialect dialect) {
    for (isize j = 0; j < count; ++j) {
        MmDoc *d = mm_parse((String){in[j].src, in[j].len}, arena, size, dialect);
        if (!d) { fprintf(stderr, "parse failed on document %lld\n", (long long)j); exit(1); }
        sink += (u32)d->node_count;
    }
}

static void html_batch(const Input *in, isize count, void *arena, isize size,
                       MmDialect dialect, char *out, isize out_cap) {
    for (isize j = 0; j < count; ++j) {
        MmDoc *d = mm_parse((String){in[j].src, in[j].len}, arena, size, dialect);
        if (!d) { fprintf(stderr, "parse failed on document %lld\n", (long long)j); exit(1); }
        isize n = mm_render_html(d, out, out_cap, MM_HTML_FRAGMENT);
        if (n < 0) { fprintf(stderr, "render failed on document %lld\n", (long long)j); exit(1); }
        sink += (u32)n;
        __asm__ volatile("" : : "r"(out) : "memory");
    }
}

static void copy_batch(const Input *in, isize count) {
    for (isize j = 0; j < count; ++j) {
        memcpy(in[j].dst, in[j].src, (size_t)in[j].len);
        // Force each copy to happen, including all but the last iteration.
        __asm__ volatile("" : : "r"(in[j].dst) : "memory");
    }
}

static double measure(const Input *in, isize count, void *arena, isize size,
                      MmDialect dialect, int mode, char *out, isize out_cap) {
    long iterations = 1;
    for (;;) {
        double start = seconds();
        for (long i = 0; i < iterations; ++i) {
            if (mode == 1) parse_batch(in, count, arena, size, dialect);
            else if (mode == 2) html_batch(in, count, arena, size, dialect, out, out_cap);
            else copy_batch(in, count);
        }
        double elapsed = seconds() - start;
        if (elapsed >= 0.05) {
            iterations = (long)((double)iterations * (0.25 / elapsed)) + 1;
            break;
        }
        iterations *= 2;
    }
    double samples[5];
    for (int r = 0; r < 5; ++r) {
        double start = seconds();
        for (long i = 0; i < iterations; ++i) {
            if (mode == 1) parse_batch(in, count, arena, size, dialect);
            else if (mode == 2) html_batch(in, count, arena, size, dialect, out, out_cap);
            else copy_batch(in, count);
        }
        samples[r] = (seconds() - start) / (double)iterations;
    }
    qsort(samples, 5, sizeof(double), cmp_double);
    return samples[2];
}

int main(int argc, char **argv) {
    Input *in = NULL;
    isize count = 0, cap = 0, bytes = 0, largest = 0;
    MmDialect dialect = MM_DIALECT_MARKDOWN;
    int hash_only = 0;
    int stats_only = 0;
    int html = 0;
    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--cm")) dialect = MM_DIALECT_COMMONMARK;
        else if (!strcmp(argv[i], "--hash")) hash_only = 1;
        else if (!strcmp(argv[i], "--stats")) stats_only = 1;
        else if (!strcmp(argv[i], "--html")) html = 1;
        else if (!strncmp(argv[i], "--list=", 7)) {
            if (!add_list(&in, &count, &cap, argv[i] + 7, &bytes, &largest)) return 1;
        } else if (!add_file(&in, &count, &cap, argv[i], &bytes, &largest)) return 1;
    }
    if (!count) { fprintf(stderr, "provide files or --list=path\n"); return 1; }
    isize arena_size = largest * 128 + (1 << 20);
    void *arena = malloc((size_t)arena_size);
    if (!arena) return 1;
    if (hash_only) {
        printf("%lld docs, %lld bytes, AST hash %016llx\n", (long long)count,
               (long long)bytes, (unsigned long long)ast_hash(in, count, arena, arena_size, dialect));
        return 0;
    }
    if (stats_only) {
#ifdef BENCH_STATS
        parse_batch(in, count, arena, arena_size, dialect);
        printf("%lld docs, %lld bytes: %llu nonempty link labels, "
               "%llu direct text labels (%llu label bytes)\n",
               (long long)count, (long long)bytes,
               (unsigned long long)g_bstat.link_labels,
               (unsigned long long)g_bstat.link_plain,
               (unsigned long long)g_bstat.link_plain_bytes);
        printf("text runs: %llu total, %llu single-line leaf, %llu no cut, "
               "%llu one cut, %llu multiple cuts; %llu cuts across %llu bytes; "
               "%llu first-newline queries repeat leaf classification\n",
               (unsigned long long)g_bstat.text_runs,
               (unsigned long long)g_bstat.text_single,
               (unsigned long long)g_bstat.text_no_cut,
               (unsigned long long)g_bstat.text_one_cut,
               (unsigned long long)g_bstat.text_many_cuts,
               (unsigned long long)g_bstat.text_cuts,
               (unsigned long long)g_bstat.text_cut_bytes,
               (unsigned long long)g_bstat.text_first_repeat);
        return 0;
#else
        fprintf(stderr, "--stats requires ./build.sh bench-ast-batch --stats -- --stats ...\n");
        return 1;
#endif
    }
    isize out_cap = largest * 8 + 4096;
    char *out = html ? malloc((size_t)out_cap) : NULL;
    if (html && !out) return 1;
    if (html) html_batch(in, count, arena, arena_size, dialect, out, out_cap);
    else parse_batch(in, count, arena, arena_size, dialect);
    copy_batch(in, count);
    for (isize i = 0; i < count; ++i)
        if (memcmp(in[i].src, in[i].dst, (size_t)in[i].len)) return 1;

    double ast = measure(in, count, arena, arena_size, dialect, html ? 2 : 1, out, out_cap);
    double cp = measure(in, count, arena, arena_size, dialect, 0, out, out_cap);
    // Validate actual destination contents after the timed copies too.
    for (isize i = 0; i < count; ++i)
        if (memcmp(in[i].src, in[i].dst, (size_t)in[i].len)) return 1;
    printf("%lld docs, %lld bytes: %s %.3f ms/batch (%.3f us/doc), "
           "memcpy %.3f ms/batch (%.3f us/doc), %.1fx\n",
           (long long)count, (long long)bytes, html ? "HTML" : "AST",
           ast * 1e3, ast * 1e6 / (double)count,
           cp * 1e3, cp * 1e6 / (double)count, ast / cp);
    for (isize i = 0; i < count; ++i) { free(in[i].src); free(in[i].dst); }
    free(in); free(arena); free(out);
    return 0;
}
