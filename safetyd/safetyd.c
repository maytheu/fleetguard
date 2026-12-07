/* safetyd: real-time safety monitor.
 * Every 10 ms it fetches the latest sample from sensord, checks the four
 * rules, and measures its own timer jitter. A second thread serves a status
 * snapshot to uplink. A dead uplink cannot block the safety loop.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <time.h>
#include <pthread.h>
#include <sched.h>
#include <sys/mman.h>
#include <sys/neutrino.h>
#include <sys/iomsg.h>
#include <sys/dispatch.h>
#include "../common/fleet.h"

#define PULSE_TICK (_PULSE_CODE_MINAVAIL + 1)
#define HIST_LEN   (30 * SENSOR_HZ + 1)   /* 30 s of samples */
#define HOLD_NS    (10ull * 1000000000ull) /* keep an alarm on 10 s */
#define SENSOR_FAIL_TICKS 50               /* 500 ms without data */
#define PRIORITY   50

static const char *ALARM_NAME[A_COUNT] =
    { "OVERLOAD", "BLOWOUT", "FUEL_THEFT", "LOST_VEHICLE", "SENSOR_FAIL" };

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static fg_status_t st;                 /* shared with server thread */
static uint64_t hold_until[A_COUNT];

static fg_sample_t ring[HIST_LEN];
static int ring_n, ring_head;          /* head = next write slot */

static uint64_t now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + ts.tv_nsec;
}

static void raise_alarm(int bit, uint64_t sample_t_ns, uint64_t now)
{
    uint32_t mask = 1u << bit;
    /* The sample timestamp comes from another process, so under SMP it can be
     * a few microseconds ahead of our clock read; a negative age is 0, not a
     * wrapped 2^64 value. */
    int64_t age = (int64_t)(now - sample_t_ns);
    pthread_mutex_lock(&lock);
    if (!(st.alarms & mask)) {
        st.alarms |= mask;
        st.alarm_count++;
        st.latency_us[bit] =
            (sample_t_ns && age > 0) ? (uint32_t)(age / 1000) : 0;
        fprintf(stderr, "ALARM %s (latency %u us)\n", ALARM_NAME[bit], st.latency_us[bit]);
    }
    hold_until[bit] = now + HOLD_NS;
    pthread_mutex_unlock(&lock);
}

/* sample n steps back from the newest (0 = newest) */
static const fg_sample_t *back(int n)
{
    return &ring[(ring_head - 1 - n + 2 * HIST_LEN) % HIST_LEN];
}

static void check_rules(const fg_sample_t *s, uint64_t now)
{
    static int over;
    static uint64_t last_fix_ns;
    if (!last_fix_ns) last_fix_ns = now;

    ring[ring_head] = *s;
    ring_head = (ring_head + 1) % HIST_LEN;
    if (ring_n < HIST_LEN) ring_n++;

    /* overload */
    if (s->load_kg > LIMIT_LOAD_KG) {
        if (++over >= LIMIT_OVER_SAMPLES) raise_alarm(0, s->t_ns, now);
    } else {
        over = 0;
    }

    /* tire blowout: low pressure, or fast drop over 2 s */
    for (int i = 0; i < 4; i++) {
        int low = s->tire_bar[i] < LIMIT_TIRE_MIN_BAR;
        int drop = ring_n > 2 * SENSOR_HZ &&
                   back(2 * SENSOR_HZ)->tire_bar[i] - s->tire_bar[i] > LIMIT_TIRE_DROP;
        if (low || drop) raise_alarm(1, s->t_ns, now);
    }

    /* fuel theft: drop within 30 s while (nearly) stopped */
    if (ring_n > 30 * SENSOR_HZ &&
        back(30 * SENSOR_HZ)->fuel_pct - s->fuel_pct > LIMIT_FUEL_DROP &&
        s->speed_kmh < LIMIT_FUEL_SPEED)
        raise_alarm(2, s->t_ns, now);

    /* lost vehicle: no GPS fix for 30 s */
    if (s->fix) last_fix_ns = now;
    else if (now - last_fix_ns > (uint64_t)LIMIT_GPS_LOST_S * 1000000000ull)
        raise_alarm(3, s->t_ns, now);
}

static void clear_alarm(int bit)
{
    pthread_mutex_lock(&lock);
    st.alarms &= ~(1u << bit);
    pthread_mutex_unlock(&lock);
}

static void expire_alarms(uint64_t now)
{
    pthread_mutex_lock(&lock);
    for (int b = 0; b < A_COUNT; b++)
        if ((st.alarms & (1u << b)) && now > hold_until[b])
            st.alarms &= ~(1u << b);
    pthread_mutex_unlock(&lock);
}

static void record_jitter(uint64_t dt_ns)
{
    int64_t err = (int64_t)dt_ns - SAFETY_PERIOD_NS;
    uint32_t us = (uint32_t)((err < 0 ? -err : err) / 1000);
    int b = us < 100 ? 0 : us < 250 ? 1 : us < 500 ? 2 : us < 1000 ? 3 : us < 2000 ? 4 : 5;
    pthread_mutex_lock(&lock);
    st.hist[b]++;
    if (us > st.jitter_max_us) st.jitter_max_us = us;
    pthread_mutex_unlock(&lock);
}

