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
 * Modifies `samples` in place by sorting. */
void lysedge_compute_stats(double *samples, size_t n, size_t warmup_n, lysedge_stats_t *out);

/* Formats a lysedge_stats_t object as JSON into buf, returning bytes written. */
int lysedge_format_stats_json(char *buf, size_t buf_len, const lysedge_stats_t *st, const char *unit);

#ifdef __cplusplus
}
#endif
