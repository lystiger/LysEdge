#include "coremark.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"

volatile ee_s32 seed1_volatile = 0x0;
volatile ee_s32 seed2_volatile = 0x0;
volatile ee_s32 seed3_volatile = 0x66;
volatile ee_s32 seed4_volatile = 0;
volatile ee_s32 seed5_volatile = 0;

ee_u32 default_num_contexts = 1;

static uint64_t s_start_us = 0;
static uint64_t s_stop_us = 0;

void start_time(void) { s_start_us = (uint64_t)esp_timer_get_time(); }
void stop_time(void)  { s_stop_us  = (uint64_t)esp_timer_get_time(); }
CORE_TICKS get_time(void) { return (CORE_TICKS)(s_stop_us - s_start_us); }
double time_in_secs(CORE_TICKS ticks) { return (double)ticks / (double)EE_TICKS_PER_SEC; }

void *portable_malloc(ee_size_t size)
{
    return heap_caps_malloc(size, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
}

void portable_free(void *p)
{
    heap_caps_free(p);
}

void portable_init(core_portable *p, int *argc, char *argv[])
{
    (void)argc;
    (void)argv;
    p->portable_id = 1;
}

void portable_fini(core_portable *p)
{
    p->portable_id = 0;
}
