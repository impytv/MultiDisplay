#include <stdlib.h>
#include "check.h"
#include "../../components/met_alerts_client.c"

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

void test_alerts(void)
{
    /* MET's reply for Kvaløysletta: one yellow snow warning for mountain
     * passes, in force from 12:00 UTC one day to 10:00 the next. */
    static met_alerts_t a;
    char *json = slurp("data/metalerts.json");
    CHECK(json != NULL);
    if (json) {
        CHECK(met_alerts_parse(json, &a));
        CHECK(a.valid);
        CHECK_INT(a.count, 1);
        CHECK_STR(a.alerts[0].event_name, "Sn\xC3\xB8");
        CHECK_STR(a.alerts[0].area, "Fjelloverganger i deler av Troms og Finnmark");
        CHECK_INT(a.alerts[0].color, MET_ALERT_YELLOW);
        CHECK_INT(a.alerts[0].start, iso8601_to_epoch("2026-10-08T12:00:00+00:00"));
        CHECK_INT(a.alerts[0].end, iso8601_to_epoch("2026-10-09T10:00:00+00:00"));
        free(json);
    }
    CHECK(met_alerts_parse("{\"features\":[]}", &a));
    CHECK_INT(a.count, 0);
    /* No "when": the alert is kept, with no times. */
    CHECK(met_alerts_parse("{\"features\":[{\"properties\":{\"riskMatrixColor\":\"Red\"}}]}", &a));
    CHECK_INT(a.count, 1);
    CHECK_INT(a.alerts[0].color, MET_ALERT_RED);
    CHECK_INT(a.alerts[0].start, 0);
    CHECK_INT(a.alerts[0].end, 0);
    /* Six: the red and the orange after the fourth take yellow places, and
     * the two left out are counted. */
    CHECK(met_alerts_parse("{\"features\":["
                           "{\"properties\":{\"riskMatrixColor\":\"Yellow\",\"eventAwarenessName\":\"a\"}},"
                           "{\"properties\":{\"riskMatrixColor\":\"Yellow\",\"eventAwarenessName\":\"b\"}},"
                           "{\"properties\":{\"riskMatrixColor\":\"Orange\",\"eventAwarenessName\":\"c\"}},"
                           "{\"properties\":{\"riskMatrixColor\":\"Yellow\",\"eventAwarenessName\":\"d\"}},"
                           "{\"properties\":{\"riskMatrixColor\":\"Red\",\"eventAwarenessName\":\"e\"}},"
                           "{\"properties\":{\"riskMatrixColor\":\"Orange\",\"eventAwarenessName\":\"f\"}}]}",
                           &a));
    CHECK_INT(a.count, 4);
    CHECK_INT(a.more, 2);
    int red = 0, orange = 0;
    for (int i = 0; i < a.count; i++) {
        red += a.alerts[i].color == MET_ALERT_RED;
        orange += a.alerts[i].color == MET_ALERT_ORANGE;
    }
    CHECK_INT(red, 1);
    CHECK_INT(orange, 2);
    CHECK(!met_alerts_parse("{\"type\":\"FeatureCollection\"}", &a));
    CHECK(!met_alerts_parse("not json", &a));

    /* NVE's, from veg/varsom: a colour out of range, or no name, left out. */
    static met_alerts_t nve, met, all;
    CHECK(met_alerts_parse_varsom(
        "{\"varsler\":[{\"type\":\"snoskred\",\"navn\":\"Sn\u00f8skredfare\",\"omrade\":\"Troms\u00f8\","
        "\"farge\":2,\"fra\":1796338800,\"til\":1796511600},"
        "{\"type\":\"flom\",\"navn\":\"Flomfare\",\"omrade\":\"Troms og deler av Nordland\",\"farge\":1,"
        "\"fra\":1796364000,\"til\":1796536740},"
        "{\"navn\":\"x\",\"farge\":4},{\"farge\":3},{\"navn\":\"y\",\"farge\":\"3\"}],\"mer\":1}",
        &nve));
    CHECK(nve.valid);
    CHECK_INT(nve.count, 2);
    CHECK_INT(nve.more, 1);
    CHECK_STR(nve.alerts[0].event_name, "Sn\xC3\xB8skredfare");
    CHECK_STR(nve.alerts[0].area, "Troms\xC3\xB8");
    CHECK_INT(nve.alerts[0].color, MET_ALERT_ORANGE);
    CHECK_INT(nve.alerts[0].start, 1796338800);
    CHECK_INT(nve.alerts[1].end, 1796536740);
    CHECK(met_alerts_parse_varsom("{\"varsler\":[]}", &nve));
    CHECK(nve.valid && nve.count == 0);
    CHECK(!met_alerts_parse_varsom("{\"feil\":\"x\"}", &nve));
    CHECK(!met_alerts_parse_varsom("<html>", &nve));

    /* MET's and NVE's together: the worst four, the rest counted. */
    CHECK(met_alerts_parse("{\"features\":["
                           "{\"properties\":{\"riskMatrixColor\":\"Yellow\",\"eventAwarenessName\":\"m1\"}},"
                           "{\"properties\":{\"riskMatrixColor\":\"Yellow\",\"eventAwarenessName\":\"m2\"}},"
                           "{\"properties\":{\"riskMatrixColor\":\"Red\",\"eventAwarenessName\":\"m3\"}}]}",
                           &met));
    CHECK(met_alerts_parse_varsom("{\"varsler\":[{\"navn\":\"n1\",\"farge\":2},{\"navn\":\"n2\",\"farge\":2}]}", &nve));
    met_alerts_merge(&met, &nve, &all);
    CHECK(all.valid);
    CHECK_INT(all.count, 4);
    CHECK_INT(all.more, 1);
    int r = 0, o = 0;
    for (int i = 0; i < all.count; i++) {
        r += all.alerts[i].color == MET_ALERT_RED;
        o += all.alerts[i].color == MET_ALERT_ORANGE;
    }
    CHECK_INT(r, 1);
    CHECK_INT(o, 2);
    met_alerts_merge(NULL, &nve, &all); /* MET not fetched yet */
    CHECK(all.valid && all.count == 2);
    nve.valid = false;
    met.valid = false;
    met_alerts_merge(&met, &nve, &all);
    CHECK(!all.valid && all.count == 0);
}
