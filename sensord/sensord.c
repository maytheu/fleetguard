/* sensord: serves the latest sensor sample over QNX message passing.
 * Source today: CSV replay. To use real hardware, replace next_sample().
 * Usage: sensord [csv_path]   (default data/drive.csv)
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <time.h>
#include <sys/neutrino.h>
#include <sys/iomsg.h>
#include <sys/dispatch.h>
#include "../common/fleet.h"

#define PULSE_TICK (_PULSE_CODE_MINAVAIL + 1)

static fg_sample_t *rows;
static size_t nrows;

static uint64_t now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + ts.tv_nsec;
}

static int load_csv(const char *path)
{
    FILE *f = fopen(path, "r");
    char line[256];
    size_t cap = 256;
    if (!f) { perror(path); return -1; }
    rows = malloc(cap * sizeof *rows);
    if (!rows) { fclose(f); return -1; }
    if (!fgets(line, sizeof line, f)) { fclose(f); return -1; } /* header */
    while (fgets(line, sizeof line, f)) {
        float t, load, t0, t1, t2, t3, fuel, speed;
        double lat, lon;
        unsigned fix;
        if (sscanf(line, "%f,%f,%f,%f,%f,%f,%f,%f,%lf,%lf,%u",
                   &t, &load, &t0, &t1, &t2, &t3, &fuel, &speed,
                   &lat, &lon, &fix) != 11)
            continue;
        if (nrows == cap) {
            fg_sample_t *n = realloc(rows, (cap *= 2) * sizeof *rows);
            if (!n) break;
            rows = n;
        }
        fg_sample_t *s = &rows[nrows++];
        memset(s, 0, sizeof *s);
        s->load_kg = load;
        s->tire_bar[0] = t0; s->tire_bar[1] = t1;
        s->tire_bar[2] = t2; s->tire_bar[3] = t3;
        s->fuel_pct = fuel; s->speed_kmh = speed;
        s->lat = lat; s->lon = lon; s->fix = fix;
    }
    fclose(f);
    return nrows ? 0 : -1;
}

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    const char *path = argc > 1 ? argv[1] : "data/drive.csv";
    if (load_csv(path) != 0) {
        fprintf(stderr, "sensord: no data from %s\n", path);
        return 1;
    }

    name_attach_t *att = name_attach(NULL, SENSORD_NAME, 0);
    if (!att) { perror("name_attach"); return 1; }

    /* 10 Hz tick pulse to ourselves */
    int coid = ConnectAttach(0, 0, att->chid, _NTO_SIDE_CHANNEL, 0);
    if (coid == -1) { perror("sensord ConnectAttach"); return 1; }
    struct sigevent ev;
    SIGEV_PULSE_INIT(&ev, coid, SIGEV_PULSE_PRIO_INHERIT, PULSE_TICK, 0);
    timer_t timer;
    if (timer_create(CLOCK_MONOTONIC, &ev, &timer) == -1) {
        perror("sensord timer_create"); return 1;
    }
    struct itimerspec its = {{0, 1000000000L / SENSOR_HZ},
                             {0, 1000000000L / SENSOR_HZ}};
    if (timer_settime(timer, 0, &its, NULL) == -1) {
        perror("sensord timer_settime"); return 1;
    }

    fg_sample_t cur = rows[0];
    cur.t_ns = now_ns();
    cur.seq = 1;
    size_t idx = 0;
    printf("sensord: %zu rows, serving %s\n", nrows, SENSORD_NAME);

    union {
        uint16_t type;
        struct _pulse pulse;
        fg_req_t req;
    } msg;

    for (;;) {
        int rcvid = MsgReceive(att->chid, &msg, sizeof msg, NULL);
        if (rcvid == -1) continue;
        if (rcvid == 0) {
            if (msg.pulse.code == PULSE_TICK) {
                uint32_t seq = cur.seq + 1;
                idx = (idx + 1) % nrows;
                cur = rows[idx];
                cur.seq = seq;
                cur.t_ns = now_ns();
            } else if (msg.pulse.code == _PULSE_CODE_DISCONNECT) {
                ConnectDetach(msg.pulse.scoid);
            }
            continue;
        }
        if (msg.type == _IO_CONNECT) { MsgReply(rcvid, EOK, NULL, 0); continue; }
        if (msg.type > _IO_BASE && msg.type <= _IO_MAX) {
            MsgError(rcvid, ENOSYS);
            continue;
        }
        if (msg.type == FG_MSG_GET)
            MsgReply(rcvid, EOK, &cur, sizeof cur);
        else
            MsgError(rcvid, ENOSYS);
    }
}
