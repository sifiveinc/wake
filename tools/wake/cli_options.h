/*
 * Copyright 2022 SiFive, Inc.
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

#pragma once

#include <sys/stat.h>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <climits>
#include <cstdlib>
#include <optional>
#include <string>
#include <vector>

#include "gopt/gopt-arg.h"
#include "gopt/gopt.h"
#include "wcl/iterator.h"

struct CommandLineOptions {
  bool check;
  int verbose;
  bool debug;
  bool quiet;
  bool wait;
  bool workspace;
  bool tty;
  bool batch;
  bool fwarning;
  int profileh;
  bool last_use;
  bool last_exe;
  bool history;
  bool cached;
  bool ps;
  bool attach;
  bool active;
  bool lsp;
  bool failed;
  bool script;
  bool metadata;
  bool simple_metadata;
  bool json;
  bool version;
  bool html;
  bool global;
  bool help;
  bool config;
  bool debugdb;
  bool parse;
  bool tcheck;
  bool dumpssa;
  bool optim;
  bool exports;
  bool timeline;
  bool simple_timeline;
  bool simple;
  bool canceled;
  bool queued;
  bool in_flight;
  bool clean;
  bool prune;
  bool list_outputs;
  bool include_hidden;
  bool rm;
  bool recursive;
  std::optional<bool> log_header_align;
  std::optional<bool> cache_miss_on_failure;

  const char *percent_str;
  const char *jobs_str;
  const char *memory_str;
  const char *heapf;
  const char *heappivot;
  const char *profile;
  const char *init;
  const char *chdir;
  const char *in;
  const char *exec;
  char *shebang;
  const char *tagdag;
  const char *taguri;
  const char *api;
  const char *fd1;
  const char *fd2;
  const char *fd3;
  const char *fd4;
  const char *fd5;
  const char *label_filter;  // TODO: Allow unions of multiple filters
  const char *log_header;
  const char *user_config;
  const char *attach_job_id;
  const char *limit_str;

  std::optional<int64_t> log_header_source_width;
  std::optional<int> limit;

  std::vector<std::vector<std::string>> job_ids = {};
  std::vector<std::string> run_id_args = {};
  std::vector<int> run_ids = {};
  std::vector<std::vector<std::string>> input_files = {};
  std::vector<std::vector<std::string>> output_files = {};
  std::vector<std::vector<std::string>> labels = {};
  std::vector<std::vector<std::string>> tags = {};
  std::vector<std::string> properties = {};

  int argc;
  char **argv;

  CommandLineOptions(int argc_in, char **argv_in) {
    argv = argv_in;
    std::vector<char *> job_ids_buffer(argc_in, nullptr);
    std::vector<char *> run_ids_buffer(argc_in, nullptr);
    std::vector<char *> input_files_buffer(argc_in, nullptr);
    std::vector<char *> output_files_buffer(argc_in, nullptr);
    std::vector<char *> labels_buffer(argc_in, nullptr);
    std::vector<char *> tags_buffer(argc_in, nullptr);
    std::vector<char *> properties_buffer(argc_in, nullptr);

    // clang-format off
    struct option options[] {
      {'p', "percent", GOPT_ARGUMENT_REQUIRED | GOPT_ARGUMENT_NO_HYPHEN},
      {'j', "jobs", GOPT_ARGUMENT_REQUIRED | GOPT_ARGUMENT_NO_HYPHEN},
      {'m', "memory", GOPT_ARGUMENT_REQUIRED | GOPT_ARGUMENT_NO_HYPHEN},
      {'c', "check", GOPT_ARGUMENT_FORBIDDEN},
      {'v', "verbose", GOPT_ARGUMENT_FORBIDDEN | GOPT_REPEATABLE},
      {'d', "debug", GOPT_ARGUMENT_FORBIDDEN},
      {'q', "quiet", GOPT_ARGUMENT_FORBIDDEN},
      {0, "no-wait", GOPT_ARGUMENT_FORBIDDEN},
      {0, "no-workspace", GOPT_ARGUMENT_FORBIDDEN},
      {0, "no-tty", GOPT_ARGUMENT_FORBIDDEN},
      {0, "batch", GOPT_ARGUMENT_FORBIDDEN},
      {0, "fatal-warnings", GOPT_ARGUMENT_FORBIDDEN},
      {0, "heap-factor", GOPT_ARGUMENT_REQUIRED | GOPT_ARGUMENT_NO_HYPHEN},
      {0, "heap-pivot", GOPT_ARGUMENT_REQUIRED | GOPT_ARGUMENT_NO_HYPHEN},
      {0, "profile-heap", GOPT_ARGUMENT_FORBIDDEN | GOPT_REPEATABLE},
      {0, "profile", GOPT_ARGUMENT_REQUIRED},
      {'C', "chdir", GOPT_ARGUMENT_REQUIRED},
      {0, "in", GOPT_ARGUMENT_REQUIRED},
      {'x', "exec", GOPT_ARGUMENT_REQUIRED},
      {0, "job", GOPT_ARGUMENT_REQUIRED | GOPT_REPEATABLE_VALUE, job_ids_buffer.data(), (unsigned int)argc_in},
      {0, "run-id", GOPT_ARGUMENT_REQUIRED | GOPT_REPEATABLE_VALUE, run_ids_buffer.data(), (unsigned int)argc_in},
      {'i', "input", GOPT_ARGUMENT_REQUIRED | GOPT_REPEATABLE_VALUE, input_files_buffer.data(), (unsigned int)argc_in},
      {'o', "output", GOPT_ARGUMENT_REQUIRED | GOPT_REPEATABLE_VALUE, output_files_buffer.data(), (unsigned int)argc_in},
      {0, "label", GOPT_ARGUMENT_REQUIRED | GOPT_REPEATABLE_VALUE, labels_buffer.data(), (unsigned int)argc_in},
      {0, "tag", GOPT_ARGUMENT_REQUIRED | GOPT_REPEATABLE_VALUE, tags_buffer.data(), (unsigned int)argc_in},
      {0, "property", GOPT_ARGUMENT_REQUIRED | GOPT_REPEATABLE_VALUE, properties_buffer.data(), (unsigned int)argc_in},
      {'l', "last", GOPT_ARGUMENT_FORBIDDEN},
      {0, "last-used", GOPT_ARGUMENT_FORBIDDEN},
      {0, "last-executed", GOPT_ARGUMENT_FORBIDDEN},
      {0, "history", GOPT_ARGUMENT_FORBIDDEN},
      {'n', "limit", GOPT_ARGUMENT_REQUIRED},
      {0, "cached", GOPT_ARGUMENT_FORBIDDEN},
      {0, "ps", GOPT_ARGUMENT_FORBIDDEN},
      {0, "attach", GOPT_ARGUMENT_REQUIRED},
      {0, "active", GOPT_ARGUMENT_FORBIDDEN},
      {0, "queued", GOPT_ARGUMENT_FORBIDDEN},
      {0, "in-flight", GOPT_ARGUMENT_FORBIDDEN},
      {0, "lsp", GOPT_ARGUMENT_FORBIDDEN},
      {'f', "failed", GOPT_ARGUMENT_FORBIDDEN},
      {'s', "script", GOPT_ARGUMENT_FORBIDDEN},
      {0, "metadata", GOPT_ARGUMENT_FORBIDDEN},
      {0, "simple-metadata", GOPT_ARGUMENT_FORBIDDEN},
      {0, "json", GOPT_ARGUMENT_FORBIDDEN},
      {0, "init", GOPT_ARGUMENT_REQUIRED},
      {0, "version", GOPT_ARGUMENT_FORBIDDEN},
      {'g', "globals", GOPT_ARGUMENT_FORBIDDEN},
      {'e', "exports", GOPT_ARGUMENT_FORBIDDEN},
      {0, "html", GOPT_ARGUMENT_FORBIDDEN},
      {0, "timeline", GOPT_ARGUMENT_FORBIDDEN},
      {0, "simple-timeline", GOPT_ARGUMENT_FORBIDDEN},
      {0, "simple", GOPT_ARGUMENT_FORBIDDEN},
      {0, "canceled", GOPT_ARGUMENT_FORBIDDEN},
      {'h', "help", GOPT_ARGUMENT_FORBIDDEN},
      {0, "config", GOPT_ARGUMENT_FORBIDDEN},
      {0, "debug-db", GOPT_ARGUMENT_FORBIDDEN},
      {0, "stop-after-parse", GOPT_ARGUMENT_FORBIDDEN},
      {0, "stop-after-type-check", GOPT_ARGUMENT_FORBIDDEN},
      {0, "stop-after-ssa", GOPT_ARGUMENT_FORBIDDEN},
      {0, "no-optimize", GOPT_ARGUMENT_FORBIDDEN},
      {0, "tag-dag", GOPT_ARGUMENT_REQUIRED},
      {0, "tag-uri", GOPT_ARGUMENT_REQUIRED},
      {0, "export-api", GOPT_ARGUMENT_REQUIRED},
      {0, "stdout", GOPT_ARGUMENT_REQUIRED},
      {0, "stderr", GOPT_ARGUMENT_REQUIRED},
      {0, "clean", GOPT_ARGUMENT_FORBIDDEN },
      {0, "prune", GOPT_ARGUMENT_FORBIDDEN },
      {0, "list-outputs", GOPT_ARGUMENT_FORBIDDEN },
      {0, "rm", GOPT_ARGUMENT_FORBIDDEN },
      {'r', "recursive", GOPT_ARGUMENT_FORBIDDEN},
      {0, "fd:3", GOPT_ARGUMENT_REQUIRED},
      {0, "fd:4", GOPT_ARGUMENT_REQUIRED},
      {0, "fd:5", GOPT_ARGUMENT_REQUIRED},
      {0, "label-filter", GOPT_ARGUMENT_REQUIRED},
      {0, "log-header", GOPT_ARGUMENT_REQUIRED},
      {0, "log-header-source-width", GOPT_ARGUMENT_REQUIRED},
      {0, "log-header-align", GOPT_ARGUMENT_FORBIDDEN},
      {0, "no-log-header-align", GOPT_ARGUMENT_FORBIDDEN},
      {0, "cache-miss-on-failure", GOPT_ARGUMENT_FORBIDDEN},
      {0, "no-cache-miss-on-failure", GOPT_ARGUMENT_FORBIDDEN},
      {0, "user-config", GOPT_ARGUMENT_REQUIRED},
      {':', "shebang", GOPT_ARGUMENT_REQUIRED},
      {0, "include-hidden", GOPT_ARGUMENT_FORBIDDEN},
      {0, 0, GOPT_LAST}
    };
    // clang-format on

    argc = gopt(argv, options);
    gopt_errors(argv[0], options);

    check = arg(options, "check")->count;
    verbose = arg(options, "verbose")->count;
    debug = arg(options, "debug")->count;
    quiet = arg(options, "quiet")->count;
    wait = !arg(options, "no-wait")->count;
    workspace = !arg(options, "no-workspace")->count;
    tty = !arg(options, "no-tty")->count;
    batch = arg(options, "batch")->count;
    fwarning = arg(options, "fatal-warnings")->count;
    profileh = arg(options, "profile-heap")->count;
    last_use = arg(options, "last")->count || arg(options, "last-used")->count;
    last_exe = arg(options, "last-executed")->count;
    history = arg(options, "history")->count;
    cached = arg(options, "cached")->count;
    ps = arg(options, "ps")->count;
    attach = arg(options, "attach")->count;
    active = arg(options, "active")->count;
    queued = arg(options, "queued")->count;
    in_flight = arg(options, "in-flight")->count;
    lsp = arg(options, "lsp")->count;
    failed = arg(options, "failed")->count;
    script = arg(options, "script")->count;
    metadata = arg(options, "metadata")->count;
    simple_metadata = arg(options, "simple-metadata")->count;
    json = arg(options, "json")->count;
    version = arg(options, "version")->count;
    html = arg(options, "html")->count;
    global = arg(options, "globals")->count;
    help = arg(options, "help")->count;
    config = arg(options, "config")->count;
    debugdb = arg(options, "debug-db")->count;
    parse = arg(options, "stop-after-parse")->count;
    tcheck = arg(options, "stop-after-type-check")->count;
    dumpssa = arg(options, "stop-after-ssa")->count;
    optim = !arg(options, "no-optimize")->count;
    exports = arg(options, "exports")->count;
    timeline = arg(options, "timeline")->count;
    simple_timeline = arg(options, "simple-timeline")->count;
    simple = arg(options, "simple")->count;
    canceled = arg(options, "canceled")->count;
    clean = arg(options, "clean")->count;
    prune = arg(options, "prune")->count;
    list_outputs = arg(options, "list-outputs")->count;
    include_hidden = arg(options, "include-hidden")->count;
    rm = arg(options, "rm")->count;
    recursive = arg(options, "recursive")->count;

    percent_str = arg(options, "percent")->argument;
    jobs_str = arg(options, "jobs")->argument;
    memory_str = arg(options, "memory")->argument;
    heapf = arg(options, "heap-factor")->argument;
    heappivot = arg(options, "heap-pivot")->argument;
    profile = arg(options, "profile")->argument;
    init = arg(options, "init")->argument;
    chdir = arg(options, "chdir")->argument;
    in = arg(options, "in")->argument;
    exec = arg(options, "exec")->argument;
    shebang = arg(options, "shebang")->argument;
    tagdag = arg(options, "tag-dag")->argument;
    taguri = arg(options, "tag-uri")->argument;
    api = arg(options, "export-api")->argument;
    fd1 = arg(options, "stdout")->argument;
    fd2 = arg(options, "stderr")->argument;
    fd3 = arg(options, "fd:3")->argument;
    fd4 = arg(options, "fd:4")->argument;
    fd5 = arg(options, "fd:5")->argument;
    label_filter = arg(options, "label-filter")->argument;
    log_header = arg(options, "log-header")->argument;
    user_config = arg(options, "user-config")->argument;
    attach_job_id = arg(options, "attach")->argument;
    limit_str = arg(options, "limit")->argument;

    if (arg(options, "log-header-align")->count) {
      log_header_align = std::make_optional(true);
    }

    if (arg(options, "no-log-header-align")->count) {
      log_header_align = std::make_optional(false);
    }

    if (arg(options, "cache-miss-on-failure")->count) {
      cache_miss_on_failure = std::make_optional(true);
    }

    if (arg(options, "no-cache-miss-on-failure")->count) {
      cache_miss_on_failure = std::make_optional(false);
    }

    auto lhsw_str = arg(options, "log-header-source-width")->argument;
    if (lhsw_str) log_header_source_width = std::optional<int64_t>{std::stol(lhsw_str)};

    for (unsigned int i = 0; i < arg(options, "job")->count; i++) {
      std::string line(job_ids_buffer[i]);
      std::vector<std::string> parts = wcl::split_by_fn(
          ',', line.begin(), line.end(), [](auto a, auto b) { return std::string(a, b); });
      job_ids.emplace_back(std::move(parts));
    }

    for (unsigned int i = 0; i < arg(options, "run-id")->count; i++) {
      std::string line(run_ids_buffer[i]);
      std::vector<std::string> parts = wcl::split_by_fn(
          ',', line.begin(), line.end(), [](auto a, auto b) { return std::string(a, b); });
      for (auto &part : parts) {
        run_id_args.emplace_back(std::move(part));
      }
    }

    for (unsigned int i = 0; i < arg(options, "input")->count; i++) {
      std::string line(input_files_buffer[i]);
      std::vector<std::string> parts = wcl::split_by_fn(
          ',', line.begin(), line.end(), [](auto a, auto b) { return std::string(a, b); });
      input_files.emplace_back(std::move(parts));
    }

    for (unsigned int i = 0; i < arg(options, "output")->count; i++) {
      std::string line(output_files_buffer[i]);
      std::vector<std::string> parts = wcl::split_by_fn(
          ',', line.begin(), line.end(), [](auto a, auto b) { return std::string(a, b); });
      output_files.emplace_back(std::move(parts));
    }

    for (unsigned int i = 0; i < arg(options, "label")->count; i++) {
      std::string line(labels_buffer[i]);
      std::vector<std::string> parts = wcl::split_by_fn(
          ',', line.begin(), line.end(), [](auto a, auto b) { return std::string(a, b); });
      labels.emplace_back(std::move(parts));
    }

    for (unsigned int i = 0; i < arg(options, "tag")->count; i++) {
      std::string line(tags_buffer[i]);
      std::vector<std::string> parts = wcl::split_by_fn(
          ',', line.begin(), line.end(), [](auto a, auto b) { return std::string(a, b); });
      tags.emplace_back(std::move(parts));
    }

    for (unsigned int i = 0; i < arg(options, "property")->count; i++) {
      properties.emplace_back(properties_buffer[i]);
    }

    if (!percent_str) {
      percent_str = getenv("WAKE_PERCENT");
    }

    if (!memory_str) {
      memory_str = getenv("WAKE_MEMORY");
    }

    if (!jobs_str) {
      jobs_str = getenv("WAKE_JOBS");
    }
  }

  std::optional<std::string> validate() {
    if (quiet && verbose) {
      return std::optional<std::string>{"Cannot specify both -v and -q!"};
    }

    if (attach) {
      if (!job_ids.empty()) {
        return std::optional<std::string>{"--attach takes a job id directly; do not use --job!"};
      }
    }

    run_ids.clear();
    if (!run_id_args.empty()) {
      if (last_use || last_exe) {
        return std::optional<std::string>{
            "Cannot combine --run-id with --last, --last-used, or --last-executed."};
      }
      for (const auto &raw : run_id_args) {
        if (raw.empty() ||
            !std::all_of(raw.begin(), raw.end(), [](unsigned char c) { return std::isdigit(c); })) {
          return std::optional<std::string>{"--run-id: invalid run id '" + raw + "'"};
        }
        errno = 0;
        char *end = nullptr;
        long val = std::strtol(raw.c_str(), &end, 10);
        if (errno != 0 || !end || *end != '\0' || val <= 0 || val > INT_MAX) {
          return std::optional<std::string>{"--run-id: invalid run id '" + raw + "'"};
        }
        run_ids.push_back(static_cast<int>(val));
      }
    }

    if (ps && (history || !run_ids.empty() || last_use || last_exe)) {
      return std::optional<std::string>{
          "Cannot combine --ps with --history, --run-id, --last, --last-used, or --last-executed."};
    }

    if (history && (active || queued || in_flight)) {
      return std::optional<std::string>{
          "Cannot combine --history with --active, --queued, or --in-flight."};
    }

    if (history && last_use && last_exe) {
      return std::optional<std::string>{
          "Cannot combine --last/--last-used with --last-executed in --history."};
    }

    if (cached && !history) {
      return std::optional<std::string>{"--cached can only be used with --history."};
    }

    if (cached && last_exe) {
      return std::optional<std::string>{"Cannot combine --cached with --last-executed!"};
    }

    limit.reset();
    if (limit_str) {
      if (!history) {
        return std::optional<std::string>{"--limit/-n can only be used with --history."};
      }
      if (verbose >= 2) {
        return std::optional<std::string>{"Cannot combine --limit/-n with -vv."};
      }
      std::string raw(limit_str);
      if (raw.empty() ||
          !std::all_of(raw.begin(), raw.end(), [](unsigned char c) { return std::isdigit(c); })) {
        return std::optional<std::string>{"--limit: invalid limit '" + raw +
                                          "' (expected non-negative integer)"};
      }
      errno = 0;
      char *end = nullptr;
      long val = std::strtol(raw.c_str(), &end, 10);
      if (errno != 0 || !end || *end != '\0' || val < 0 || val > INT_MAX) {
        return std::optional<std::string>{"--limit: invalid limit '" + raw +
                                          "' (expected non-negative integer)"};
      }
      limit = static_cast<int>(val);
    }

    if (profile && !debug) {
      return std::optional<std::string>{"Cannot profile without stack trace support (-d)!"};
    }

    if (shebang && chdir) {
      return std::optional<std::string>{"Cannot specify chdir and shebang simultaneously!"};
    }

    if (shebang && argc < 2) {
      return std::optional<std::string>{
          "Shebang invocation requires a script name as the first non-option argument"};
    }

    struct stat sbuf;

    if (fstat(1, &sbuf) != 0) {
      return std::optional<std::string>{
          "Wake must be run with an open standard output (file descriptor 1)"};
    }

    if (fstat(2, &sbuf) != 0) {
      return std::optional<std::string>{
          "Wake must be run with an open standard error (file descriptor 2)"};
    }

    if (fd3 && fstat(3, &sbuf) != 0) {
      return std::optional<std::string>{
          "Cannot specify --fd:3 unless file descriptor 3 is already open"};
    }

    if (fd4 && fstat(4, &sbuf) != 0) {
      return std::optional<std::string>{
          "Cannot specify --fd:4 unless file descriptor 4 is already open"};
    }

    if (fd5 && fstat(5, &sbuf) != 0) {
      return std::optional<std::string>{
          "Cannot specify --fd:5 unless file descriptor 5 is already open"};
    }

    return {};
  }
};
