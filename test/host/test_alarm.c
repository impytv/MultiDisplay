#include <stdlib.h>
#include <time.h>
#include "check.h"
#include "../../components/alarm_sched.c"
#include "app_config.h"

void test_nvs_clear(void);

static time_t at(int y, int m, int d, int h, int min)
{
    struct tm t = { .tm_year = y - 1900, .tm_mon = m - 1, .tm_mday = d, .tm_hour = h, .tm_min = min, .tm_isdst = -1 };
    return mktime(&t);
}

static alarm_t make(int h, int m, uint8_t days, int every, int parity)
{
    alarm_t a = { .on = 1, .hour = (uint8_t)h, .minute = (uint8_t)m, .days = days, .every = (uint8_t)every,
                  .parity = (uint8_t)parity, .volume = 25 };
    snprintf(a.room, sizeof(a.room), "Soverom");
    snprintf(a.radio, sizeof(a.radio), "nrk_p1");
    return a;
}

void test_alarm(void)
{
    setenv("TZ", "CET-1CEST,M3.5.0,M10.5.0/3", 1);
    tzset();

    /* Whole alarms. */
    alarm_t a = make(6, 30, ALARM_WORKDAYS, 1, 0);
    CHECK(alarm_valid(&a));
    alarm_t b = a;
    b.days = 0;
    CHECK(!alarm_valid(&b));
    b = a;
    b.room[0] = '\0';
    CHECK(!alarm_valid(&b));
    b = a;
    snprintf(b.radio, sizeof(b.radio), "nrk p1");
    CHECK(!alarm_valid(&b));
    b = a;
    b.volume = 0;
    CHECK(!alarm_valid(&b));
    b = a;
    b.every = 3;
    CHECK(!alarm_valid(&b));
    b = a;
    b.hour = 24;
    CHECK(!alarm_valid(&b));

    /* Weekdays: 2026-12-02 is a Wednesday. */
    CHECK_INT(alarm_next(&a, at(2026, 12, 2, 6, 0)), at(2026, 12, 2, 6, 30));
    CHECK_INT(alarm_next(&a, at(2026, 12, 2, 6, 30)), at(2026, 12, 3, 6, 30)); /* strictly after */
    CHECK_INT(alarm_next(&a, at(2026, 12, 4, 7, 0)), at(2026, 12, 7, 6, 30));  /* Friday: Monday */
    b = make(9, 0, 0x60, 1, 0);
    CHECK_INT(alarm_next(&b, at(2026, 12, 2, 12, 0)), at(2026, 12, 5, 9, 0));
    b.on = 0;
    CHECK_INT(alarm_next(&b, at(2026, 12, 2, 12, 0)), 0);

    /* Every other week, on the week's parity. */
    const int p = alarm_week_parity(at(2026, 12, 2, 12, 0));
    CHECK_INT(alarm_week_parity(at(2026, 12, 7, 0, 30)), !p); /* the next week, from Monday's start */
    CHECK_INT(alarm_week_parity(at(2026, 12, 6, 23, 59)), p); /* Sunday is the week's last */
    b = make(6, 30, ALARM_WORKDAYS, 2, p);
    CHECK_INT(alarm_next(&b, at(2026, 12, 2, 7, 0)), at(2026, 12, 3, 6, 30));
    CHECK_INT(alarm_next(&b, at(2026, 12, 4, 7, 0)), at(2026, 12, 14, 6, 30)); /* the week after next */
    b.parity = (uint8_t)!p;
    CHECK_INT(alarm_next(&b, at(2026, 12, 2, 7, 0)), at(2026, 12, 7, 6, 30));

    /* Across New Year, where week 53 is followed by week 1. */
    CHECK_INT(alarm_iso_week(at(2026, 12, 2, 12, 0)), 49);
    CHECK_INT(alarm_iso_week(at(2026, 12, 31, 12, 0)), 53);
    CHECK_INT(alarm_iso_week(at(2027, 1, 4, 12, 0)), 1);
    CHECK_INT(alarm_iso_week(at(2027, 1, 1, 12, 0)), 53);
    CHECK_INT(alarm_iso_week(at(2025, 12, 29, 12, 0)), 1);
    b = make(7, 0, ALARM_MON, 2, (uint8_t)alarm_week_parity(at(2026, 12, 28, 12, 0)));
    CHECK_INT(alarm_next(&b, at(2026, 12, 28, 8, 0)), at(2027, 1, 11, 7, 0));

    /* Summer time: 02:30 on its first day doesn't exist. */
    b = make(2, 30, ALARM_SUN, 1, 0);
    const time_t dst = alarm_next(&b, at(2027, 3, 28, 0, 0));
    struct tm lt;
    localtime_r(&dst, &lt);
    CHECK(lt.tm_mday == 28 && lt.tm_hour == 3 && lt.tm_min == 30);
    /* And 02:30 on its last day rings once, the first time round. */
    CHECK_INT(alarm_next(&b, at(2027, 10, 31, 0, 0)), at(2027, 10, 31, 0, 0) + (2 * 3600 + 30 * 60));

    /* The days as text. */
    char t[48];
    alarm_days_text(ALARM_ALL_DAYS, t, sizeof(t));
    CHECK_STR(t, "hver dag");
    alarm_days_text(ALARM_WORKDAYS, t, sizeof(t));
    CHECK_STR(t, "mandag-fredag");
    alarm_days_text(0x60, t, sizeof(t));
    CHECK_STR(t, "l\xC3\xB8rdag og s\xC3\xB8ndag");
    alarm_days_text(0x15, t, sizeof(t));
    CHECK_STR(t, "man, ons, fre");
    alarm_days_text(0x04, t, sizeof(t));
    CHECK_STR(t, "onsdag");
    alarm_days_text(0x0E, t, sizeof(t));
    CHECK_STR(t, "tirsdag-torsdag");
    alarm_days_text(0x03, t, sizeof(t));
    CHECK_STR(t, "man, tir");
    alarm_days_text(0x41, t, sizeof(t));
    CHECK_STR(t, "man, s\xC3\xB8n");

    /* Saved and read back; one not whole left out. */
    test_nvs_clear();
    alarm_t list[ALARM_MAX] = { a, make(9, 0, 0x60, 2, 1), a }, back[ALARM_MAX];
    CHECK_INT(alarm_load(back), 0);
    CHECK(alarm_save(list, 2) == ESP_OK);
    CHECK_INT(alarm_load(back), 2);
    CHECK(memcmp(back, list, 2 * sizeof(alarm_t)) == 0);
    list[2].volume = 0;
    CHECK(alarm_save(list, 3) == ESP_OK);
    CHECK_INT(alarm_load(back), 2);
    CHECK(alarm_save(list, 0) == ESP_OK);
    CHECK_INT(alarm_load(back), 0);

    /* The backup's JSON, and back. */
    list[1].on = 0;
    cJSON *j = alarm_to_json(list, 2);
    char *s = cJSON_PrintUnformatted(j);
    CHECK(strstr(s, "\"time\":\"06:30\",\"days\":[1,2,3,4,5],\"every_weeks\":1") != NULL);
    char err[96];
    CHECK_INT(alarm_from_json(j, back, err, sizeof(err)), 2);
    CHECK(memcmp(back, list, 2 * sizeof(alarm_t)) == 0);
    cJSON_Delete(j);
    free(s);
    j = cJSON_Parse("[{\"on\":true,\"time\":\"25:00\",\"days\":[1],\"every_weeks\":1,\"volume\":10,"
                    "\"room\":\"Stua\",\"radio\":\"p4\"}]");
    CHECK_INT(alarm_from_json(j, back, err, sizeof(err)), -1);
    cJSON_Delete(j);
    j = cJSON_Parse("[{\"on\":true,\"time\":\"05:45\",\"days\":[6,7],\"every_weeks\":1,\"volume\":10,"
                    "\"room\":\"Stua\",\"radio\":\"p4\"}]");
    CHECK_INT(alarm_from_json(j, back, err, sizeof(err)), 1);
    CHECK(back[0].hour == 5 && back[0].minute == 45 && back[0].days == 0x60 && back[0].on);
    cJSON_Delete(j);
    j = cJSON_Parse("[{},{},{},{}]");
    CHECK_INT(alarm_from_json(j, back, err, sizeof(err)), -1);
    cJSON_Delete(j);

    /* In the settings backup, and an older one without them. */
    static app_config_t cfg;
    test_nvs_clear();
    app_config_load(&cfg);
    list[1].on = 1;
    char *bk = app_config_to_json_alarms(&cfg, false, NULL, -1, list, 2);
    CHECK(bk != NULL && strstr(bk, "\"alarms\"") != NULL);
    CHECK_INT(app_config_alarms_from_json(bk, back, err, sizeof(err)), 2);
    CHECK(memcmp(back, list, 2 * sizeof(alarm_t)) == 0);
    cJSON_free(bk);
    bk = app_config_to_json(&cfg, false, NULL, -1);
    CHECK_INT(app_config_alarms_from_json(bk, back, err, sizeof(err)), -2);
    cJSON_free(bk);
    CHECK_INT(app_config_alarms_from_json("{\"alarms\":[{\"time\":\"7\"}]}", back, err, sizeof(err)), -1);
}
