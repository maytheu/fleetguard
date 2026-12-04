/* FleetGuard shared types. Used by sensord, safetyd, uplink. */
#ifndef FLEET_H
#define FLEET_H

#include <stdint.h>

#define SENSORD_NAME "fleetguard/sensord"
#define SAFETYD_NAME "fleetguard/safetyd"

/* Must be above _IO_MAX (0x1FF) so it never clashes with resource-manager messages. */
#define FG_MSG_GET 0x0200

/* Alarm bits */
#define A_OVERLOAD (1u << 0)
#define A_BLOWOUT  (1u << 1)
#define A_FUEL     (1u << 2)
#define A_LOST     (1u << 3)
#define A_SENSOR   (1u << 4)
#define A_COUNT    5

/* Safety limits */
#define LIMIT_LOAD_KG      18000.0f
#define LIMIT_OVER_SAMPLES 3
#define LIMIT_TIRE_MIN_BAR 5.0f
#define LIMIT_TIRE_DROP    1.0f   /* bar within 2 s */
#define LIMIT_FUEL_DROP    5.0f   /* percent within 30 s */
#define LIMIT_FUEL_SPEED   5.0f   /* km/h */
#define LIMIT_GPS_LOST_S   30

#define SENSOR_HZ   10
#define SAFETY_PERIOD_NS 10000000L /* 10 ms */

typedef struct {
    uint16_t type;
} fg_req_t;

typedef struct {
    uint32_t seq;      /* increments on every new sample */
    uint32_t fix;      /* 1 = GPS fix */
    uint64_t t_ns;     /* CLOCK_MONOTONIC when sample was made */
    float    load_kg;
    float    tire_bar[4];
    float    fuel_pct;
    float    speed_kmh;
    double   lat, lon;
} fg_sample_t;

#define HIST_BUCKETS 6 /* <100us <250us <500us <1ms <2ms >=2ms */

typedef struct {
    fg_sample_t s;
    uint32_t alarms;                 /* active alarm bits */
    uint32_t alarm_count;            /* rising edges since start */
    uint32_t latency_us[A_COUNT];    /* sample-to-alarm time, last per alarm */
    uint32_t jitter_max_us;
    uint32_t hist[HIST_BUCKETS];
    uint64_t ticks;
    uint32_t sensor_ok;
} fg_status_t;

#endif
