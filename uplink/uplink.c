/* uplink: polls safetyd once per second and publishes JSON over MQTT.
 * Publishing uses the mosquitto_pub CLI. If the broker is down, messages
 * are appended to a buffer file and sent later, oldest first.
 * Usage: uplink [-h broker_host] [-t truck_id] [-b buffer_file]
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <unistd.h>
#include <time.h>
#include <sys/stat.h>
#include <sys/neutrino.h>
#include <sys/dispatch.h>
#include "../common/fleet.h"

#define MAX_BUF_BYTES (1024 * 1024)

static const char *host = "127.0.0.1";
static const char *truck = "T1";
static const char *bufpath = "/tmp/fleetguard_buf.jsonl";

/* host/truck feed a shell command and an MQTT topic, so keep them to a safe
 * alphabet instead of trusting argv. */
static int valid_id(const char *s, int allow_colon)
{
    if (!s || !*s) return 0;
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (isalnum(c) || c == '.' || c == '-' || c == '_' ||
            (allow_colon && c == ':'))
            continue;
        return 0;
    }
    return 1;
}

static int publish(const char *topic, const char *json)
{
    char cmd[512];
    /* host and topic come from our own argv, validated above, not the network */
    snprintf(cmd, sizeof cmd,
             "mosquitto_pub -h '%s' -t '%s' -q 1 -s >/dev/null 2>&1", host, topic);
    FILE *p = popen(cmd, "w");
    if (!p) return -1;
    fputs(json, p);
    return pclose(p) == 0 ? 0 : -1;
}

/* Buffer lines are "topic|json". */
static void buffer_add(const char *topic, const char *json)
{
    struct stat sb;
    if (stat(bufpath, &sb) == 0 && sb.st_size > MAX_BUF_BYTES) return;
    FILE *f = fopen(bufpath, "a");
    if (!f) return;
    fprintf(f, "%s|%s\n", topic, json);
    fclose(f);
}

static void buffer_flush(void)
{
    FILE *f = fopen(bufpath, "r");
    if (!f) return;
    char tmp[256];
    snprintf(tmp, sizeof tmp, "%s.tmp", bufpath);
    FILE *keep = fopen(tmp, "w");
    char line[2048];
    int failed = 0;
    while (fgets(line, sizeof line, f)) {
        char *bar = strchr(line, '|');
        if (!bar) continue;
        *bar = 0;
        char *json = bar + 1;
        json[strcspn(json, "\n")] = 0;
        if (!failed && publish(line, json) == 0) continue;
        failed = 1;
        if (keep) fprintf(keep, "%s|%s\n", line, json);
    }
    fclose(f);
    if (keep) fclose(keep);
    if (failed) rename(tmp, bufpath);
    else { remove(bufpath); remove(tmp); }
}

static void send_or_buffer(const char *topic, const char *json)
{
    if (access(bufpath, F_OK) == 0) buffer_flush();
    if (access(bufpath, F_OK) == 0 || publish(topic, json) != 0)
        buffer_add(topic, json);
}

static int alarm_list(uint32_t mask, char *out, size_t n)
{
    static const char *names[A_COUNT] =
        { "OVERLOAD", "BLOWOUT", "FUEL_THEFT", "LOST_VEHICLE", "SENSOR_FAIL" };
    size_t o = 0;
    out[0] = 0;
    for (int b = 0; b < A_COUNT; b++)
        if (mask & (1u << b))
            o += snprintf(out + o, n - o, "%s\"%s\"", o ? "," : "", names[b]);
    return (int)o;
}

int main(int argc, char **argv)
{
    int c;
    while ((c = getopt(argc, argv, "h:t:b:")) != -1) {
        if (c == 'h') host = optarg;
        else if (c == 't') truck = optarg;
        else if (c == 'b') bufpath = optarg;
    }
    if (!valid_id(host, 1)) {
        fprintf(stderr, "uplink: bad broker host '%s'\n", host);
        return 1;
    }
    if (!valid_id(truck, 0) || strlen(truck) > 32) {
        fprintf(stderr, "uplink: bad truck id '%s'\n", truck);
        return 1;
    }

    int coid = -1;
    uint32_t last_count = 0;
    char topic_t[96], topic_a[96];
    snprintf(topic_t, sizeof topic_t, "fleet/%s/telemetry", truck);
    snprintf(topic_a, sizeof topic_a, "fleet/%s/alarm", truck);
    printf("uplink: truck %s -> %s\n", truck, host);

    for (;;) {
        sleep(1);
        if (coid < 0 && (coid = name_open(SAFETYD_NAME, 0)) < 0) continue;

        fg_req_t req = { FG_MSG_GET };
        fg_status_t s;
        if (MsgSend(coid, &req, sizeof req, &s, sizeof s) == -1) {
            name_close(coid);
            coid = -1;
            continue;
        }

        char al[160], json[1024];
        alarm_list(s.alarms, al, sizeof al);
        int n = snprintf(json, sizeof json,
            "{\"ts\":%ld,\"truck\":\"%s\",\"load\":%.0f,"
            "\"tire\":[%.2f,%.2f,%.2f,%.2f],\"fuel\":%.1f,\"speed\":%.0f,"
            "\"lat\":%.5f,\"lon\":%.5f,\"fix\":%u,\"alarms\":[%s],"
            "\"jitter_max_us\":%u,\"hist\":[%u,%u,%u,%u,%u,%u],"
            "\"latency_us\":[%u,%u,%u,%u,%u],\"ticks\":%llu}",
            (long)time(NULL), truck, s.s.load_kg,
            s.s.tire_bar[0], s.s.tire_bar[1], s.s.tire_bar[2], s.s.tire_bar[3],
            s.s.fuel_pct, s.s.speed_kmh, s.s.lat, s.s.lon, s.s.fix, al,
            s.jitter_max_us, s.hist[0], s.hist[1], s.hist[2], s.hist[3],
            s.hist[4], s.hist[5],
            s.latency_us[0], s.latency_us[1], s.latency_us[2],
            s.latency_us[3], s.latency_us[4], (unsigned long long)s.ticks);
        if (n < 0 || (size_t)n >= sizeof json) {
            fprintf(stderr, "uplink: payload truncated, dropping\n");
            continue;
        }

        send_or_buffer(topic_t, json);
        if (s.alarm_count != last_count) {
            last_count = s.alarm_count;
            send_or_buffer(topic_a, json);
        }
    }
}
