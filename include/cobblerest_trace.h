/* Trace recorder and offline response-time analyser. */
#ifndef COBBLEREST_TRACE_H
#define COBBLEREST_TRACE_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

enum cr_trace_type {
    CR_TR_SWITCH = 0,  /* task = task switched in, a = task switched out */
    CR_TR_READY = 1,   /* task became ready, a = wait result */
    CR_TR_BLOCK = 2,   /* task blocked, a = kind (0 exited, 1 mutex, 2 semaphore, 3 queue send,
                          4 queue receive, 5 event, 6 delay), b = object id */
    CR_TR_PRIO = 3,    /* priority change, a = old, b = new */
    CR_TR_RELEASE = 4, /* job released, a = nominal release tick, b = job number */
    CR_TR_DONE = 5,    /* job completed, a = job number */
    CR_TR_IRQ = 6,     /* simulated interrupt, a = 0 tick / 1 external, b = ticks announced */
    CR_TR_LOCK = 7,    /* mutex acquired, a = mutex id */
    CR_TR_UNLOCK = 8,  /* mutex released, a = mutex id */
    CR_TR_COUNT = 9
};

typedef struct cr_trace_event {
    uint64_t time; /* simulated time in subticks */
    uint32_t a, b;
    uint16_t task;
    uint8_t type;
} cr_trace_event;

/* Records into a caller-supplied ring; events beyond capacity are counted and dropped. */
void cr_trace_start(cr_trace_event *buf, size_t capacity);
void cr_trace_stop(void);
size_t cr_trace_count(void);
size_t cr_trace_dropped(void);
const cr_trace_event *cr_trace_events(void);
const char *cr_trace_type_name(unsigned type);
/* Order-sensitive FNV-1a hash of all recorded events (reproducibility checks). */
uint64_t cr_trace_hash(void);
/* Job markers for response-time analysis. */
void cr_trace_release(uint32_t nominal_tick, uint32_t job);
void cr_trace_done(uint32_t job);

typedef struct cr_job_stats {
    uint32_t released, completed;
    uint64_t max_response; /* subticks, nominal release to completion */
    uint64_t min_response;
    uint64_t sum_response;
    uint64_t first_response;
    uint32_t misses; /* completions later than the deadline */
} cr_job_stats;

/* Computes per-task response times from RELEASE/DONE pairs. deadlines[i] is
 * the relative deadline of task id i in subticks (0 = none). */
void cr_analyse_jobs(const cr_trace_event *ev, size_t n,
                     const uint64_t *deadlines, cr_job_stats *out, size_t ntasks);

#ifdef __cplusplus
}
#endif
#endif
