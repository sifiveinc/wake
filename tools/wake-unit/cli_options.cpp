/*
 * Copyright 2023 SiFive, Inc.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You should have received a copy of LICENSE.Apache2 along with
 * this software. If not, you may obtain a copy at
 *
 *    https://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */
#include "../tools/wake/cli_options.h"

#include <string.h>

#include "unit.h"

TEST(cli_options_basic) {
  {
    char *argv[] = {(char *)"wake", (char *)"--help", nullptr};

    CommandLineOptions clo(sizeof(argv) / sizeof(*argv), argv);

    EXPECT_TRUE(clo.help);
    EXPECT_FALSE(clo.init);
    EXPECT_EQUAL(1, clo.argc);
  }

  {
    char *argv[] = {(char *)"wake", (char *)"-v", (char *)"-x", (char *)"Unit", nullptr};

    CommandLineOptions clo(sizeof(argv) / sizeof(*argv), argv);

    EXPECT_TRUE(clo.verbose);
    EXPECT_EQUAL("Unit", clo.exec);
    EXPECT_EQUAL(1, clo.argc);
  }

  {
    char *argv[] = {(char *)"wake", (char *)"--failed", (char *)"--script", nullptr};

    CommandLineOptions clo(sizeof(argv) / sizeof(*argv), argv);

    EXPECT_TRUE(clo.failed);
    EXPECT_TRUE(clo.script);
    EXPECT_EQUAL(1, clo.argc);
  }
}

TEST(cli_options_target) {
  char *argv[] = {(char *)"wake", (char *)"-v", (char *)"build", (char *)"default", nullptr};

  CommandLineOptions clo(sizeof(argv) / sizeof(*argv), argv);

  EXPECT_TRUE(clo.verbose);
  EXPECT_EQUAL(3, clo.argc);
  EXPECT_EQUAL("build", clo.argv[1]);
  EXPECT_EQUAL("default", clo.argv[2]);
}

// Timeline is done poorly and relies on positional args even though it only
// has 3 possible values
TEST(cli_options_timline) {
  {
    char *argv[] = {(char *)"wake", (char *)"--timeline", nullptr};

    CommandLineOptions clo(sizeof(argv) / sizeof(*argv), argv);

    EXPECT_TRUE(clo.timeline);
    EXPECT_EQUAL(1, clo.argc);
  }

  {
    char *argv[] = {(char *)"wake", (char *)"--timeline", (char *)"file-accesses", nullptr};

    CommandLineOptions clo(sizeof(argv) / sizeof(*argv), argv);

    EXPECT_TRUE(clo.timeline);
    EXPECT_EQUAL(2, clo.argc);
    EXPECT_EQUAL("file-accesses", clo.argv[1]);
  }

  {
    char *argv[] = {(char *)"wake", (char *)"--timeline", (char *)"job-reflections", nullptr};

    CommandLineOptions clo(sizeof(argv) / sizeof(*argv), argv);

    EXPECT_TRUE(clo.timeline);
    EXPECT_EQUAL(2, clo.argc);
    EXPECT_EQUAL("job-reflections", clo.argv[1]);
  }

  // --timline may only have 3 different values, "", "job-reflections", or "file-accesses"
  // "invalid-value" is none of those, and thus should result in a validation failure
  // but it doesn't currently.
  {
    char *argv[] = {(char *)"wake", (char *)"--timeline", (char *)"invalid-value", nullptr};

    CommandLineOptions clo(sizeof(argv) / sizeof(*argv), argv);

    EXPECT_TRUE(clo.timeline);
    EXPECT_EQUAL(2, clo.argc);
    EXPECT_EQUAL("invalid-value", clo.argv[1]);
    bool has_error = (bool)clo.validate();
    EXPECT_FALSE(has_error);
  }
}

