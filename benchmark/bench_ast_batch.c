// Batch source -> native AST (or source -> HTML with --html) against source -> distinct
// destination memcpy, with the same document boundaries on both sides. Inputs,
// destinations, output, and arena are allocated before timing; each iteration
// visits every document once. The copy is a hot-cache floor, not a parse target.
//
//   ./build.sh bench-ast-batch -- [--cm] --list=path/to/files.txt
//   ./build.sh bench-ast-batch -- [--cm] [--html] file.md [file.md ...]
//
// The list contains one path per line (the pinned corpus files.txt files use
// absolute paths). Each result is the median of five ~250-ms repetitions.
#ifdef BENCH_STATS
static void observe_arena(void);
#define MM_ARENA_OBSERVE observe_arena
#endif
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

typedef struct { u8 *src, *dst; isize len; void *arena; MmDoc *doc; } Input;
static volatile u32 sink;

static u64 ast_hash(const Input *in, isize count, void *arena, isize size, MmParseMode dialect) {
    u64 hash = 14695981039346656037ULL;
    for (isize j = 0; j < count; ++j) {
        MmDoc *d = mm_parse((String){in[j].src, in[j].len}, arena, size, dialect);
        if (!d) { fprintf(stderr, "parse failed on document %lld\n", (long long)j); exit(1); }
        hash = (hash ^ (u64)d->node_count) * 1099511628211ULL;
        for (isize k = 0; k < d->node_count; ++k) {
            const MmNode *node = d->nodes + k;
            // Hash logical fields, not potentially unspecified struct padding.
            u64 fields[] = {node->type, node->level, (u16)node->aux,
                            (u32)node->skip, node->text_off,
                            mm_has_block_range(node->type) ? node->block_end : node->text_len};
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

#ifdef BENCH_STATS
static const Arena *observed;
static isize peak;

static isize occupied(const Arena *a) {
    return (a->base - (const u8 *)a) + a->size - (a->end - a->ptr);
}

static void observe_arena(void) {
    if (!observed) return;
    // Both headers are aligned: the buffer starts on a 16-byte boundary
    // and its size is a multiple of 64 before the 3:1 split.
    const Arena *scratch = (const Arena *)(observed->base + observed->size);
    isize used = occupied(observed) + occupied(scratch);
    if (used > peak) peak = used;
}

static int memory_batch(const Input *in, isize count, void *arena, isize size, MmParseMode mode) {
    if ((uintptr_t)arena % 16 || size % 64) return 1;
    double *peaks = malloc((size_t)count * sizeof(double));
    double *retained = malloc((size_t)count * sizeof(double));
    if (!peaks || !retained) { free(peaks); free(retained); return 1; }
    isize n = 0, capacity = 0;
    for (isize j = 0; j < count; ++j) {
        String input = {in[j].src, in[j].len};
        observed = arena;
        peak = 0;
        MmDoc *doc = mm_parse(input, arena, size, mode);
        observed = NULL;
        if (!doc || peak < occupied(doc->arena)) {
            fprintf(stderr, "memory probe failed on document %lld\n", (long long)j);
            free(peaks); free(retained); return 1;
        }
        isize live = occupied(doc->arena);
        if (input.len) {
            peaks[n] = (double)peak / (double)input.len;
            retained[n++] = (double)live / (double)input.len;
        }
        // Search in 64-byte steps so neither region loses space to alignment.
        isize lo = 0, hi = size / 64;
        while (hi - lo > 1) {
            isize mid = lo + (hi - lo) / 2;
            if (mm_parse(input, arena, mid * 64, mode)) hi = mid;
            else lo = mid;
        }
        if (hi * 64 > capacity) capacity = hi * 64;
        if (count == 1) printf("peak %lld bytes, retained %lld bytes\n", (long long)peak, (long long)live);
    }
    printf("%lld docs, largest minimum buffer %lld bytes\n", (long long)count, (long long)capacity);
    if (n) {
        qsort(peaks, (size_t)n, sizeof(double), cmp_double);
        qsort(retained, (size_t)n, sizeof(double), cmp_double);
        isize p50 = (n - 1) / 2, p95 = n - 1 - n / 20;
        printf("%lld nonempty docs, p50/p95 peak %.3fx/%.3fx, retained %.3fx/%.3fx\n",
               (long long)n, peaks[p50], peaks[p95], retained[p50], retained[p95]);
    }
    free(peaks); free(retained);
    return 0;
}
#endif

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
    (*in)[(*count)++] = (Input){.src = src, .dst = dst, .len = (isize)n};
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

static void parse_batch(const Input *in, isize count, void *arena, isize size, MmParseMode dialect) {
    for (isize j = 0; j < count; ++j) {
        MmDoc *d = mm_parse((String){in[j].src, in[j].len}, arena, size, dialect);
        if (!d) { fprintf(stderr, "parse failed on document %lld\n", (long long)j); exit(1); }
        sink += (u32)d->node_count;
    }
}

static void html_batch(const Input *in, isize count, void *arena, isize size,
                       MmParseMode dialect, char *out, isize out_cap) {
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

// One arena per document preserves every AST until the timed render batch.
// Unlike the parsing benchmark this reserves capacity per document, so its
// footprint must not be presented as the parser's reused-arena memory usage.
static void prepare_render_batch(Input *in, isize count, MmParseMode dialect) {
    for (isize j = 0; j < count; ++j) {
        isize size = in[j].len * 128 + 65536;
        if (!in[j].arena) in[j].arena = malloc((size_t)size);
        in[j].doc = mm_parse((String){in[j].src, in[j].len}, in[j].arena, size, dialect);
        if (!in[j].doc) { fprintf(stderr, "retained parse failed on document %lld\n", (long long)j); exit(1); }
    }
}

static void render_batch(const Input *in, isize count, char *out, isize out_cap) {
    for (isize j = 0; j < count; ++j) {
        isize n = mm_render_html(in[j].doc, out, out_cap, MM_HTML_FRAGMENT);
        if (n < 0) { fprintf(stderr, "render failed on document %lld\n", (long long)j); exit(1); }
        sink += (u32)n;
        __asm__ volatile("" : : "r"(out) : "memory");
    }
}

static double measure_render(Input *in, isize count, MmParseMode dialect,
                             char *out, isize out_cap, int first, int print_samples) {
    prepare_render_batch(in, count, dialect);
    // Warm-render mode builds caches once. First-render mode reparses before
    // every measured batch, outside the clock; no per-document phase timers.
    if (!first) render_batch(in, count, out, out_cap);
    double samples[5];
    for (int r = 0; r < 5; ++r) {
        double elapsed = 0;
        long batches = 0;
        do {
            if (first) prepare_render_batch(in, count, dialect);
            double start = seconds();
            render_batch(in, count, out, out_cap);
            elapsed += seconds() - start;
            ++batches;
        } while (elapsed < 0.25);
        samples[r] = elapsed / (double)batches;
    }
    if (print_samples) {
        printf("render samples (us/doc):");
        for (int r = 0; r < 5; ++r) printf(" %.6f", samples[r] * 1e6 / (double)count);
        printf("\n");
    }
    qsort(samples, 5, sizeof(double), cmp_double);
    return samples[2];
}

static double measure(const Input *in, isize count, void *arena, isize size,
                      MmParseMode dialect, int mode, char *out, isize out_cap,
                      int print_samples) {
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
    if (print_samples) {
        printf("%s samples (us/doc):", mode == 0 ? "memcpy" : mode == 1 ? "AST" : "HTML");
        for (int r = 0; r < 5; ++r) printf(" %.6f", samples[r] * 1e6 / (double)count);
        printf("\n");
    }
    qsort(samples, 5, sizeof(double), cmp_double);
    return samples[2];
}

int main(int argc, char **argv) {
    Input *in = NULL;
    isize count = 0, cap = 0, bytes = 0, largest = 0;
    MmParseMode dialect = MM_DIALECT_MARKDOWN;
    int hash_only = 0;
    int stats_only = 0;
    int memory = 0;
    int html = 0;
    int print_samples = 0;
    int render_only = 0;
    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--cm")) dialect = MM_DIALECT_COMMONMARK;
        else if (!strcmp(argv[i], "--hash")) hash_only = 1;
        else if (!strcmp(argv[i], "--stats")) stats_only = 1;
        else if (!strcmp(argv[i], "--memory")) memory = 1;
        else if (!strcmp(argv[i], "--html")) html = 1;
        else if (!strcmp(argv[i], "--samples")) print_samples = 1;
        else if (!strcmp(argv[i], "--render-first")) render_only = 1;
        else if (!strcmp(argv[i], "--render-repeat")) render_only = 2;
        else if (!strncmp(argv[i], "--list=", 7)) {
            if (!add_list(&in, &count, &cap, argv[i] + 7, &bytes, &largest)) return 1;
        } else if (!add_file(&in, &count, &cap, argv[i], &bytes, &largest)) return 1;
    }
    if (!count) { fprintf(stderr, "provide files or --list=path\n"); return 1; }
    isize arena_size = largest * 128 + (1 << 20);
    void *arena = malloc((size_t)arena_size);
    if (!arena) return 1;
    if (memory) {
#ifdef BENCH_STATS
        int result = memory_batch(in, count, arena, arena_size, dialect);
        for (isize j = 0; j < count; ++j) { free(in[j].src); free(in[j].dst); }
        free(in); free(arena);
        return result;
#else
        fprintf(stderr, "--memory requires ./build.sh bench-ast-batch --stats -- --memory ...\n");
        return 1;
#endif
    }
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
        printf("inline runs: %llu single-segment, %llu multi-segment zero-copy, "
               "%llu copied (%llu bytes), %llu tokens; %llu plain leaves (%llu bytes)\n",
               (unsigned long long)g_bstat.inline_single,
               (unsigned long long)g_bstat.inline_zero_copy,
               (unsigned long long)g_bstat.inline_copied,
               (unsigned long long)g_bstat.inline_copied_bytes,
               (unsigned long long)g_bstat.inline_tokens,
               (unsigned long long)g_bstat.inline_plain,
               (unsigned long long)g_bstat.inline_plain_bytes);
        printf("matched code spans: %llu; %llu interior tokens skipped\n",
               (unsigned long long)g_bstat.code_spans,
               (unsigned long long)g_bstat.code_inner_tokens);
        printf("paragraph hops: %llu tries, %llu hits, %llu hopped lines, "
               "%llu loop lines, %llu quoted hop lines\n",
               (unsigned long long)g_bstat.hop_tries,
               (unsigned long long)g_bstat.hop_hits,
               (unsigned long long)g_bstat.hop_lines,
               (unsigned long long)g_bstat.hop_loop_lines,
               (unsigned long long)g_bstat.quote_hop_lines);
        return 0;
#else
        fprintf(stderr, "--stats requires ./build.sh bench-ast-batch --stats -- --stats ...\n");
        return 1;
#endif
    }
    // External samplers can observe realistic document boundaries without
    // including memcpy calibration, checksumming, or per-document timers.
    const char *profile_batches = getenv("MAUSMARK_PROF_BATCH");
    if (profile_batches) {
        char *end = NULL;
        long batches = strtol(profile_batches, &end, 10);
        if (!*profile_batches || *end || batches <= 0) {
            fprintf(stderr, "MAUSMARK_PROF_BATCH must be a positive batch count\n");
            return 1;
        }
        for (long i = 0; i < batches; ++i) parse_batch(in, count, arena, arena_size, dialect);
        return 0;
    }
    isize out_cap = largest * 8 + 4096;
    char *out = (html || render_only) ? malloc((size_t)out_cap) : NULL;
    if ((html || render_only) && !out) return 1;
    if (render_only) {
        // Check first/repeated output equivalence before measuring either mode.
        prepare_render_batch(in, count, dialect);
        char *check = malloc((size_t)out_cap);
        if (!check) return 1;
        for (isize j = 0; j < count; ++j) {
            isize a = mm_render_html(in[j].doc, out, out_cap, MM_HTML_FRAGMENT);
            isize b = mm_render_html(in[j].doc, check, out_cap, MM_HTML_FRAGMENT);
            if (a < 0 || b != a || memcmp(out, check, (size_t)a)) return 1;
        }
        free(check);
        double rendered = measure_render(in, count, dialect, out, out_cap, render_only == 1, print_samples);
        printf("%lld docs, %lld bytes: %s render %.3f ms/batch (%.3f us/doc)\n",
               (long long)count, (long long)bytes, render_only == 1 ? "first" : "repeat",
               rendered * 1e3, rendered * 1e6 / (double)count);
        for (isize j = 0; j < count; ++j) { free(in[j].arena); free(in[j].src); free(in[j].dst); }
        free(in); free(arena); free(out);
        return 0;
    }
    if (html) html_batch(in, count, arena, arena_size, dialect, out, out_cap);
    else parse_batch(in, count, arena, arena_size, dialect);
    copy_batch(in, count);
    for (isize i = 0; i < count; ++i)
        if (memcmp(in[i].src, in[i].dst, (size_t)in[i].len)) return 1;

    double ast = measure(in, count, arena, arena_size, dialect, html ? 2 : 1, out, out_cap, print_samples);
    double cp = measure(in, count, arena, arena_size, dialect, 0, out, out_cap, print_samples);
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
