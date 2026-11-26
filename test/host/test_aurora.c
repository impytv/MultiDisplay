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
}
