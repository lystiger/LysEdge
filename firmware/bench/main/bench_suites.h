#pragma once
#include <stdint.h>

void bench_run_coremark(void);
void bench_run_memory_bandwidth(void);
void bench_run_allocator_fragmentation(void);
void bench_run_gemm(void);
void bench_run_rtos_latency(void);
void bench_run_radio(void);
void bench_run_sustained(uint32_t duration_sec);
void bench_run_transformer(void);
