/* On the PC: the real report code over sessions of minutes to days, made as the
 * recorder makes them (lists, marks, tick), with a clock of 32 bits. From this
 * folder: sh run.sh. GPL v2 or later. */

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include "shim.h"
#include "../../blackbox-internal.h"
#include "ramlog.h"

uint8_t test_ram[0x130000] __attribute__((aligned(4096)));
long current_tick;
static struct box_bank *bank;
static uint32_t counts[LISTS];
static char out[4 << 20];
static int out_len, bad;

/* what the report needs from the rest */
void box_put(const char *text, int len) { memcpy(out + out_len, text, len); out_len += len; }
struct box_bank *box_bank(int n) { (void)n; return NULL; }
struct box_bank *box_mine(void) { return NULL; }
enum box_end box_ended(const struct box_bank *b) { (void)b; return BOX_RUNS; }
const struct ramlog_head *ramlog_find(void) { return NULL; }
struct tm *get_time(void) { static struct tm tm; return &tm; }
void yield(void) { }

static uint64_t now;                    /* us since the clock's 0 */

static void put(int list, int kind, uint32_t a, uint32_t b)
{
    static const int sizes[] = { FAST_EVENTS, RARE_EVENTS, SD_EVENTS, DATA_EVENTS };
    struct box_event *lists[] = { bank->fast, bank->rare, bank->sd, bank->data };
    uint32_t n = counts[list]++ & 0xffff;
    lists[list][n & (sizes[list] - 1)] =
        (struct box_event){ (uint32_t)now, kind, 0, n, a, b };
}

static void expect(const char *name, const char *text)
{
    if (strstr(out, text))
        return;
    bad++;
    printf("  BAD: %s: not found: %s\n", name, text);
}

/* sd_stops: minutes after which nothing reads the card any more. dead: ms from
 * the last tick to the hang. waits: main has not run for that many minutes. */
static void session(double minutes, double sd_stops, int dead, int waits, bool live)
{
    const uint64_t start = 0xfff00000ull;       /* near the end of 32 bits */
    const long ticks = minutes * 60 * HZ;
    struct box_live *l;
    char name[80], text[120];

    memset(test_ram, 0, sizeof (test_ram));
    memset(counts, 0, sizeof (counts));
    bank = (struct box_bank *)(test_ram + 0x10000);
    l = &bank->live;
    bank->head.session = 7;
    bank->head.start_time = (uint32_t)start;
    bank->head.live_session = live ? 7 : 0;
    now = start;
    put(LIST_RARE, BOX_TEXT, 0x72617473, 0);
    for (long t = 1; t <= ticks; t++)
    {
        now = start + (uint64_t)t * 10000;
        l->tick = t;
        l->tick_time = (uint32_t)now;
        l->counts[0] = (counts[0] & 0xffff) | counts[1] << 16;
        l->counts[1] = (counts[2] & 0xffff) | counts[3] << 16;
        if (t % (HZ * 60 * 30) == 0 && !getenv("NO_MARKS"))
            for (int i = 0; i < LISTS; i++)
                put(i, BOX_TIME, t, 0);
        now += 50;
        if (t % 7 == 0)
            put(LIST_RARE, BOX_I2C, 0x46 | 1 << 28, 0x27);
        put(LIST_FAST, BOX_SWITCH, 1, 0x40008000);
        if (t % 100 == 0 && t < sd_stops * 60 * HZ)
        {
            put(LIST_SD, BOX_SD, 17 | 1 << 6 | 1 << 28, t);
            put(LIST_DATA, BOX_DATA, 1u << 31, 0);
        }
    }
    l->progress = ticks - waits * 60 * HZ;
    l->waits = waits > 0;
    l->threads_time = l->tick_time - 500000;
    now = start + (uint64_t)ticks * 10000 + dead * 1000ull;
    put(LIST_RARE, BOX_I2C, 0x46 | 1 << 9, 0x99);       /* never ends */

    out_len = 0;
    box_report(bank, 9000);
    out[out_len] = 0;

    snprintf(name, sizeof (name), "%g min, card until %g, dead %d ms, waits %d%s",
             minutes, sd_stops, dead, waits, live ? "" : ", no live state");
    printf("%s\n", name);
    long seconds = (ticks * 10 + dead) / 1000;
    snprintf(text, sizeof (text), "session lasted %ld s,", seconds);
    if (live)
        expect(name, text);
    else
    {
        char *p = strstr(out, "lasted at least ");
        if (!p || labs(atol(p + 16) - seconds) > 2)
            expect(name, "the right length");
    }
    if (live)
    {
        if (dead > 30)
            snprintf(text, sizeof (text), "its last one came %d ms before", dead);
        else
            strcpy(text, "interrupt ran until the last event");
        expect(name, text);
        if (waits)
            strcpy(text, "was waiting for a button");
        else
            snprintf(text, sizeof (text), "last seen %d ms before", dead);
        expect(name, text);
    }
    expect(name, "UNFINISHED: -0.000000 t0 i2c 46 99?");
    expect(name, "THE VERY LAST");
    if (sd_stops > 0)
    {
        long last = MIN(ticks, (long)(sd_stops * 60 * HZ) - 1) / 100 * 100;
        snprintf(text, sizeof (text), "Last SD command: -%ld.",
                 (long)(((ticks - last) * 10000ll + dead * 1000ll - 50) / 1000000));
        expect(name, text);
    }

    /* The events: in order, none older than the 30 s and what led to it */
    double before = 1e18, most = 30 + dead / 1000.0 + 0.1;
    int n = 0;
    for (char *p = strstr(out, "\nEVENTS"); p && (p = strstr(p, "\n-")); p++, n++)
    {
        double age = atof(p + 2);
        if (p[2] < '0' || p[2] > '9' || age > before || age > most)
        {
            bad++;
            printf("  BAD: %s: event %d at -%f after -%f\n", name, n, age, before);
            break;
        }
        before = age;
    }
    if (n < MIN(ticks / 7, 380))
    {
        bad++;
        printf("  BAD: %s: only %d events\n", name, n);
    }
}

