#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bms_test.h"
#include "web_command.h"

static int parse(const char *text, web_command_request *out)
{
    char err[128];
    return web_command_parse(text, strlen(text), out, err, sizeof(err));
}

TEST(test_valid)
{
    web_command_request req;
    CHECK_INT(parse("{\"action\":\"charge\",\"enable\":true,\"pack\":\"all\"}",
                    &req),
              BMS_OK);
    CHECK_STREQ(req.action, "charge");
    CHECK_INT(req.enable, 1);
    CHECK_STREQ(req.pack, "all");

    CHECK_INT(parse("{\"action\":\"discharge\",\"enable\":false,\"pack\":3}",
                    &req),
              BMS_OK);
    CHECK_STREQ(req.action, "discharge");
    CHECK_INT(req.enable, 0);
    CHECK_STREQ(req.pack, "3");

    CHECK_INT(parse("{\"cmd\":\"clear\",\"pack\":\"#2\"}", &req), BMS_OK);
    CHECK_STREQ(req.action, "clear");
    CHECK_STREQ(req.pack, "#2");

    CHECK_INT(parse("{\"action\":\"restart\",\"enable\":1}", &req), BMS_OK);
    CHECK_STREQ(req.pack, "all");
    CHECK_INT(req.enable, 1);
}

TEST(test_invalid)
{
    web_command_request req;
    CHECK(parse("{}", &req) != BMS_OK);
    CHECK(parse("{\"action\":3}", &req) != BMS_OK);
    CHECK(parse("{\"action\":\"charge\",\"pack\":[1]}", &req) != BMS_OK);
    CHECK(parse("not json", &req) != BMS_OK);
    CHECK(parse("", &req) != BMS_OK);
}

static void run_tests(void)
{
    RUN(test_valid);
    RUN(test_invalid);
}

TEST_MAIN("webd/command")
