#pragma once
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#define HAS_FLOAT           1
#define HAS_TIME_H          0
#define USE_CLOCK           0
#define HAS_STDIO           1
#define HAS_PRINTF          1
#define SEED_METHOD         SEED_VOLATILE
#define MEM_METHOD          MEM_MALLOC
#define MULTITHREAD         1
#define MAIN_HAS_NOARGC     1
#define MAIN_HAS_NORETURN   0
#define TOTAL_DATA_SIZE     2000

typedef signed short   ee_s16;
typedef unsigned short ee_u16;
typedef signed int     ee_s32;
typedef double         ee_f32;
typedef unsigned char  ee_u8;
typedef unsigned int   ee_u32;
typedef uintptr_t      ee_ptr_int;
typedef size_t         ee_size_t;

#define align_mem(x) (void *)(4 + (((ee_ptr_int)(x)-1) & ~3))

typedef uint64_t CORE_TICKS;
#define EE_TICKS_PER_SEC 1000000ULL

typedef struct CORE_PORTABLE_S {
    ee_u8 portable_id;
} core_portable;

#define COMPILER_VERSION "GCC " __VERSION__
#define COMPILER_FLAGS   "-O2 (ESP-IDF v5.5.3)"
#define MEM_LOCATION     "HEAP (Internal SRAM)"

extern ee_u32 default_num_contexts;

void portable_init(core_portable *p, int *argc, char *argv[]);
void portable_fini(core_portable *p);
void *portable_malloc(ee_size_t size);
void portable_free(void *p);
void start_time(void);
void stop_time(void);
CORE_TICKS get_time(void);
double time_in_secs(CORE_TICKS ticks);
ee_s32 get_seed_32(int i);
