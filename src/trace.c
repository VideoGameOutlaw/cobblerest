/* Trace recorder and offline job analyser. */
#include "kernel.h"

#include <string.h>

static cr_trace_event *trace_buf;
static size_t trace_cap, trace_len, trace_dropped;

void cr_trace_start(cr_trace_event *buf, size_t capacity)
{
    trace_buf = buf;
    trace_cap = capacity;
    trace_len = 0;
    trace_dropped = 0;
}

void cr_trace_stop(void) { trace_cap = trace_len; }
size_t cr_trace_count(void) { return trace_len; }
size_t cr_trace_dropped(void) { return trace_dropped; }
const cr_trace_event *cr_trace_events(void) { return trace_buf; }

static void trace_at(uint64_t time, unsigned type, unsigned task, uint32_t a, uint32_t b)
{
    if (!trace_buf)
        return;
    if (trace_len >= trace_cap) {
        trace_dropped++;
        return;
    }
    cr_trace_event *e = &trace_buf[trace_len++];
    e->time = time;
    e->type = (uint8_t)type;
    e->task = (uint16_t)task;
    e->a = a;
    e->b = b;
}

void cr__trace(unsigned type, unsigned task, uint32_t a, uint32_t b)
{
    trace_at(cr_port_timestamp(), type, task, a, b);
}

/* The event is stamped with the nominal release time, which can lie before
 * the moment the task got to record it. */
void cr_trace_release(uint32_t nominal_tick, uint32_t job)
{
    uint64_t at = (uint64_t)(uint32_t)(nominal_tick - cr__k.cfg.start_tick) * cr__k.cfg.subticks_per_tick;
    trace_at(at, CR_TR_RELEASE, cr__k.current ? cr__k.current->id : 0xFFFFu, nominal_tick, job);
}

void cr_trace_done(uint32_t job) { cr__trace(CR_TR_DONE, cr__k.current ? cr__k.current->id : 0xFFFFu, job, 0); }

const char *cr_trace_type_name(unsigned type)
{
    static const char *const names[CR_TR_COUNT] = {"switch", "ready", "block",  "prio",  "release",
                                                   "done",   "irq",   "lock",   "unlock"};
    return type < CR_TR_COUNT ? names[type] : "?";
}

uint64_t cr_trace_hash(void)
{
    uint64_t h = 0xcbf29ce484222325ull;
    for (size_t i = 0; i < trace_len; i++) {
        const cr_trace_event *e = &trace_buf[i];
        uint64_t words[4] = {e->time, ((uint64_t)e->type << 16) | e->task, e->a, e->b};
        for (int w = 0; w < 4; w++)
            for (int k = 0; k < 8; k++) {
                h ^= (words[w] >> (8 * k)) & 0xFFu;
                h *= 0x100000001b3ull;
            }
    }
    return h;
}

/* Response time of a job: from its nominal release (the RELEASE event time)
 * to the matching DONE event. */
void cr_analyse_jobs(const cr_trace_event *ev, size_t n, const uint64_t *deadlines,
                     cr_job_stats *out, size_t ntasks)
{
    uint64_t release_at[CR_MAX_TASKS] = {0};
    memset(out, 0, ntasks * sizeof *out);
    for (size_t i = 0; i < ntasks; i++)
        out[i].min_response = UINT64_MAX;
    for (size_t i = 0; i < n; i++) {
        const cr_trace_event *e = &ev[i];
        if (e->task >= ntasks || e->task >= CR_MAX_TASKS)
            continue;
        cr_job_stats *s = &out[e->task];
        if (e->type == CR_TR_RELEASE) {
            release_at[e->task] = e->time;
            s->released++;
        } else if (e->type == CR_TR_DONE && s->released > s->completed) {
            uint64_t r = e->time - release_at[e->task];
            s->completed++;
            if (s->completed == 1)
                s->first_response = r;
            if (r > s->max_response)
                s->max_response = r;
            if (r < s->min_response)
                s->min_response = r;
            s->sum_response += r;
            if (deadlines && deadlines[e->task] && r > deadlines[e->task])
                s->misses++;
        }
    }
    for (size_t i = 0; i < ntasks; i++)
        if (out[i].completed == 0)
            out[i].min_response = 0;
}
