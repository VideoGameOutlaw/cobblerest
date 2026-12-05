/* cobblerest-sim scenario.cfg [--seed N] [--trace out.json] [--ticks N] [--protocol none|inherit|ceiling]
 * Runs a scenario on the host port and prints per-task response times. */
#include "sim.h"

#include <stdlib.h>
#include <string.h>

static cr_trace_event events[1 << 18];

static void usage(void)
{
    fprintf(stderr, "usage: cobblerest-sim scenario.cfg [--seed N] [--trace out.json] [--ticks N]\n"
                    "                      [--protocol none|inherit|ceiling] [--tickless]\n");
    exit(2);
}

static void ticks_str(char *buf, size_t len, uint64_t sub, uint32_t spt)
{
    snprintf(buf, len, "%llu.%0*llu", (unsigned long long)(sub / spt), spt >= 100 ? 3 : spt > 10 ? 2 : 1,
             (unsigned long long)(spt >= 100 ? (sub % spt) * 1000 / spt
                                  : spt > 10 ? (sub % spt) * 100 / spt : (sub % spt) * 10 / spt));
}

int main(int argc, char **argv)
{
    const char *cfg = NULL, *trace = NULL, *protocol = NULL;
    uint64_t seed = 1;
    long ticks = -1;
    int tickless = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--seed") && i + 1 < argc)
            seed = strtoull(argv[++i], NULL, 0);
        else if (!strcmp(argv[i], "--trace") && i + 1 < argc)
            trace = argv[++i];
        else if (!strcmp(argv[i], "--ticks") && i + 1 < argc)
            ticks = strtol(argv[++i], NULL, 0);
        else if (!strcmp(argv[i], "--protocol") && i + 1 < argc)
            protocol = argv[++i];
        else if (!strcmp(argv[i], "--tickless"))
            tickless = 1;
        else if (argv[i][0] == '-' || cfg)
            usage();
        else
            cfg = argv[i];
    }
    if (!cfg)
        usage();
    static sc_scenario sc;
    char err[256];
    if (sc_parse_file(cfg, &sc, err, sizeof err)) {
        fprintf(stderr, "%s: %s\n", cfg, err);
        return 2;
    }
    if (ticks > 0)
        sc.ticks = (uint32_t)ticks;
    if (tickless)
        sc.tickless = 1;
    if (protocol) {
        unsigned p = !strcmp(protocol, "none") ? CR_MUTEX_NONE : !strcmp(protocol, "ceiling") ? CR_MUTEX_CEILING
                                                                                               : CR_MUTEX_INHERIT;
        if (p == CR_MUTEX_INHERIT && strcmp(protocol, "inherit") != 0)
            usage();
        for (unsigned i = 0; i < sc.nobjs; i++)
            if (sc.objs[i].kind == SC_MUTEX)
                sc.objs[i].protocol = p;
    }
    static sc_result res;
    static sc_rta rta[SC_MAX_TASKS];
    sc_run(&sc, seed, events, sizeof events / sizeof events[0], &res);
    sc_analyse(&sc, rta);
    printf("scenario %s: %u ticks, seed %llu, %zu events, %llu switches, %llu tick interrupts (%s)\n", sc.name,
           sc.ticks, (unsigned long long)seed, res.events, (unsigned long long)res.kstats.switches,
           (unsigned long long)res.kstats.tick_irqs, cr_sim_switch_method());
    printf("%-12s %4s %6s %6s %5s %10s %10s %10s %6s\n", "task", "prio", "jobs", "done", "miss", "first", "worst",
           "rta R", "tmo");
    for (unsigned i = 0; i < sc.ntasks; i++) {
        const cr_job_stats *s = &res.stats[i];
        char first[32], worst[32], r[32];
        ticks_str(first, sizeof first, s->first_response, sc.spt);
        ticks_str(worst, sizeof worst, s->max_response, sc.spt);
        if (!rta[i].periodic)
            snprintf(r, sizeof r, "-");
        else if (!rta[i].applicable)
            snprintf(r, sizeof r, "n/a");
        else if (rta[i].task.B == RTA_UNBOUNDED)
            snprintf(r, sizeof r, "unbounded");
        else if (rta[i].R)
            snprintf(r, sizeof r, "%llu", (unsigned long long)rta[i].R);
        else
            snprintf(r, sizeof r, "> D");
        printf("%-12s %4u %6u %6u %5u %10s %10s %10s %6u\n", sc.tasks[i].name, sc.tasks[i].prio, s->released,
               s->completed, s->misses, first, worst, r, res.timeouts[i]);
    }
    if (res.dropped)
        fprintf(stderr, "warning: %zu trace events dropped\n", res.dropped);
    if (trace) {
        FILE *f = fopen(trace, "w");
        if (!f) {
            fprintf(stderr, "cannot write %s\n", trace);
            return 2;
        }
        sc_write_json(f, &sc, &res, rta, cr_trace_events(), res.events, seed);
        fclose(f);
    }
    return 0;
}
