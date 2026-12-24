/* Who holds internal RAM when it runs low: a tool, not in a release. Built
 * in only with CONFIG_HEAP_USE_HOOKS=y (docs/lessons-learned.md, "Who holds
 * internal RAM at its lowest"); otherwise this file is empty.
 *
 * Every allocation in internal RAM is kept in a table (in PSRAM) with its
 * size, task and callers. At each new low the table is copied, and a timer
 * logs the copy: the bytes held by each task and place, largest first, for
 * addr2line. */
#include "sdkconfig.h"
#ifdef CONFIG_HEAP_USE_HOOKS

#include <stdio.h>
#include <string.h>

#include "esp_attr.h"
#include "esp_debug_helpers.h"
#include "esp_heap_caps.h"
#include "esp_cpu_utils.h"
#include "esp_log.h"
#include "esp_memory_utils.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define SLOTS  2048 /* a power of 2; two tables of 36 bytes each */
#define PCS    5
#define SKIP   2    /* the hook and heap_caps_* */
#define STEP   2048 /* a new low is worth a copy when this much lower */
#define BELOW  60000
#define TOP    16

typedef struct {
    void *ptr;
    uint32_t size;
    char task[8];
    uint32_t pc[PCS];
} slot_t;

static EXT_RAM_BSS_ATTR slot_t s_live[SLOTS], s_copy[SLOTS];
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static DRAM_ATTR uint32_t s_low = BELOW, s_copy_free, s_copy_ms, s_lost;
static DRAM_ATTR volatile bool s_new, s_busy; /* a copy to log; being logged */

static IRAM_ATTR uint32_t home(const void *p)
{
    return ((uint32_t)p >> 2) * 2654435761u >> 21 & (SLOTS - 1);
}

void esp_heap_trace_alloc_hook(void *ptr, size_t size, uint32_t caps)
{
    (void)caps;
    if (ptr == NULL || !esp_ptr_internal(ptr)) {
        return;
    }
    slot_t e = { .ptr = ptr, .size = size };
    if (!xPortInIsrContext() && xTaskGetSchedulerState() != taskSCHEDULER_NOT_STARTED) {
        const char *name = pcTaskGetName(NULL);
        for (int k = 0; k < 7 && name[k] != '\0'; k++) {
            e.task[k] = name[k];
        }
        esp_backtrace_frame_t f = { 0 };
        esp_backtrace_get_start(&f.pc, &f.sp, &f.next_pc);
        for (int i = 0; i < SKIP + PCS && f.next_pc != 0; i++) {
            if (i >= SKIP) {
                e.pc[i - SKIP] = esp_cpu_process_stack_pc(f.pc);
            }
            if (!esp_backtrace_get_next_frame(&f)) {
                break;
            }
        }
    }
    const uint32_t now_free = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    portENTER_CRITICAL_SAFE(&s_mux);
    uint32_t i = home(ptr), n = 0;
    while (s_live[i].ptr != NULL && s_live[i].ptr != ptr && ++n < SLOTS) {
        i = (i + 1) & (SLOTS - 1);
    }
    if (n < SLOTS) {
        s_live[i] = e;
    } else {
        s_lost++;
    }
    if (now_free + STEP < s_low && !s_busy) {
        s_low = now_free;
        s_copy_free = now_free;
        s_copy_ms = (uint32_t)(esp_timer_get_time() / 1000);
        memcpy(s_copy, s_live, sizeof(s_copy));
        s_new = true;
    }
    portEXIT_CRITICAL_SAFE(&s_mux);
}

/* Before the block goes back to the heap, where another task may get it
 * at once (the heap's own hook comes after): hence the wraps below
 * (--wrap, main/CMakeLists.txt). */
static IRAM_ATTR void drop(void *ptr)
{
    if (ptr == NULL || !esp_ptr_internal(ptr)) {
        return;
    }
    portENTER_CRITICAL_SAFE(&s_mux);
    uint32_t i = home(ptr);
    for (uint32_t n = 0; s_live[i].ptr != NULL && s_live[i].ptr != ptr && n < SLOTS; n++) {
        i = (i + 1) & (SLOTS - 1);
    }
    if (s_live[i].ptr == ptr) {
        /* Taken out, and those after it moved up (linear probing). */
        s_live[i].ptr = NULL;
        for (uint32_t j = (i + 1) & (SLOTS - 1); s_live[j].ptr != NULL; j = (j + 1) & (SLOTS - 1)) {
            const uint32_t h = home(s_live[j].ptr);
            if (((j - h) & (SLOTS - 1)) >= ((j - i) & (SLOTS - 1))) {
                s_live[i] = s_live[j];
                s_live[j].ptr = NULL;
                i = j;
            }
        }
    }
    portEXIT_CRITICAL_SAFE(&s_mux);
}

void __real_heap_caps_free(void *ptr);
void *__real_heap_caps_realloc_base(void *ptr, size_t size, uint32_t caps);

IRAM_ATTR void __wrap_heap_caps_free(void *ptr)
{
    drop(ptr);
    __real_heap_caps_free(ptr);
}

/* The hook above notes the block it ends as, moved or not. */
IRAM_ATTR void *__wrap_heap_caps_realloc_base(void *ptr, size_t size, uint32_t caps)
{
    drop(ptr);
    return __real_heap_caps_realloc_base(ptr, size, caps);
}

/* The copy as lines in the log; it is used up by the summing. */
static void report(void *arg)
{
    (void)arg;
    if (!s_new || (uint32_t)(esp_timer_get_time() / 1000) - s_copy_ms < 5000) {
        return; /* till it has stopped falling */
    }
    slot_t *const c = s_copy;
    portENTER_CRITICAL(&s_mux);
    s_busy = true;
    portEXIT_CRITICAL(&s_mux);
    const uint32_t at = s_copy_ms, left = s_copy_free;
    int n = 0;
    uint32_t all = 0;
    for (int i = 0; i < SLOTS; i++) {
        if (c[i].ptr == NULL) {
            continue;
        }
        all += c[i].size;
        int k = 0;
        while (k < n && (memcmp(c[k].task, c[i].task, sizeof(c[k].task)) != 0 || memcmp(c[k].pc, c[i].pc, sizeof(c[k].pc)) != 0)) {
            k++;
        }
        if (k < n) {
            c[k].size += c[i].size;
            c[k].ptr = (void *)((uintptr_t)c[k].ptr + 1); /* how many */
        } else {
            c[n] = c[i];
            c[n++].ptr = (void *)1;
        }
    }
    ESP_LOGW("memtrace", "Low of %u free at %u ms: %u held in %d places, %u lost", (unsigned)left, (unsigned)at,
             (unsigned)all, n, (unsigned)s_lost);
    for (int t = 0; t < TOP && t < n; t++) {
        int m = 0;
        for (int k = 1; k < n; k++) {
            m = c[k].size > c[m].size ? k : m;
        }
        ESP_LOGW("memtrace", "%u B in %u, %s: %x %x %x %x %x", (unsigned)c[m].size, (unsigned)(uintptr_t)c[m].ptr,
                 c[m].task, (unsigned)c[m].pc[0], (unsigned)c[m].pc[1], (unsigned)c[m].pc[2], (unsigned)c[m].pc[3],
                 (unsigned)c[m].pc[4]);
        c[m].size = 0;
    }
    s_new = false;
    s_busy = false;
}

void memtrace_start(void)
{
    static esp_timer_handle_t t;
    const esp_timer_create_args_t a = { .callback = report, .name = "memtrace" };
    if (esp_timer_create(&a, &t) == ESP_OK) {
        esp_timer_start_periodic(t, 3000000);
    }
}

#endif
