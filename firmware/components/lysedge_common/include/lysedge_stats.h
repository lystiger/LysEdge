#pragma once
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    size_t n;
    size_t warmup_n;
    double min;
    double p50;
    double p95;
    double p99;
    double max;
    double mean;
    double stddev;
} lysedge_stats_t;

/* Computes min, R-7 linear percentiles (p50/p95/p99), max, mean, sample stddev (ddof=1).
 * Does NOT modify `samples` (sorts an internal temporary copy so original iteration order is preserved). */
void lysedge_compute_stats(const double *samples, size_t n, size_t warmup_n, lysedge_stats_t *out);

/* Formats a lysedge_stats_t object as JSON into buf (without raw sample array). */
int lysedge_format_stats_json(char *buf, size_t buf_len, const lysedge_stats_t *st, const char *unit);

/* Heap-allocates a JSON stats object including the full raw `"samples":[...]` array.
 * Caller must free() the returned pointer. Returns NULL on allocation failure. */
char *lysedge_format_stats_with_samples_alloc(const lysedge_stats_t *st,
                                              const double *samples,
                                              const char *unit,
                                              int sample_decimals);

#ifdef __cplusplus
}
#endif