/* 20 s awake, one read of the card at 10 s, asleep, then `after` ms awake and it
 * hangs; ticks: they came again. in: it never came out of the sleep. stop: the
 * clock stood still. As box_sleeps(), box_asleep() and box_slept() do it. */
static void sleeper(uint32_t asleep, int after, bool ticks, bool in, bool stop)
{
    const uint64_t start = 0xf0000000ull;
    uint64_t gpt = 0, from;
    struct box_live *l;
    char name[100], text[120];
    long t;

    memset(test_ram, 0, sizeof (test_ram));
    memset(counts, 0, sizeof (counts));
    bank = (struct box_bank *)(test_ram + 0x10000);
    l = &bank->live;
    bank->head.session = bank->head.live_session = 7;
    bank->head.start_time = (uint32_t)start;
    now = start;
    for (t = 1; t <= 2000 + (ticks ? after / 10 : 0); t++)
    {
        now += 10000;
        l->tick = l->progress = t;
        l->tick_time = l->threads_time = (uint32_t)now;
        l->counts[0] = (counts[0] & 0xffff) | counts[1] << 16;
        l->counts[1] = (counts[2] & 0xffff) | counts[3] << 16;
        l->asleep = 0;
        if (t == 1000)
            put(LIST_SD, BOX_SD, 17 | 1 << 6 | 1 << 28, 0);
        put(LIST_FAST, BOX_SWITCH, 1, 0);
        if (t != 2000)
            continue;
        from = now;
        for (uint32_t s = 0; s < asleep; )
        {
            uint32_t round = MIN(asleep - s, 60);
            put(LIST_RARE, BOX_TEXT, 0x3a706c73, 0x74696177);
            now += stop ? 300 : round * 1000000ull;
            s += round;
            l->asleep = s;
        }
        gpt = now - from;
        if (in)
            break;
        for (int i = 0; i < LISTS; i++)
        {
            bool on = !stop;
            if (i == LIST_RARE)
                put(i, BOX_SLEPT, asleep * 1000 | BOX_ROUNDS,
                    on ? 0 : asleep * 1000 - (uint32_t)(gpt / 1000));
            else
                put(i, BOX_SLEPT, asleep * 1000, gpt);
        }
        l->asleep = 0;
    }
    if (!ticks && !in)
        now += after * 1000ull;
    put(LIST_RARE, BOX_I2C, 0x46 | 1 << 9, 0x99);

    out_len = 0;
    box_report(bank, 9000);
    out[out_len] = 0;
    snprintf(name, sizeof (name), "asleep %u s, then %d ms, ticks %d, in it %d, "
             "clock stops %d", (unsigned)asleep, after, ticks, in, stop);
    printf("%s\n", name);
    snprintf(text, sizeof (text), "session lasted %d s,", 20 + (in ? 0 : after / 1000));
    expect(name, text);
    expect(name, "UNFINISHED: -0.000");
    if (in)
    {
        snprintf(text, sizeof (text), "IT WAS ASLEEP, for %u s", (unsigned)asleep);
        expect(name, text);
        return;
    }
    if (ticks || after <= 30)
        expect(name, "interrupt ran until the last event");
    else
    {
        char *d = strstr(out, "last one came ");
        if (!d || abs(atoi(d + 14) - after) > 1)
            expect(name, "the last tick's time");
    }
    snprintf(text, sizeof (text), "(was asleep for %u s)", (unsigned)asleep);
    expect(name, text);
    char *p = strstr(out, "Last SD command: -");
    double age = p ? atof(p + 18) : 0, right = 10 + asleep + after / 1000.0;
    if (age < right - 0.01 || age > right + 0.01)
    {
        bad++;
        printf("  BAD: %s: card command %f s ago, is %f\n", name, age, right);
    }
}

int main(void)
{
    static const uint32_t sleeps[] =
        { 3, 60, 1800, 4294, 4290, 4300, 8590, 28800, 172800 };

    for (unsigned int i = 0; i < ARRAYLEN(sleeps); i++)
        for (int stop = 0; stop < 2; stop++)
        {
            sleeper(sleeps[i], 5000, true, false, stop);
            sleeper(sleeps[i], 5000, false, false, stop);
            sleeper(sleeps[i], 5, false, false, stop);
            sleeper(sleeps[i], 0, false, true, stop);
        }
    static const double lengths[] =
        { 0.05, 10, 29.99, 30, 35, 36, 40, 71, 72, 75, 143, 144, 150, 600, 4320 };

    for (unsigned int i = 0; i < ARRAYLEN(lengths); i++)
    {
        session(lengths[i], 1e9, 5, 0, true);
        session(lengths[i], 1e9, 120000, 0, true);      /* tick dead */
        session(lengths[i], 2, 3000, 0, true);          /* card quiet for long */
        session(lengths[i], 2, 5, lengths[i] > 40 ? 38 : 0, true);
        session(lengths[i], 2, 3000, 0, false);
    }
    printf("%s, %d bad\n", bad ? "FAILED" : "ALL GOOD", bad);
    return bad != 0;
}
