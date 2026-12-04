#include <stdlib.h>
#include "check.h"
#include "../../components/aurora_client.c"

static char *slurp(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (f == NULL) {
        return NULL;
    }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *b = malloc(n + 1);
    b[fread(b, 1, n, f)] = '\0';
    fclose(f);
    return b;
}

void test_aurora(void)
{
    /* Yr's reply for Kvaløysletta, 18:00 to 06:00 one night: aurora value
     * 0.33 from 23:00 ("low_activity"), 01:00 with the sky partly clear
     * (56 %). */
    static aurora_t a;
    char *json = slurp("data/aurora.json");
    CHECK(json != NULL);
    if (json) {
        CHECK(aurora_parse(json, &a));
        CHECK_INT(a.count, 12);
        CHECK_INT(a.hours[0].start, iso8601_to_epoch("2026-10-06T16:00:00Z"));
        CHECK_INT(a.hours[0].end - a.hours[0].start, 3600);
        CHECK(a.hours[0].dark && a.hours[0].cloud == 100 && a.hours[0].value == 0.0f); /* dusk */
        int good = 0, at = -1;
        for (int i = 0; i < a.count; i++) {
            if (aurora_good(&a.hours[i])) {
                good++;
                at = i;
            }
        }
        /* Every hour is at most Yr's low activity (0.33 at Kp 3 the most):
         * none shown, however clear. */
        CHECK_INT(good, 0);
        CHECK_INT(at, -1);
        CHECK_INT(a.hours[7].cloud, 56);
        CHECK_INT(a.hours[7].kp, 3);
        CHECK(!a.hours[7].active);
        a.hours[7].cloud = 0;
        CHECK(!aurora_good(&a.hours[7]));
        free(json);
    }
    /* Yr's grading decides where it is given; the value where it isn't. */
    const char *graded =
        "{\"shortIntervals\":["
        "{\"start\":\"2026-11-26T22:00:00Z\",\"end\":\"2026-11-26T23:00:00Z\",\"auroraValue\":0.56,"
        "\"condition\":{\"id\":\"high_activity\"},\"sunlight\":{\"id\":\"night\"},\"cloudCover\":{\"value\":10}},"
        "{\"start\":\"2026-11-26T23:00:00Z\",\"end\":\"2026-11-27T00:00:00Z\",\"auroraValue\":0.45,"
        "\"condition\":{\"id\":\"low_activity\"},\"sunlight\":{\"id\":\"night\"},\"cloudCover\":{\"value\":10}},"
        "{\"start\":\"2026-11-27T00:00:00Z\",\"end\":\"2026-11-27T01:00:00Z\",\"auroraValue\":0.38,"
        "\"condition\":{\"id\":\"moderate_activity\"},\"sunlight\":{\"id\":\"night\"},\"cloudCover\":{\"value\":10}},"
        "{\"start\":\"2026-11-27T01:00:00Z\",\"end\":\"2026-11-27T02:00:00Z\",\"auroraValue\":0.44,"
        "\"sunlight\":{\"id\":\"night\"},\"cloudCover\":{\"value\":10}},"
        "{\"start\":\"2026-11-27T02:00:00Z\",\"end\":\"2026-11-27T03:00:00Z\",\"auroraValue\":0.33,"
        "\"sunlight\":{\"id\":\"night\"},\"cloudCover\":{\"value\":10}},"
        "{\"start\":\"2026-11-27T03:00:00Z\",\"end\":\"2026-11-27T04:00:00Z\",\"auroraValue\":0.0,"
        "\"condition\":{\"id\":\"no_activity\"},\"sunlight\":{\"id\":\"night\"},\"cloudCover\":{\"value\":10}}]}";
    CHECK(aurora_parse(graded, &a));
    CHECK_INT(a.count, 6);
    if (a.count == 6) {
        CHECK(aurora_good(&a.hours[0]));  /* high */
        CHECK(!aurora_good(&a.hours[1])); /* low, whatever the value */
        CHECK(aurora_good(&a.hours[2]));  /* a level above low */
        CHECK(aurora_good(&a.hours[3]));  /* ungraded, 0.44 */
        CHECK(!aurora_good(&a.hours[4])); /* ungraded, 0.33 */
        CHECK(!aurora_good(&a.hours[5])); /* none */
    }
    CHECK(!aurora_parse("{\"status\":{}}", &a));
    CHECK(!aurora_parse("not json", &a));
    aurora_hour_t h = { .value = 0.5f, .cloud = 20, .dark = false, .active = true };
    CHECK(!aurora_good(&h)); /* daylight */
    h.dark = true;
    h.active = false;
    CHECK(!aurora_good(&h)); /* Yr's lowest activity */
    h.active = true;
    h.dark = false;
    CHECK(!aurora_good(&h)); /* daylight */
    h.dark = true;
    CHECK(aurora_good(&h));
    h.cloud = 50;
    CHECK(aurora_good(&h)); /* half the sky: still */
    h.cloud = 51;
    CHECK(!aurora_good(&h)); /* more: too cloudy */
    h.cloud = 80;
    CHECK(!aurora_good(&h)); /* overcast */

    /* The aurora screen's words: Friday 4 December 2026, 15:00 local. */
    setenv("TZ", "CET-1CEST,M3.5.0,M10.5.0/3", 1);
    tzset();
    struct tm tm = { .tm_year = 126, .tm_mon = 11, .tm_mday = 4, .tm_hour = 15, .tm_isdst = -1 };
    const time_t now = mktime(&tm);
    char w[40];
    aurora_when_words(now + 6 * 3600, now, w, sizeof(w));
    CHECK_STR(w, "i kveld");
    aurora_when_words(now + 11 * 3600, now, w, sizeof(w)); /* 02:00 */
    CHECK_STR(w, "i natt");
    aurora_when_words(now + 30 * 3600, now, w, sizeof(w)); /* Saturday 21:00 */
    CHECK_STR(w, "i morgen kveld");
    aurora_when_words(now + 54 * 3600, now, w, sizeof(w)); /* Sunday 21:00 */
    CHECK_STR(w, "s\xC3\xB8ndag kveld");
    aurora_when_words(now + 59 * 3600, now, w, sizeof(w)); /* Monday 02:00 */
    CHECK_STR(w, "natt til mandag");
    aurora_when_words(now + 10 * 3600, now - 14 * 3600 - 1800, w, sizeof(w)); /* from Friday 00:30, Saturday 01:00 */
    CHECK_STR(w, "natt til l\xC3\xB8rdag");
    aurora_when_words(now - 14 * 3600, now - 14 * 3600 - 1800, w, sizeof(w)); /* from Friday 00:30, 01:00 */
    CHECK_STR(w, "i natt");

    /* Three nights of hours, 15:00 on: dark from 15:00, good 21-01 tonight. */
    static aurora_t au;
    memset(&au, 0, sizeof(au));
    au.valid = true;
    for (int i = 0; i < 48; i++) {
        aurora_hour_t *x = &au.hours[au.count++];
        x->start = now + i * 3600;
        x->end = x->start + 3600;
        x->dark = true;
        x->cloud = 20;
        x->kp = 3;
        x->value = 0.2f;
        x->active = i >= 6 && i < 10;
        x->value = x->active ? 0.6f : 0.2f;
    }
    char head[96];
    bool now_good;
    aurora_headline(&au, now, head, sizeof(head), &now_good);
    CHECK_STR(head, "Gode sjanser i kveld kl. 21\xE2\x80\x93" "01");
    CHECK(!now_good);
    aurora_headline(&au, now + 7 * 3600, head, sizeof(head), &now_good);
    CHECK_STR(head, "Gode sjanser n\xC3\xA5, til kl. 01");
    CHECK(now_good);
    for (int i = 0; i < au.count; i++) {
        au.hours[i].active = true; /* clear and active for two days: the window cut at 12 hours */
    }
    aurora_headline(&au, now, head, sizeof(head), &now_good);
    CHECK_STR(head, "Gode sjanser n\xC3\xA5, til kl. 03");
    for (int i = 0; i < au.count; i++) {
        au.hours[i].active = i >= 6 && i < 10;
    }
    for (int i = 6; i < 10; i++) {
        au.hours[i].cloud = 90;
    }
    aurora_headline(&au, now, head, sizeof(head), &now_good);
    CHECK_STR(head, "Aktivitet ventes, men det er skyet");
    for (int i = 0; i < au.count; i++) {
        au.hours[i].active = false;
    }
    aurora_headline(&au, now, head, sizeof(head), &now_good);
    CHECK_STR(head, "Lite nordlys ventet de neste d\xC3\xB8gnene");
    for (int i = 0; i < au.count; i++) {
        au.hours[i].dark = false;
    }
    aurora_headline(&au, now, head, sizeof(head), &now_good);
    CHECK_STR(head, "For lyst til nordlys n\xC3\xA5");
}
