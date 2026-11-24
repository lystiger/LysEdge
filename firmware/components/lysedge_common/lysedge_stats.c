#include "lysedge_stats.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int cmp_double(const void *a, const void *b)
{
    double da = *(const double *)a;
    double db = *(const double *)b;
    return (da > db) - (da < db);
}

static double percentile_r7(const double *sorted, size_t n, double p)
{
    if (n == 0) return 0.0;
    if (n == 1) return sorted[0];
    double idx = (p / 100.0) * (double)(n - 1);
    size_t lo = (size_t)floor(idx);
    size_t hi = (size_t)ceil(idx);
    if (hi >= n) hi = n - 1;
    double frac = idx - (double)lo;
    return sorted[lo] * (1.0 - frac) + sorted[hi] * frac;
}

void lysedge_compute_stats(const double *samples, size_t n, size_t warmup_n, lysedge_stats_t *out)
{
    out->n = n;
    out->warmup_n = warmup_n;
    if (n == 0 || !samples) {
        out->min = out->p50 = out->p95 = out->p99 = out->max = out->mean = out->stddev = 0.0;
        return;
    }
    double *sorted = (double *)malloc(n * sizeof(double));
    if (!sorted) {
        out->min = out->p50 = out->p95 = out->p99 = out->max = out->mean = out->stddev = 0.0;
        return;
    }
    memcpy(sorted, samples, n * sizeof(double));
    qsort(sorted, n, sizeof(double), cmp_double);

    double sum = 0.0;
    for (size_t i = 0; i < n; i++) {
        sum += sorted[i];
    }
    double mean = sum / (double)n;
    double var_sum = 0.0;
    for (size_t i = 0; i < n; i++) {
        double d = sorted[i] - mean;
        var_sum += d * d;
    }
    double stddev = (n > 1) ? sqrt(var_sum / (double)(n - 1)) : 0.0;

    out->min = sorted[0];
    out->p50 = percentile_r7(sorted, n, 50.0);
    out->p95 = percentile_r7(sorted, n, 95.0);
    out->p99 = percentile_r7(sorted, n, 99.0);
    out->max = sorted[n - 1];
    out->mean = mean;
    out->stddev = stddev;
    free(sorted);
}

int lysedge_format_stats_json(char *buf, size_t buf_len, const lysedge_stats_t *st, const char *unit)
{
    return snprintf(
        buf, buf_len,
        "{\"n\":%u,\"warmup_n\":%u,\"unit\":\"%s\",\"method\":\"linear_r7_sample_stddev\","
        "\"min\":%.4f,\"p50\":%.4f,\"p95\":%.4f,\"p99\":%.4f,\"max\":%.4f,\"mean\":%.4f,\"stddev\":%.4f}",
        (unsigned)st->n, (unsigned)st->warmup_n, unit,
        st->min, st->p50, st->p95, st->p99, st->max, st->mean, st->stddev);
}

char *lysedge_format_stats_with_samples_alloc(const lysedge_stats_t *st,
                                              const double *samples,
                                              const char *unit,
                                              int sample_decimals)
{
    if (sample_decimals < 0) sample_decimals = 0;
    if (sample_decimals > 6) sample_decimals = 6;
    size_t cap = 320 + (st ? st->n : 0) * 20;
    char *buf = (char *)malloc(cap);
    if (!buf) return NULL;

    size_t pos = 0;
    pos += (size_t)snprintf(
        buf + pos, cap - pos,
        "{\"n\":%u,\"warmup_n\":%u,\"unit\":\"%s\",\"method\":\"linear_r7_sample_stddev\","
        "\"min\":%.4f,\"p50\":%.4f,\"p95\":%.4f,\"p99\":%.4f,\"max\":%.4f,\"mean\":%.4f,\"stddev\":%.4f,"
        "\"samples\":[",
        (unsigned)st->n, (unsigned)st->warmup_n, unit,
        st->min, st->p50, st->p95, st->p99, st->max, st->mean, st->stddev);

    if (samples && st->n > 0) {
        for (size_t i = 0; i < st->n; i++) {
            if (pos + 32 >= cap) {
                cap *= 2;
                char *nb = (char *)realloc(buf, cap);
                if (!nb) {
                    free(buf);
                    return NULL;
                }
                buf = nb;
            }
            pos += (size_t)snprintf(buf + pos, cap - pos, "%s%.*f",
                                    i == 0 ? "" : ",", sample_decimals, samples[i]);
        }
    }
    snprintf(buf + pos, cap - pos, "]}");
    return buf;
}