/* Server thread: answers uplink's GET with a snapshot. */
static void *server(void *arg)
{
    (void)arg;
    name_attach_t *att = name_attach(NULL, SAFETYD_NAME, 0);
    if (!att) { perror("safetyd name_attach"); return NULL; }
    union { uint16_t type; struct _pulse pulse; fg_req_t req; } msg;

    for (;;) {
        int rcvid = MsgReceive(att->chid, &msg, sizeof msg, NULL);
        if (rcvid == -1) continue;
        if (rcvid == 0) {
            if (msg.pulse.code == _PULSE_CODE_DISCONNECT)
                ConnectDetach(msg.pulse.scoid);
            continue;
        }
        if (msg.type == _IO_CONNECT) { MsgReply(rcvid, EOK, NULL, 0); continue; }
        if (msg.type > _IO_BASE && msg.type <= _IO_MAX) { MsgError(rcvid, ENOSYS); continue; }
        if (msg.type == FG_MSG_GET) {
            fg_status_t copy;
            pthread_mutex_lock(&lock);
            copy = st;
            pthread_mutex_unlock(&lock);
            MsgReply(rcvid, EOK, &copy, sizeof copy);
        } else {
            MsgError(rcvid, ENOSYS);
        }
    }
    return NULL;
}

/* Fetch one sample from sensord, with a 5 ms reply timeout. */
static int fetch_sample(int coid, fg_sample_t *out)
{
    fg_req_t req = { FG_MSG_GET };
    uint64_t timeout = 5000000ull;
    TimerTimeout(CLOCK_MONOTONIC, _NTO_TIMEOUT_SEND | _NTO_TIMEOUT_REPLY,
                 NULL, &timeout, NULL);
    return MsgSend(coid, &req, sizeof req, out, sizeof *out) == -1 ? -1 : 0;
}

int main(void)
{
    mlockall(MCL_CURRENT | MCL_FUTURE);
    struct sched_param p = { .sched_priority = PRIORITY };
    if (pthread_setschedparam(pthread_self(), SCHED_FIFO, &p) != 0)
        fprintf(stderr, "safetyd: cannot set SCHED_FIFO (run as root)\n");

    pthread_t th;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setschedpolicy(&attr, SCHED_FIFO);
    struct sched_param sp = { .sched_priority = PRIORITY - 10 };
    pthread_attr_setschedparam(&attr, &sp);
    pthread_attr_setinheritsched(&attr, PTHREAD_EXPLICIT_SCHED);
    if (pthread_create(&th, &attr, server, NULL) != 0)
        pthread_create(&th, NULL, server, NULL);

    int chid = ChannelCreate(0);
    if (chid == -1) { perror("safetyd ChannelCreate"); return 1; }
    int tcoid = ConnectAttach(0, 0, chid, _NTO_SIDE_CHANNEL, 0);
    if (tcoid == -1) { perror("safetyd ConnectAttach"); return 1; }
    struct sigevent ev;
    SIGEV_PULSE_INIT(&ev, tcoid, SIGEV_PULSE_PRIO_INHERIT, PULSE_TICK, 0);
    timer_t timer;
    if (timer_create(CLOCK_MONOTONIC, &ev, &timer) == -1) {
        perror("safetyd timer_create"); return 1;
    }
    struct itimerspec its = {{0, SAFETY_PERIOD_NS}, {0, SAFETY_PERIOD_NS}};
    if (timer_settime(timer, 0, &its, NULL) == -1) {
        perror("safetyd timer_settime"); return 1;
    }

    int sensor_coid = -1;
    uint32_t last_seq = 0;
    int fails = 0;
    uint64_t last_tick = 0;
    struct _pulse pulse;
    printf("safetyd: running, period 10 ms, priority %d\n", PRIORITY);

    for (;;) {
        if (MsgReceivePulse(chid, &pulse, sizeof pulse, NULL) == -1) continue;
        uint64_t now = now_ns();
        if (last_tick) record_jitter(now - last_tick);
        last_tick = now;

        if (sensor_coid < 0 && (st.ticks % 100) == 0)
            sensor_coid = name_open(SENSORD_NAME, 0);

        fg_sample_t s;
        if (sensor_coid >= 0 && fetch_sample(sensor_coid, &s) == 0) {
            fails = 0;
            clear_alarm(4);            /* sensor is alive again */
            if (s.seq != last_seq) {
                last_seq = s.seq;
                check_rules(&s, now);
                pthread_mutex_lock(&lock);
                st.s = s;
                st.sensor_ok = 1;
                pthread_mutex_unlock(&lock);
            }
        } else if (++fails >= SENSOR_FAIL_TICKS) {
            pthread_mutex_lock(&lock);
            st.sensor_ok = 0;
            pthread_mutex_unlock(&lock);
            raise_alarm(4, 0, now);
            if (sensor_coid >= 0) { name_close(sensor_coid); sensor_coid = -1; }
            fails = 0;
        }

        expire_alarms(now);
        pthread_mutex_lock(&lock);
        st.ticks++;
        pthread_mutex_unlock(&lock);
    }
}
