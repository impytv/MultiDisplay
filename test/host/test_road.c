#include <math.h>
#include <stdlib.h>
#include "check.h"
#include "../../components/road_client.c"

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

void test_road(void)
{
    static road_t r;
    /* The update site's veg/ reply (server/veg/veg.py) for Nittedal,
     * 8 km: the nearest camera, the road weather by it (no wind measured
     * there) and three messages. */
    char *json = slurp("data/road_sted.json");
    CHECK(json != NULL);
    if (json) {
        CHECK(road_parse(json, &r));
        CHECK(r.has_cam);
        CHECK_STR(r.cam_id, "0229005_1");
        CHECK_STR(r.cam_name, "Gjeller\xC3\xA5sen");
        CHECK_STR(r.cam_dir, "Mot Oslo");
        CHECK_STR(r.cam_road, "Rv. 4");
        CHECK(fabsf(r.cam_km - 2.1f) < 0.01f);
        CHECK_INT(r.taken, 1796041111);
        /* Travel times: those without a name left out, four kept. */
        CHECK_INT(r.travel_count, ROAD_TRAVEL);
        CHECK_STR(r.travel[0].name, "Grefsen - Karihaugen");
        CHECK(r.travel[0].min == 8 && r.travel[0].normal_min == 7 && !r.travel[0].slow);
        CHECK(r.travel[1].min == 19 && r.travel[1].slow);
        CHECK_STR(r.travel[2].name, "Helsfyr - Karihaugen");
        CHECK(r.travel[3].normal_min == 5);
        CHECK(r.has_wx);
        CHECK_STR(r.wx_name, "Rv 4 Gjeller\xC3\xA5sen");
        CHECK(fabsf(r.air - 1.1f) < 0.01f && fabsf(r.surface - 0.6f) < 0.01f);
        CHECK(isnan(r.wind) && isnan(r.gust) && isnan(r.friction)); /* not measured there */
        CHECK_INT(r.humidity, 98);
        CHECK_INT(r.wind_dir, -1);
        CHECK_INT(r.total, 3);
        CHECK_INT(r.count, 3);
        CHECK(r.msgs[0].kind[0] != '\0' && r.msgs[0].km <= r.msgs[1].km && r.msgs[1].km <= r.msgs[2].km);
        free(json);
    }

    /* Everything given, more messages than are kept, a text longer than
     * the field (cut at a whole character), and a message without a kind. */
    {
        char big[1200], *p = big;
        p += sprintf(p, "{\"kamera\":{\"id\":\"3000047_2\",\"navn\":\"Rundebrua\"},\"vaer\":{\"luft\":-3.5,\"veg\":-4.3,"
                        "\"vind\":5.2,\"kast\":9.1,\"retning\":347,\"friksjon\":0.38,\"fore\":\"Sn\xC3\xB8 p\xC3\xA5 vegen\","
                        "\"sikt\":800},\"antall\":20,\"meldinger\":[{\"tekst\":\"no kind\"},");
        for (int i = 0; i < 10; i++) {
            p += sprintf(p, "%s{\"type\":\"Stengt veg\",\"veg\":\"E6\",\"km\":%d.5,\"alvor\":%d,\"stengt\":%s,\"til\":1796061600,"
                            "\"tekst\":\"%s\"}",
                         i ? "," : "", i, i % 6, i == 0 ? "true" : "false",
                         i == 0 ? "\xC3\xA6\xC3\xA6\xC3\xA6\xC3\xA6\xC3\xA6\xC3\xA6\xC3\xA6\xC3\xA6\xC3\xA6\xC3\xA6" : "x");
        }
        sprintf(p, "]}");
        CHECK(road_parse(big, &r));
        CHECK(r.has_cam && r.cam_dir[0] == '\0' && r.cam_road[0] == '\0' && r.taken == 0);
        CHECK(fabsf(r.gust - 9.1f) < 0.01f && fabsf(r.wind - 5.2f) < 0.01f && fabsf(r.friction - 0.38f) < 0.01f);
        CHECK_INT(r.wind_dir, 347);
        CHECK_INT(r.visibility, 800);
        CHECK_STR(r.condition, "Sn\xC3\xB8 p\xC3\xA5 vegen");
        CHECK_INT(r.count, ROAD_MSGS);
        CHECK_INT(r.total, 20);
        CHECK(r.msgs[0].closed && !r.msgs[1].closed);
        CHECK_INT(r.msgs[0].until, 1796061600);
        CHECK_INT(r.msgs[5].severity, 0); /* 5 is out of range */
        CHECK_INT(r.msgs[4].severity, 4);
        CHECK_STR(r.msgs[0].road, "E6");
    }
    {
        /* A text over the field's size is cut before a whole character. */
        char big[1200];
        char text[ROAD_TEXT_MAX + 8];
        memset(text, 'a', ROAD_TEXT_MAX - 2);
        strcpy(text + ROAD_TEXT_MAX - 2, "\xC3\xA6\xC3\xA6");
        snprintf(big, sizeof(big), "{\"meldinger\":[{\"type\":\"Vegarbeid\",\"tekst\":\"%s\"}]}", text);
        CHECK(road_parse(big, &r));
        CHECK_INT(r.count, 1);
        CHECK_INT(r.total, 1); /* no "antall": the ones given */
        CHECK_INT((int)strlen(r.msgs[0].text), ROAD_TEXT_MAX - 2);
        CHECK(!r.has_cam && !r.has_wx && isnan(r.air));
    }
    /* Not a reply. */
    CHECK(!road_parse("<html>502</html>", &r));
    CHECK(!road_parse("{\"feil\":\"ikke hentet enn\xC3\xA5\"}", &r));
    CHECK(!road_parse("{\"meldinger\":{}}", &r));
    /* Camera ids: only what veg.py takes goes into an address. */
    CHECK(id_ok("3000047_2") && id_ok("a-b"));
    CHECK(!id_ok("") && !id_ok("a&b") && !id_ok("a b") && !id_ok("../x"));
}