TEST(cli_options_shebang) {
  {
    char *argv[] = {(char *)"wake", (char *)"-:", (char *)"funcName", nullptr};

    CommandLineOptions clo(sizeof(argv) / sizeof(*argv), argv);

    EXPECT_EQUAL("funcName", clo.shebang);
    EXPECT_EQUAL(1, clo.argc);
    bool has_error = (bool)clo.validate();
    EXPECT_TRUE(has_error);
  }

  {
    char *argv[] = {(char *)"wake", (char *)"-:", (char *)"funcName", (char *)"./in/directory",
                    nullptr};

    CommandLineOptions clo(sizeof(argv) / sizeof(*argv), argv);

    EXPECT_EQUAL("funcName", clo.shebang);
    EXPECT_EQUAL(2, clo.argc);
    EXPECT_EQUAL("./in/directory", clo.argv[1]);
  }
}

TEST(cli_options_history_and_run_id) {
  {
    char *argv[] = {(char *)"wake", (char *)"--history", (char *)"--run-id", (char *)"12", nullptr};

    CommandLineOptions clo(sizeof(argv) / sizeof(*argv), argv);

    EXPECT_TRUE(clo.history);
    EXPECT_FALSE((bool)clo.validate());
    EXPECT_EQUAL(1u, clo.run_ids.size());
    EXPECT_EQUAL(12, clo.run_ids[0]);
  }

  {
    char *argv[] = {(char *)"wake", (char *)"--history", (char *)"--run-id",
                    (char *)"1,2",  (char *)"--run-id",  (char *)"3",
                    nullptr};

    CommandLineOptions clo(sizeof(argv) / sizeof(*argv), argv);

    EXPECT_TRUE(clo.history);
    EXPECT_FALSE((bool)clo.validate());
    EXPECT_EQUAL(3u, clo.run_ids.size());
    EXPECT_EQUAL(1, clo.run_ids[0]);
    EXPECT_EQUAL(2, clo.run_ids[1]);
    EXPECT_EQUAL(3, clo.run_ids[2]);
  }

  {
    char *argv[] = {(char *)"wake", (char *)"--run-id", (char *)"12", (char *)"--simple", nullptr};
    CommandLineOptions clo(sizeof(argv) / sizeof(*argv), argv);
    EXPECT_FALSE((bool)clo.validate());
    EXPECT_EQUAL(1u, clo.run_ids.size());
    EXPECT_EQUAL(12, clo.run_ids[0]);
  }

  {
    char *argv[] = {(char *)"wake", (char *)"--history", (char *)"-v", nullptr};
    CommandLineOptions clo(sizeof(argv) / sizeof(*argv), argv);
    EXPECT_TRUE(clo.history);
    EXPECT_TRUE(clo.verbose);
    EXPECT_FALSE((bool)clo.validate());
  }

  {
    char *argv[] = {(char *)"wake", (char *)"--history", (char *)"--last", nullptr};
    CommandLineOptions clo(sizeof(argv) / sizeof(*argv), argv);
    EXPECT_TRUE(clo.history);
    EXPECT_TRUE(clo.last_use);
    EXPECT_FALSE((bool)clo.validate());
  }

  {
    char *argv[] = {(char *)"wake", (char *)"--history", (char *)"--last-executed", nullptr};
    CommandLineOptions clo(sizeof(argv) / sizeof(*argv), argv);
    EXPECT_TRUE(clo.history);
    EXPECT_TRUE(clo.last_exe);
    EXPECT_FALSE((bool)clo.validate());
  }

  {
    char *argv[] = {(char *)"wake", (char *)"--history", (char *)"--run-id", (char *)"abc",
                    nullptr};
    CommandLineOptions clo(sizeof(argv) / sizeof(*argv), argv);
    EXPECT_TRUE((bool)clo.validate());
  }

  {
    char *argv[] = {(char *)"wake", (char *)"--history", (char *)"--run-id", (char *)"0", nullptr};
    CommandLineOptions clo(sizeof(argv) / sizeof(*argv), argv);
    EXPECT_TRUE((bool)clo.validate());
  }

  {
    char *argv[] = {(char *)"wake", (char *)"--history", (char *)"--run-id", (char *)"1,,2",
                    nullptr};
    CommandLineOptions clo(sizeof(argv) / sizeof(*argv), argv);
    EXPECT_TRUE((bool)clo.validate());
  }

  {
    char *argv[] = {(char *)"wake", (char *)"--history", (char *)"--run-id",
                    (char *)"1",    (char *)"--last",    nullptr};
    CommandLineOptions clo(sizeof(argv) / sizeof(*argv), argv);
    EXPECT_TRUE((bool)clo.validate());
  }

  {
    char *argv[] = {(char *)"wake", (char *)"--history",       (char *)"--run-id",
                    (char *)"1",    (char *)"--last-executed", nullptr};
    CommandLineOptions clo(sizeof(argv) / sizeof(*argv), argv);
    EXPECT_TRUE((bool)clo.validate());
  }

  {
    char *argv[] = {(char *)"wake", (char *)"--history", (char *)"--last",
                    (char *)"--last-executed", nullptr};
    CommandLineOptions clo(sizeof(argv) / sizeof(*argv), argv);
    EXPECT_TRUE((bool)clo.validate());
  }

  {
    char *argv[] = {(char *)"wake", (char *)"--history", (char *)"--active", nullptr};
    CommandLineOptions clo(sizeof(argv) / sizeof(*argv), argv);
    EXPECT_TRUE((bool)clo.validate());
  }

  {
    char *argv[] = {(char *)"wake", (char *)"--history", (char *)"--queued", nullptr};
    CommandLineOptions clo(sizeof(argv) / sizeof(*argv), argv);
    EXPECT_TRUE((bool)clo.validate());
  }

  {
    char *argv[] = {(char *)"wake", (char *)"--history", (char *)"--in-flight", nullptr};
    CommandLineOptions clo(sizeof(argv) / sizeof(*argv), argv);
    EXPECT_TRUE((bool)clo.validate());
  }

  {
    char *argv[] = {(char *)"wake", (char *)"--ps", (char *)"--history", nullptr};
    CommandLineOptions clo(sizeof(argv) / sizeof(*argv), argv);
    EXPECT_TRUE((bool)clo.validate());
  }

  {
    char *argv[] = {(char *)"wake", (char *)"--ps", (char *)"--run-id", (char *)"1", nullptr};
    CommandLineOptions clo(sizeof(argv) / sizeof(*argv), argv);
    EXPECT_TRUE((bool)clo.validate());
  }

  {
    char *argv[] = {(char *)"wake", (char *)"--ps", (char *)"--last", nullptr};
    CommandLineOptions clo(sizeof(argv) / sizeof(*argv), argv);
    EXPECT_TRUE((bool)clo.validate());
  }

  {
    char *argv[] = {(char *)"wake", (char *)"--history", (char *)"--cached", nullptr};
    CommandLineOptions clo(sizeof(argv) / sizeof(*argv), argv);
    EXPECT_TRUE(clo.history);
    EXPECT_TRUE(clo.cached);
    EXPECT_FALSE((bool)clo.validate());
  }

  {
    char *argv[] = {(char *)"wake", (char *)"--history", (char *)"--run-id",
                    (char *)"1",    (char *)"--cached",  nullptr};
    CommandLineOptions clo(sizeof(argv) / sizeof(*argv), argv);
    EXPECT_FALSE((bool)clo.validate());
  }

  {
    char *argv[] = {(char *)"wake", (char *)"--history", (char *)"--last", (char *)"--cached",
                    nullptr};
    CommandLineOptions clo(sizeof(argv) / sizeof(*argv), argv);
    EXPECT_FALSE((bool)clo.validate());
  }

  {
    char *argv[] = {(char *)"wake", (char *)"--cached", nullptr};
    CommandLineOptions clo(sizeof(argv) / sizeof(*argv), argv);
    EXPECT_TRUE((bool)clo.validate());
  }

  {
    char *argv[] = {(char *)"wake", (char *)"--history", (char *)"--last-executed",
                    (char *)"--cached", nullptr};
    CommandLineOptions clo(sizeof(argv) / sizeof(*argv), argv);
    EXPECT_TRUE((bool)clo.validate());
  }

  {
    char *argv[] = {(char *)"wake", (char *)"--ps", (char *)"--last-executed", nullptr};
    CommandLineOptions clo(sizeof(argv) / sizeof(*argv), argv);
    EXPECT_TRUE((bool)clo.validate());
  }

  {
    char *argv[] = {(char *)"wake", (char *)"--history", (char *)"-vv", nullptr};
    CommandLineOptions clo(sizeof(argv) / sizeof(*argv), argv);
    EXPECT_TRUE(clo.history);
    EXPECT_EQUAL(2, clo.verbose);
    EXPECT_FALSE((bool)clo.validate());
  }

  {
    char *argv[] = {(char *)"wake", (char *)"--history", (char *)"-n", (char *)"5", nullptr};
    CommandLineOptions clo(sizeof(argv) / sizeof(*argv), argv);
    EXPECT_TRUE(clo.history);
    EXPECT_FALSE((bool)clo.validate());
    EXPECT_TRUE(clo.limit.has_value());
    EXPECT_EQUAL(5, *clo.limit);
  }

  {
    char *argv[] = {(char *)"wake", (char *)"--history", (char *)"--limit", (char *)"0", nullptr};
    CommandLineOptions clo(sizeof(argv) / sizeof(*argv), argv);
    EXPECT_FALSE((bool)clo.validate());
    EXPECT_TRUE(clo.limit.has_value());
    EXPECT_EQUAL(0, *clo.limit);
  }

  {
    char *argv[] = {(char *)"wake", (char *)"--history", (char *)"-v",
                    (char *)"-n",   (char *)"10",        nullptr};
    CommandLineOptions clo(sizeof(argv) / sizeof(*argv), argv);
    EXPECT_EQUAL(1, clo.verbose);
    EXPECT_FALSE((bool)clo.validate());
    EXPECT_TRUE(clo.limit.has_value());
    EXPECT_EQUAL(10, *clo.limit);
  }

  {
    char *argv[] = {(char *)"wake", (char *)"--history", (char *)"--run-id",
                    (char *)"2",    (char *)"-n",        (char *)"15",
                    nullptr};
    CommandLineOptions clo(sizeof(argv) / sizeof(*argv), argv);
    EXPECT_FALSE((bool)clo.validate());
    EXPECT_TRUE(clo.limit.has_value());
    EXPECT_EQUAL(15, *clo.limit);
  }

  {
    char *argv[] = {(char *)"wake", (char *)"--history", (char *)"--run-id",
                    (char *)"2",    (char *)"-vv",       nullptr};
    CommandLineOptions clo(sizeof(argv) / sizeof(*argv), argv);
    EXPECT_EQUAL(2, clo.verbose);
    EXPECT_FALSE((bool)clo.validate());
  }

  {
    char *argv[] = {(char *)"wake", (char *)"-n", (char *)"5", nullptr};
    CommandLineOptions clo(sizeof(argv) / sizeof(*argv), argv);
    EXPECT_TRUE((bool)clo.validate());
  }

  {
    char *argv[] = {(char *)"wake", (char *)"--history", (char *)"-n", (char *)"abc", nullptr};
    CommandLineOptions clo(sizeof(argv) / sizeof(*argv), argv);
    EXPECT_TRUE((bool)clo.validate());
  }

  {
    char *argv[] = {(char *)"wake", (char *)"--history", (char *)"-n", (char *)"-1", nullptr};
    CommandLineOptions clo(sizeof(argv) / sizeof(*argv), argv);
    EXPECT_TRUE((bool)clo.validate());
  }

  {
    char *argv[] = {(char *)"wake", (char *)"--history", (char *)"-vv",
                    (char *)"-n",   (char *)"5",         nullptr};
    CommandLineOptions clo(sizeof(argv) / sizeof(*argv), argv);
    EXPECT_TRUE((bool)clo.validate());
  }
}
