/* cobblerest-rta tasks.cfg [--json]
 * Rate-monotonic response-time analysis of the periodic tasks in a scenario
 * file, with blocking terms from the mutexes they share. */
#include "sim.h"

#include <string.h>

int main(int argc, char **argv)
{
    const char *cfg = NULL;
    int json = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--json"))
            json = 1;
        else if (argv[i][0] == '-' || cfg) {
            fprintf(stderr, "usage: cobblerest-rta tasks.cfg [--json]\n");
            return 2;
        } else
            cfg = argv[i];
    }
    if (!cfg) {
        fprintf(stderr, "usage: cobblerest-rta tasks.cfg [--json]\n");
        return 2;
    }
    static sc_scenario sc;
    static sc_rta rta[SC_MAX_TASKS];
    char err[256];
    if (sc_parse_file(cfg, &sc, err, sizeof err)) {
        fprintf(stderr, "%s: %s\n", cfg, err);
        return 2;
    }
    sc_analyse(&sc, rta);
    unsigned n = 0, ok = 0;
    uint64_t u_ppm = 0;
    for (unsigned i = 0; i < sc.ntasks; i++)
        if (rta[i].periodic) {
            n++;
            ok += rta[i].R != 0;
            u_ppm += (uint64_t)rta[i].task.C * 1000000u / rta[i].task.T;
        }
    if (json) {
        printf("{\"scenario\":\"%s\",\"utilisation_ppm\":%llu,\"ll_bound_ppm\":%llu,\"tasks\":[", sc.name,
               (unsigned long long)u_ppm, (unsigned long long)(rta_ll_bound(n) * 1e6 + 0.5));
        int first = 1;
        for (unsigned i = 0; i < sc.ntasks; i++) {
            if (!rta[i].periodic)
                continue;
            const rta_task *t = &rta[i].task;
            printf("%s{\"name\":\"%s\",\"prio\":%u,\"C\":%u,\"T\":%u,\"D\":%u,", first ? "" : ",", sc.tasks[i].name,
                   t->prio, t->C, t->T, t->D);
            first = 0;
            if (t->B == RTA_UNBOUNDED)
                printf("\"B\":null,");
            else
                printf("\"B\":%u,", t->B);
            if (rta[i].R)
                printf("\"R\":%llu,", (unsigned long long)rta[i].R);
            else
                printf("\"R\":null,");
            printf("\"applicable\":%s}", rta[i].applicable ? "true" : "false");
        }
        printf("]}\n");
        return ok == n ? 0 : 1;
    }
    printf("%-12s %4s %6s %6s %6s %6s %8s  %s\n", "task", "prio", "C", "T", "D", "B", "R", "verdict");
    for (unsigned i = 0; i < sc.ntasks; i++) {
        if (!rta[i].periodic)
            continue;
        const rta_task *t = &rta[i].task;
        char b[24], r[24];
        if (t->B == RTA_UNBOUNDED)
            snprintf(b, sizeof b, "inf");
        else
            snprintf(b, sizeof b, "%u", t->B);
        if (rta[i].R)
            snprintf(r, sizeof r, "%llu", (unsigned long long)rta[i].R);
        else
            snprintf(r, sizeof r, "> D");
        printf("%-12s %4u %6u %6u %6u %6s %8s  %s%s\n", sc.tasks[i].name, t->prio, t->C, t->T, t->D, b, r,
               rta[i].R ? "meets deadline" : t->B == RTA_UNBOUNDED ? "no bound (unprotected mutex)" : "may miss",
               rta[i].applicable ? "" : " (does not apply: this or a higher task suspends itself or is aperiodic)");
    }
    printf("utilisation %llu.%03llu, Liu & Layland bound for %u tasks %.3f, %u of %u tasks guaranteed\n",
           (unsigned long long)(u_ppm / 1000000u), (unsigned long long)(u_ppm % 1000000u / 1000u), n,
           rta_ll_bound(n), ok, n);
    return ok == n ? 0 : 1;
}
