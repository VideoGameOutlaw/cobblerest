/* Trace JSON writer. Kernel object ids are the scenario index + 1 (id 0 is
 * the timer service semaphore, created first by cr_kernel_init).
 * Times are integers in subticks; nothing depends on libm. */
#include "sim.h"

static void str(FILE *f, const char *s)
{
    fputc('"', f);
    for (; *s; s++) {
        if (*s == '"' || *s == '\\')
            fputc('\\', f);
        if ((unsigned char)*s >= 0x20)
            fputc(*s, f);
    }
    fputc('"', f);
}

static const char *protocol_name(unsigned p)
{
    return p == CR_MUTEX_INHERIT ? "inherit" : p == CR_MUTEX_CEILING ? "ceiling" : "none";
}

void sc_write_json(FILE *f, const sc_scenario *sc, const sc_result *res, const sc_rta *rta,
                   const cr_trace_event *ev, size_t n, uint64_t seed)
{
    static const char *const kinds[] = {"mutex", "sem", "queue", "event"};
    fprintf(f, "{\"format\":\"cobblerest-trace-1\",\"scenario\":");
    str(f, sc->name);
    fprintf(f, ",\"seed\":%llu,\"subticks_per_tick\":%u,\"ticks\":%u,\"tickless\":%d,\"slice\":%u,",
            (unsigned long long)seed, sc->spt, sc->ticks, sc->tickless, sc->slice);
    fprintf(f, "\"switch_method\":\"%s\",\"switches\":%llu,\"tick_irqs\":%llu,\"dropped\":%zu,\n",
            cr_sim_switch_method(), (unsigned long long)res->kstats.switches,
            (unsigned long long)res->kstats.tick_irqs, res->dropped);
    fprintf(f, "\"tasks\":[\n");
    for (unsigned i = 0; i < sc->ntasks; i++) {
        const sc_task *t = &sc->tasks[i];
        const cr_job_stats *s = &res->stats[i];
        fprintf(f, "  {\"id\":%u,\"name\":", res->task_id[i]);
        str(f, t->name);
        fprintf(f,
                ",\"prio\":%u,\"period\":%u,\"offset\":%u,\"deadline\":%u,\"released\":%u,\"completed\":%u,"
                "\"first_response\":%llu,\"max_response\":%llu,\"misses\":%u,\"timeouts\":%u",
                t->prio, t->period, t->offset, t->deadline, s->released, s->completed,
                (unsigned long long)s->first_response, (unsigned long long)s->max_response, s->misses,
                res->timeouts[i]);
        if (rta && rta[i].periodic) {
            fprintf(f, ",\"rta\":{\"C\":%u,\"T\":%u,\"D\":%u,", rta[i].task.C, rta[i].task.T, rta[i].task.D);
            if (rta[i].task.B == RTA_UNBOUNDED)
                fprintf(f, "\"B\":null,");
            else
                fprintf(f, "\"B\":%u,", rta[i].task.B);
            if (rta[i].R)
                fprintf(f, "\"R\":%llu,", (unsigned long long)rta[i].R);
            else
                fprintf(f, "\"R\":null,");
            fprintf(f, "\"applicable\":%s}", rta[i].applicable ? "true" : "false");
        }
        fprintf(f, "}%s\n", i + 1 < sc->ntasks ? "," : "");
    }
    fprintf(f, "],\n\"objects\":[");
    for (unsigned i = 0; i < sc->nobjs; i++) {
        fprintf(f, "%s{\"id\":%u,\"kind\":\"%s\",\"name\":", i ? "," : "", i + 1, kinds[sc->objs[i].kind]);
        str(f, sc->objs[i].name);
        if (sc->objs[i].kind == SC_MUTEX)
            fprintf(f, ",\"protocol\":\"%s\"", protocol_name(sc->objs[i].protocol));
        fprintf(f, "}");
    }
    fprintf(f, "],\n\"event_types\":[");
    for (unsigned t = 0; t < CR_TR_COUNT; t++)
        fprintf(f, "%s\"%s\"", t ? "," : "", cr_trace_type_name(t));
    fprintf(f, "],\n\"events\":[\n");
    for (size_t i = 0; i < n; i++)
        fprintf(f, "[%llu,%u,%u,%u,%u]%s", (unsigned long long)ev[i].time, ev[i].type, ev[i].task, ev[i].a,
                ev[i].b, i + 1 < n ? (i % 8 == 7 ? ",\n" : ",") : "\n");
    fprintf(f, "]}\n");
}
