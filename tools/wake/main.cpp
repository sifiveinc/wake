/*
 * Copyright 2019 SiFive, Inc.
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

// Open Group Base Specifications Issue 7
#define _XOPEN_SOURCE 700
#define _POSIX_C_SOURCE 200809L

// File tree access types (from database.cpp)
#define VISIBLE 0
// INPUT previously 1; now deprecated
#define OUTPUT 2

#include <fcntl.h>
#include <inttypes.h>
#include <signal.h>
#include <stdlib.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>
#include <wcl/defer.h>
#include <wcl/filepath.h>
#include <wcl/tracing.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <random>
#include <set>
#include <sstream>
#include <unordered_set>

#include "attach.h"
#include "clean.h"
#include "cli_options.h"
#include "describe.h"
#include "dst/bind.h"
#include "dst/expr.h"
#include "dst/todst.h"
#include "markup.h"
#include "optimizer/ssa.h"
#include "parser/cst.h"
#include "parser/parser.h"
#include "parser/syntax.h"
#include "parser/wakefiles.h"
#include "runtime/cas_context.h"
#include "runtime/config.h"
#include "runtime/database.h"
#include "runtime/job.h"
#include "runtime/prim.h"
#include "runtime/profile.h"
#include "runtime/run_lock.h"
#include "runtime/runtime.h"
#include "runtime/sources.h"
#include "runtime/status.h"
#include "runtime/tuple.h"
#include "runtime/value.h"
#include "types/data.h"
#include "types/sums.h"
#include "util/diagnostic.h"
#include "util/execpath.h"
#include "util/file.h"
#include "util/shell.h"
#include "util/term.h"
#include "wakefs/materialize_staging.h"

#ifndef VERSION
#include "version.h"
#endif
#define STRINGIFY(x) #x
#define TOSTRING(x) STRINGIFY(x)
#define VERSION_STR TOSTRING(VERSION)

static CPPFile cppFile(__FILE__);

namespace {

bool has_recovery_manifest_for_run(long run_id, const std::vector<long> &job_ids) {
  const std::filesystem::path staging = ".build/cas/staging";
  std::unordered_set<std::string> jobs;
  // Legacy records are named for their run and job.
  for (long job_id : job_ids) {
    const std::string path =
        (staging / "recovery" /
         ("run-" + std::to_string(run_id) + "-job-" + std::to_string(job_id) + ".json"))
            .string();
    std::error_code error_code;
    if (std::filesystem::exists(path, error_code) && !error_code) return true;
    jobs.insert("job-" + std::to_string(job_id));
  }
  if (jobs.empty()) return false;
  // New job IDs are unique within an intact Wake database, so no manifest read is needed here.
  std::error_code error_code;
  for (std::filesystem::directory_iterator it(staging, error_code), end; !error_code && it != end;
       it.increment(error_code)) {
    const std::string name = it->path().filename().string();
    const size_t execution = name.rfind("-exec-");
    if (execution == std::string::npos || !jobs.count(name.substr(0, execution)) ||
        !wakefs::is_staging_execution_directory(name))
      continue;
    std::error_code status_error;
    if (!std::filesystem::is_directory(it->symlink_status(status_error))) continue;
    if (std::filesystem::is_regular_file(std::filesystem::symlink_status(
            it->path() / wakefs::kRecoveryManifestName, status_error)))
      return true;
  }
  return false;
}

std::string globish_to_like(const std::string &str) {
  std::string glob = str;
  std::replace(glob.begin(), glob.end(), '*', '%');
  std::replace(glob.begin(), glob.end(), '?', '_');
  return glob;
}

DescribePolicy get_describe_policy(const CommandLineOptions &clo) {
  if (clo.timeline) {
    return DescribePolicy::timeline();
  }

  if (clo.simple_timeline) {
    return DescribePolicy::simple_timeline();
  }

  if (clo.simple) {
    return DescribePolicy::simple();
  }

  if (clo.debug) {
    return DescribePolicy::debug();
  }

  if (clo.verbose) {
    return DescribePolicy::verbose();
  }

  if (clo.metadata) {
    return DescribePolicy::metadata();
  }

  if (clo.simple_metadata) {
    return DescribePolicy::simple_metadata();
  }

  if (clo.json) {
    return DescribePolicy::json();
  }

  if (clo.script) {
    return DescribePolicy::script();
  }

  if (clo.taguri) {
    return DescribePolicy::tag_uri(clo.taguri);
  }

  return DescribePolicy::human();
}

std::string make_like_query(const std::string &lhs, const std::string &rhs,
                            const std::string &delim) {
  std::string like = rhs;

  bool negate = (!rhs.empty() && rhs[0] == '!');
  if (negate) {
    like = rhs.substr(1);
  }

  like = globish_to_like(like);

  if (delim != "") {
    like = "%" + delim + like + delim + "%";
  }

  // Negative search
  if (negate) {
    return lhs + " not like '" + like + "'";
  }

  return lhs + " like '" + like + "'";
}

void make_and_group(const std::vector<std::vector<std::string>> &query, const std::string &lhs,
                    const std::string &delim, std::vector<std::vector<std::string>> &out) {
  for (const auto &and_group : query) {
    std::vector<std::string> collect_ors = {};
    for (const auto &or_group : and_group) {
      collect_ors.push_back(make_like_query(lhs, or_group, delim));
    }
    out.push_back(collect_ors);
  }
}

void hide_internal_jobs(std::vector<std::vector<std::string>> &out) {
  // Use a NOT IN subquery instead of LIKE on concatenated tags.
  // This avoids the expensive tag concatenation on the common path.
  out.push_back(
      {"core.job_id NOT IN (SELECT job_id FROM tags\n"
       "                    WHERE uri = 'inspect.visibility' AND content = 'hidden')"});
}

static std::string format_duration(int64_t nanos) {
  if (nanos < 0) nanos = 0;
  using namespace std::chrono;
  auto total = duration_cast<seconds>(nanoseconds(nanos));

  auto h = duration_cast<hours>(total);
  auto m = duration_cast<minutes>(total) % 60;
  auto s = total % 60;

  int64_t days = h.count() / 24;
  int64_t hrs = h.count() % 24;

  if (days > 0) return std::to_string(days) + "d" + std::to_string(hrs) + "h";
  if (hrs > 0) return std::to_string(hrs) + "h" + std::to_string(m.count()) + "m";
  if (m.count() > 0) return std::to_string(m.count()) + "m" + std::to_string(s.count()) + "s";
  return std::to_string(s.count()) + "s";
}

static std::string format_run_state(const RunReflection &run, bool live) {
  if (live) return "[running]";
  if (!run.end_time || *run.end_time < 0) return "[crashed]";
  return "[" + format_duration(*run.end_time - run.start_time.as_int64()) + "]";
}

void query_runs(Database &db) {
  const auto runs = db.get_runs();
  if (runs.empty()) {
    std::cout << "No runs recorded." << std::endl;
    return;
  }

  std::cout << std::left << std::setw(7) << "RUN"
            << " " << std::setw(20) << "START"
            << " " << std::setw(20) << "END"
            << " " << std::setw(10) << "STATUS"
            << " " << std::setw(10) << "DURATION"
            << " "
            << "COMMAND" << std::endl;
  for (const auto &run : runs) {
    bool live = !run.end_time && RunLockProbe::is_live(run.id);
    std::string end_str = live ? "..."
                          : (!run.end_time || *run.end_time < 0)
                              ? "???"
                              : DBTime(*run.end_time).as_string();
    std::string status = live                                   ? "[running]"
                         : (!run.end_time || *run.end_time < 0) ? "[crashed]"
                                                                : "[done]";
    std::string duration = (live || !run.end_time || *run.end_time < 0)
                               ? "-"
                               : format_duration(*run.end_time - run.start_time.as_int64());
    std::cout << std::left << std::setw(7) << run.id << " " << std::setw(20)
              << run.start_time.as_string() << " " << std::setw(20) << end_str << " "
              << std::setw(10) << status << " " << std::setw(10) << duration << " " << run.cmdline
              << std::endl;
  }
}

std::vector<RunReflection> get_live_runs(Database &db) {
  std::vector<RunReflection> live;
  for (auto &run : db.get_runs())
    if (!run.end_time && RunLockProbe::is_live(run.id)) live.push_back(std::move(run));
  return live;
}

// Build a run_id in/not-in predicate for use in core_filters.
std::string run_id_filter(bool in, const std::vector<int> &ids) {
  std::string q = in ? "core.run_id in (" : "core.run_id not in (";
  bool any = false;
  for (auto id : ids) {
    if (any) q += ',';
    q += std::to_string(id);
    any = true;
  }
  if (!any) return in ? "0" : "1";
  q += ')';
  return q;
}

// Build SQL predicates for job attributes, state filters, and visibility.
MatchingQueryFilters build_job_filters(const CommandLineOptions &clo,
                                       const std::vector<int> &live_run_ids,
                                       bool *has_user_filters = nullptr) {
  MatchingQueryFilters filters;

  // Process --job
  make_and_group(clo.job_ids, "cast(core.job_id as TEXT)", "", filters.core_filters);

  // --label
  make_and_group(clo.labels, "core.label", "", filters.core_filters);

  // --input
  make_and_group(clo.input_files, "path", "", filters.input_file_filters);

  // --output
  make_and_group(clo.output_files, "path", "", filters.output_file_filters);

  // --tag (uses the concatenated tags column with LIKE)
  if (!clo.tags.empty()) {
    make_and_group(clo.tags, "tags", "<d>", filters.core_filters);
    filters.needs_tag_concat = true;  // Mark that we need the expensive GROUP BY
  }

  // --failed
  if (clo.failed) {
    filters.core_filters.push_back({"(core.status <> 0 OR core.runner_status IS NOT NULL)"});
  }

  // Filters on unfinished jobs (stat_id is null).
  bool is_in_flight = clo.in_flight || clo.ps;
  if (clo.canceled || clo.active || clo.queued || is_in_flight) {
    // finish_job unconditinoally sets stat_id for jobs.
    // endtime=0 is close but includes jobs that finished.
    filters.core_filters.push_back({"core.stat_id is null"});

    // --canceled: jobs from non-live runs (run crashed before job finished)
    if (clo.canceled) {
      filters.core_filters.push_back({run_id_filter(/*in=*/false, live_run_ids)});
    }

    // --active: forked jobs (starttime!=0) in a live run
    if (clo.active) {
      filters.core_filters.push_back({"core.starttime != 0"});
      filters.core_filters.push_back({run_id_filter(/*in=*/true, live_run_ids)});
    }

    // --queued: not-yet-forked jobs (starttime==0) in a live run
    if (clo.queued) {
      filters.core_filters.push_back({"core.starttime = 0"});
      filters.core_filters.push_back({run_id_filter(/*in=*/true, live_run_ids)});
    }

    // --in-flight (or --ps): all unfinished jobs (running or queued) in a live run
    if (is_in_flight) {
      filters.core_filters.push_back({run_id_filter(/*in=*/true, live_run_ids)});
    }
  }

  if (has_user_filters) {
    *has_user_filters = !filters.core_filters.empty() || !filters.input_file_filters.empty() ||
                        !filters.output_file_filters.empty();
  }

  // Hide introspection jobs by default unless --include-hidden is specified
  if (!clo.include_hidden) {
    hide_internal_jobs(filters.core_filters);
  }

  return filters;
}

MatchingQueryFilters build_query_filters(const CommandLineOptions &clo, Database &db) {
  std::vector<int> live_run_ids;
  if (clo.canceled || clo.active || clo.queued || clo.in_flight || clo.ps) {
    for (const auto &run : get_live_runs(db)) live_run_ids.push_back(run.id);
  }

  auto filters = build_job_filters(clo, live_run_ids);

  // --last-exe
  if (clo.last_exe) {
    filters.core_filters.push_back(
        {"run_id == (select max(run_id) from runs where end_time is not null)"});
  }

  // --last-use
  if (clo.last_use) {
    filters.core_filters.push_back(
        {"core.job_id in (select job_id from run_jobs where run_id = "
         "(select max(run_id) from runs where end_time is not null))"});
  }

  // --run-id
  if (!clo.run_ids.empty()) {
    filters.core_filters.push_back({run_id_filter(/*in=*/true, clo.run_ids)});
  }

  return filters;
}

void query_ps(const CommandLineOptions &clo, Database &db) {
  const auto live_runs = get_live_runs(db);

  if (live_runs.empty()) {
    std::cout << "No runs currently in progress." << std::endl;
    return;
  }

  auto filters = build_query_filters(clo, db);
  const auto jobs = db.matching_open_runs(std::move(filters));

  std::unordered_map<int, std::vector<const OpenRunJobReflection *>> jobs_by_run;
  for (const auto &job : jobs) jobs_by_run[job.run_id].push_back(&job);

  struct timespec now;
  clock_gettime(CLOCK_REALTIME, &now);
  int64_t now_ns = (int64_t)now.tv_sec * 1000000000LL + now.tv_nsec;

  std::cout << std::left;
  bool is_first_run = true;
  for (const auto &run : live_runs) {
    if (!is_first_run) std::cout << '\n';
    is_first_run = false;
    std::cout << "Run " << run.id << ": " << run.cmdline << std::endl;
    auto jobs_it = jobs_by_run.find(run.id);
    if (jobs_it == jobs_by_run.end()) continue;

    std::cout << "  " << std::setw(8) << "JOB" << std::setw(12) << "ELAPSED"
              << "LABEL" << std::endl;
    for (const auto *j : jobs_it->second) {
      if (j->starttime == 0) {
        std::cout << "  " << std::setw(8) << j->job_id << std::setw(12) << "[queued]" << j->label
                  << std::endl;
      } else {
        int64_t elapsed_ns = now_ns - j->starttime;
        std::string elapsed = "[" + format_duration(elapsed_ns) + "]";
        std::cout << "  " << std::setw(8) << j->job_id << std::setw(12) << elapsed << j->label
                  << std::endl;
      }
    }
  }
}

// Resolved set of runs and query mode for expanded `wake --history`.
struct HistoryTargets {
  bool executed_only = true;
  std::vector<RunReflection> runs;
  std::vector<int> run_ids;
  std::vector<int> live_run_ids;
  std::unordered_set<int> live_run_id_set;
  const char *empty_message = nullptr;
};

// Determine which runs `--history` should inspect and snapshot run liveness once so
// filtering and rendering see a consistent view.
HistoryTargets resolve_history_targets(const CommandLineOptions &clo, Database &db) {
  HistoryTargets t;
  // Omit cached hits in `--history` unless `--cached` is explicitly requested.
  t.executed_only = !clo.cached;

  auto all_runs = db.get_runs();
  for (const auto &run : all_runs) {
    if (!run.end_time && RunLockProbe::is_live(run.id)) {
      t.live_run_ids.push_back(run.id);
      t.live_run_id_set.insert(run.id);
    }
  }

  if (!clo.run_ids.empty()) {
    // `--history --run-id`: preserve user order, deduplicating repeated IDs.
    std::unordered_map<int, const RunReflection *> by_id;
    for (const auto &run : all_runs) by_id[run.id] = &run;
    std::unordered_set<int> seen;
    for (int id : clo.run_ids) {
      if (!seen.insert(id).second) continue;
      auto it = by_id.find(id);
      if (it == by_id.end()) {
        std::cerr << "Run " << id << " not found." << std::endl;
        exit(1);
      }
      t.runs.push_back(*it->second);
      t.run_ids.push_back(id);
    }
  } else if (clo.last_exe || clo.last_use) {
    // `--history --last` / `--last-executed`: most recent completed run.
    const RunReflection *last_run = nullptr;
    for (const auto &run : all_runs) {
      if (run.end_time && (!last_run || run.id > last_run->id)) last_run = &run;
    }
    if (!last_run) {
      t.empty_message = "No completed runs found.";
      return t;
    }
    t.runs.push_back(*last_run);
    t.run_ids.push_back(last_run->id);
  } else {
    // `--history -v` or `--history <job filters>`: all recorded runs.
    if (all_runs.empty()) {
      t.empty_message = "No runs recorded.";
      return t;
    }
    t.runs = std::move(all_runs);
  }

  return t;
}

struct HistoryJobDisplay {
  std::string status;
  std::string duration;
};

// Format STATUS and DURATION columns for a historical job in `wake --history`.
HistoryJobDisplay format_history_job(const HistoryJobReflection &j) {
  auto job_duration = [&](int64_t end_ns, const char *fallback) {
    return (end_ns > 0 && j.starttime > 0) ? format_duration(end_ns - j.starttime) : fallback;
  };

  if (j.cached) return {"[cached]", job_duration(j.endtime, "-")};
  if (!j.finished) return {"[canceled]", "-"};

  std::string dur = job_duration(j.endtime, "0s");
  if (j.runner_failed) return {"[runner err]", std::move(dur)};
  if (j.status == 0) return {"[ok]", std::move(dur)};
  if (j.status > 0) return {"[exit " + std::to_string(j.status) + "]", std::move(dur)};
  return {"[sig " + std::to_string(-j.status) + "]", std::move(dur)};
}

constexpr size_t DEFAULT_HISTORY_JOB_LIMIT = 20;

void query_history(const CommandLineOptions &clo, Database &db) {
  bool show_jobs = clo.verbose || clo.limit.has_value() || clo.cached || !clo.run_ids.empty() ||
                   clo.last_exe || clo.last_use || !clo.job_ids.empty() || !clo.labels.empty() ||
                   !clo.input_files.empty() || !clo.output_files.empty() || !clo.tags.empty() ||
                   clo.failed || clo.canceled;
  if (!show_jobs) {
    query_runs(db);
    return;
  }

  size_t job_limit = DEFAULT_HISTORY_JOB_LIMIT;
  if (clo.verbose >= 2) {
    job_limit = 0;
  } else if (clo.limit) {
    job_limit = static_cast<size_t>(*clo.limit);
  }

  auto targets = resolve_history_targets(clo, db);
  if (targets.empty_message) {
    std::cout << targets.empty_message << std::endl;
    return;
  }

  bool has_job_filter = false;
  auto filters = build_job_filters(clo, targets.live_run_ids, &has_job_filter);
  // Exclude in-flight jobs on active runs: `--history` only reports completed (or canceled) jobs.
  if (!targets.live_run_ids.empty()) {
    filters.core_filters.push_back({"(core.stat_id IS NOT NULL OR " +
                                    run_id_filter(/*in=*/false, targets.live_run_ids) + ")"});
  }

  const auto jobs =
      db.matching_history_jobs(std::move(filters), targets.run_ids, targets.executed_only);

  std::unordered_map<int, std::vector<const HistoryJobReflection *>> jobs_by_run;
  for (const auto &job : jobs) jobs_by_run[job.run_id].push_back(&job);

  std::cout << std::left;
  bool is_first_run = true;
  for (const auto &run : targets.runs) {
    auto jobs_it = jobs_by_run.find(run.id);
    // When narrowing by job filters (e.g. --failed, --label), omit runs with no matches.
    if (has_job_filter && jobs_it == jobs_by_run.end()) continue;

    if (!is_first_run) std::cout << '\n';
    is_first_run = false;

    bool live = targets.live_run_id_set.count(run.id) > 0;
    std::cout << "Run " << run.id << " " << format_run_state(run, live) << ": " << run.cmdline
              << std::endl;
    if (jobs_it == jobs_by_run.end()) continue;

    const auto &run_jobs = jobs_it->second;
    size_t total = run_jobs.size();
    size_t start_idx = (job_limit > 0 && total > job_limit) ? (total - job_limit) : 0;

    std::cout << "  " << std::setw(8) << "JOB" << std::setw(14) << "STATUS" << std::setw(11)
              << "DURATION"
              << "LABEL" << std::endl;
    for (size_t i = start_idx; i < total; ++i) {
      const auto *j = run_jobs[i];
      auto disp = format_history_job(*j);
      std::cout << "  " << std::setw(7) << j->job_id << " " << std::setw(13) << disp.status << " "
                << std::setw(10) << disp.duration << " " << j->label << std::endl;
    }

    if (start_idx > 0) {
      size_t omitted_failed = 0;
      for (size_t i = 0; i < start_idx; ++i) {
        const auto *j = run_jobs[i];
        if (!j->cached && j->finished && (j->runner_failed || j->status != 0)) {
          ++omitted_failed;
        }
      }
      std::cout << "  ... " << start_idx << " earlier " << (start_idx == 1 ? "job" : "jobs")
                << " omitted";
      if (omitted_failed > 0) {
        std::cout << ", including " << omitted_failed << " failed";
      }
      std::cout << " (showing last " << job_limit << " of " << total
                << "; use -n N for last N, -vv for all)" << std::endl;
    }
  }

  if (is_first_run) {
    std::cout << "No matching jobs found." << std::endl;
  }
}

void query_jobs(const CommandLineOptions &clo, Database &db) {
  auto filters = build_query_filters(clo, db);
  auto matching_jobs = db.matching(std::move(filters));

  if (matching_jobs.empty()) {
    std::cerr << "No jobs matched query" << std::endl;
    exit(1);
  }

  describe(matching_jobs, get_describe_policy(clo), db);
}

void inspect_database(const CommandLineOptions &clo, Database &db) {
  // tagdag and history are db inspection queries, but are very different from the
  // rest of the queries which operate on the jobs table.
  if (clo.tagdag) {
    output_tagdag(db, clo.tagdag);
  } else if (clo.ps) {
    query_ps(clo, db);
  } else if (clo.history) {
    query_history(clo, db);
  } else {
    query_jobs(clo, db);
  }
}

}  // namespace

void print_help(const char *argv0) {
  // clang-format off
  std::cout << std::endl
    << "Usage: " << argv0 << " [OPTIONS] [target] [target options ...]" << std::endl
    << "Usage in script: #! /usr/bin/env wake [OPTIONS] -:target" << std::endl
    << std::endl
    << "  Flags affecting build execution:" << std::endl
    << "    --jobs=N   -jN     Schedule local jobs for N cores or N% of CPU (default 90%)" << std::endl
    << "    --memory=M -mM     Schedule local jobs for M bytes or M% of RAM (default 90%)" << std::endl
    << "    --check    -c      Rerun all jobs and confirm their output is reproducible"    << std::endl
    << "    --verbose  -v      Report hash progress and result expression types"           << std::endl
    << "    --debug    -d      Report stack frame information for exceptions and closures" << std::endl
    << "    --quiet    -q      Surpress report of launched jobs and final expressions"     << std::endl
    << "    --no-tty           Surpress interactive build progress interface"              << std::endl
    << "    --batch            Batch job output (print when job completes, not streaming)" << std::endl
    << "    --no-wait          Do not wait to obtain database lock; fail immediately"      << std::endl
    << "    --no-workspace     Do not open a database or scan for sources files"           << std::endl
    << "    --fatal-warnings   Do not execute if there are any warnings"                   << std::endl
    << "    --heap-factor X    GC headroom scale factor (default 4.0)"                     << std::endl
    << "    --heap-pivot  X    Pivot point in MB where GC growth curve transitions (default 64)" << std::endl
    << "    --profile-heap     Report memory consumption on every garbage collection"      << std::endl
    << "    --profile     FILE Report runtime breakdown by stack trace to HTML/JSON file"  << std::endl
    << "    --chdir    -C PATH Locate database and default package starting from PATH"     << std::endl
    << "    --in          PKG  Evaluate command-line in package PKG (default is chdir)"    << std::endl
    << "    --exec     -x EXPR Execute expression EXPR instead of a target function"       << std::endl
    << "    --property KEY=VAL Set a system property (repeat for multiple properties)"     << std::endl
    << "    --stdout      EXPR Send specified log levels to stdout (FD 1)"                 << std::endl
    << "    --stderr      EXPR Send specified log levels to stderr (FD 2)"                 << std::endl
    << "    --fd:3        EXPR Send specified log levels to FD 3. Same for --fd:4, --fd:5" << std::endl
    << std::endl
    << "  Database commands:" << std::endl
    << "    --init        DIR  Create or replace a wake.db in the specified directory"     << std::endl
    << "    --list-outputs     List all job outputs"                                       << std::endl
    << "    --clean            Delete all job outputs"                                     << std::endl
    << "    --prune            Remove DB entries for jobs whose files no longer exist"     << std::endl
    << "                         in the workspace"                                         << std::endl
    << "    --rm               Remove files from database (paths as arguments)"            << std::endl
    << "    --input    -i FILE Capture jobs which read FILE. (repeat for multiple files)"  << std::endl
    << "    --output   -o FILE Capture jobs which wrote FILE. (repeat for multiple files)" << std::endl
    << "    --label       GLOB Capture jobs where label matches GLOB"                      << std::endl
    << "    --job         JOB  Capture the job with the specified job id"                  << std::endl
    << "    --run-id      RUN  Capture jobs executed by the specified run id"              << std::endl
    << "    --last     -l      See --last-used"                                            << std::endl
    << "    --last-used        Capture all jobs used by last build. Regardless of cache"   << std::endl
    << "    --last-executed    Capture all jobs executed by the last build. Skips cache"   << std::endl
    << "    --history          Report the cmndline history of all wake commands recorded"  << std::endl
    << "                         (combine with -v/-vv, -n/--limit, --cached, --run-id,"  << std::endl
    << "                         --last, --last-executed, or job filters to inspect historical jobs)" << std::endl
    << "    --limit    -n N    Show at most the last N jobs per run in --history"         << std::endl
    << "                         (default 20; 0 or -vv for all)"                         << std::endl
    << "    --cached           Include cached job hits in --history job output"             << std::endl
    << "    --ps               Show jobs currently running in active wake builds"          << std::endl
    << "    --attach     JOB   Attach a shell to the specified job ID's live FUSE sandbox" << std::endl
    << "    --failed   -f      Capture jobs which failed last build"                       << std::endl
    << "    --tag      KEY=VAL Capture jobs which are tagged, matching KEY and VAL globs"  << std::endl
    << "    --canceled         Capture jobs which were canceled (run ended before job finished)" << std::endl
    << "    --active           Capture jobs currently running in active builds"             << std::endl
    << "    --queued           Capture jobs queued but not yet launched in active builds"  << std::endl
    << "    --in-flight        Capture jobs running or queued in active builds"            << std::endl
    << "    --timeline         Report timeline of captured jobs as HTML"                   << std::endl
    << "    --simple-timeline  Report simplified timeline of captured jobs as HTML"        << std::endl
    << "    --verbose  -v      Report metadata, stdout and stderr of captured jobs"        << std::endl
    << "    --metadata         Report metadata of captured jobs"                           << std::endl
    << "    --simple-metadata  Report metadata of captured jobs without file list"         << std::endl
    << "    --json             Report metadata, stdout and stderr of jobs as json"         << std::endl
    << "    --debug    -d      Report stack frame of captured jobs"                        << std::endl
    << "    --simple           Report only label, cmdline, and tags of captured jobs"      << std::endl
    << "    --script   -s      Format captured jobs as an executable shell script"         << std::endl
    << "    --include-hidden   Include hidden introspection jobs in query results"         << std::endl
    << std::endl
    << "  Help functions:" << std::endl
    << "    --version          Print the version of wake on standard output"               << std::endl
    << "    --html             Print all wake source files as cross-referenced HTML"       << std::endl
    << "    --globals  -g      Print global symbols made available to all wake files"      << std::endl
    << "    --exports  -e      Print symbols exported by the selected package (see --in)"  << std::endl
    << "    --config           Print the configuration parsed from wakeroot and wakerc"    << std::endl
    << "    --help     -h      Print this help message and exit"                           << std::endl
    << std::endl;
    // debug-db, no-optimize, stop-after-* are secret undocumented options
  // clang-format on
}

DiagnosticReporter *reporter;
class TerminalReporter : public DiagnosticReporter {
 public:
  TerminalReporter() : errors(false), warnings(false) {}
  bool errors;
  bool warnings;

 private:
  std::string last;

  void report(Diagnostic diagnostic) {
    if (diagnostic.getSeverity() == S_ERROR) errors = true;
    if (diagnostic.getSeverity() == S_WARNING) warnings = true;

    if (last != diagnostic.getMessage()) {
      last = diagnostic.getMessage();
      std::cerr << diagnostic.getLocation() << ": ";
      if (diagnostic.getSeverity() == S_WARNING) std::cerr << "(warning) ";
      std::cerr << diagnostic.getMessage() << std::endl;
    }
  }
};

std::string get_date() {
  auto now = std::chrono::system_clock::now();
  auto time = std::chrono::system_clock::to_time_t(now);
  std::stringstream ss;

  ss << std::put_time(std::localtime(&time), "%Y-%m-%d");

  return ss.str();
}

// Scan `staging_dir` for per-PID directories left and remove any
// whose owning process is no longer alive.
static void cleanup_stale_staging(const std::string &staging_dir) {
  std::error_code ec;
  auto it = std::filesystem::directory_iterator(staging_dir, ec);
  if (ec) return;

  for (const auto &entry : it) {
    std::string name = entry.path().filename().string();

    if (name.empty() || !std::all_of(name.begin(), name.end(), ::isdigit)) continue;

    pid_t pid = static_cast<pid_t>(std::stol(name));

    if (pid <= 0 || pid == getpid()) continue;

    // Only remove if the process is definitively gone (ESRCH).
    if (kill(pid, 0) == 0 || errno != ESRCH) continue;

    std::filesystem::remove_all(entry.path(), ec);
  }
}

// Remove blobs from CAS that are dead according to DB.
//
// INVARIANT (load-bearing for CAS GC safety):
//   A CAS blob is only written to disk AFTER its `files` row is committed, and
//   any in-flight file not yet recorded in `filetree` is guarded by a `run_files`
//   row for the current run. `finish_run()` clears this run's `run_files` entries
//   only after all `finish_job`s have committed their `filetree` rows, so the
//   set "reachable from files via filetree or run_files" is never empty for a
//   live file in the window where another wake could race.
//
// From this it follows that: a hash present on disk with no *live* (deleted=0) `files`
// is truly dead. Both `delete_stale_files` (DB side) and this routine
// (filesystem side) rely on that. Inverting the write order (blob-before-row)
// or clearing run_files before finish_job completes would break both.
static bool gc_dead_cas_blobs(cas::Cas &cas, Database &db) {
  bool pass = true;
  // Grab list of hashes in CAS.
  // Since CAS can be added to while scanning, this may not be a perfect snapshot.  That's okay.
  auto disk_hashes = cas.enumerate_blobs_strings();
  // Ask DB to check the hashes for liveness, and under RW lock callback.
  // If unlink() is too slow in the future, instead rename to the side and remove outside lock.
  db.gc_if_dead(disk_hashes, [&cas, &pass](auto &&dead_hashes) {
    for (auto &dh : dead_hashes) {
      auto hash = cas::ContentHash::from_hex(dh);
      if (!hash) {
        std::cerr << "Error generating hash for dead hash string!" << std::endl;
        exit(1);
      }
      // Ignore not found: our listing might contain duplicates, and other runs
      // may have removed the blob by now.
      if (auto err = cas.remove_blob(*hash); err && *err != cas::CASError::NotFound) {
        std::cerr << "Failure removing blob for '" << dh << "': " << cas::cas_error_to_string(*err)
                  << std::endl;
        pass = false;
      }
    }
  });
  return pass;
}

int main(int argc, char **argv) {
  // Make sure we always get core dumps but don't fail
  // if that fails for some reason.
  struct rlimit core_lim;
  getrlimit(RLIMIT_CORE, &core_lim);
  core_lim.rlim_cur = core_lim.rlim_max;
  setrlimit(RLIMIT_CORE, &core_lim);

  // Get the start time for wake
  auto wake_start = std::chrono::steady_clock::now();

  TerminalReporter terminalReporter;
  reporter = &terminalReporter;

  std::string original_command_line = shell_escape(argv[0]);
  for (int i = 1; i < argc; ++i) original_command_line += " " + shell_escape(argv[i]);

  CommandLineOptions clo(argc, argv);

  if (clo.help) {
    print_help(clo.argv[0]);
    return 0;
  }

  if (clo.version) {
    std::cout << "wake " << VERSION_STR << std::endl;
    return 0;
  }

  if (clo.lsp) {
    std::string lsp = wcl::make_canonical(find_execpath() + "/../lib/wake/lsp-wake");
    execl(lsp.c_str(), "lsp-wake", nullptr);
    std::cerr << "exec(" << lsp << "): " << strerror(errno) << std::endl;
    return 1;
  }

  std::optional<std::string> validate_msg = clo.validate();
  if (validate_msg) {
    std::cerr << *validate_msg << std::endl;
    return 1;
  }

  clo.tty = term_init(clo.tty);

  double percent = 0.9;

  if (clo.percent_str) {
    char *tail;
    percent = strtod(clo.percent_str, &tail);
    percent /= 100.0;
    if (*tail || percent < 0.01 || percent > 0.99) {
      std::cerr << "Cannot run with " << clo.percent_str << "%  (must be >= 0.01 and <= 0.99)!"
                << std::endl;
      return 1;
    }
  }

  ResourceBudget memory_budget(percent);
  ResourceBudget cpu_budget(percent);

  if (clo.memory_str) {
    if (auto error = ResourceBudget::parse(clo.memory_str, memory_budget)) {
      std::cerr << "Option '-m" << clo.memory_str << "' is illegal; " << error << std::endl;
      return 1;
    }
  }

  if (clo.jobs_str) {
    if (auto error = ResourceBudget::parse(clo.jobs_str, cpu_budget)) {
      std::cerr << "Option '-j" << clo.jobs_str << "' is illegal; " << error << std::endl;
      return 1;
    }
  }

  // Change directory to the location of the invoked script
  // and execute the specified target function
  if (clo.shebang) {
    clo.chdir = clo.argv[1];
    clo.argv[1] = clo.shebang;
  }

  bool is_db_inspect_capture =
      !clo.job_ids.empty() || !clo.run_ids.empty() || !clo.output_files.empty() ||
      !clo.input_files.empty() || !clo.labels.empty() || !clo.tags.empty() || clo.last_use ||
      clo.last_exe || clo.failed || clo.tagdag || clo.canceled || clo.active || clo.queued ||
      clo.in_flight || clo.history || clo.cached || clo.ps || clo.attach;

  // DescribePolicy::human() is the default and doesn't have a flag.
  // DescribePolicy::debug() is overloaded and can't be marked as a db flag
  // DescribePolicy::verbose() is overloaded and can't be marked as a db flag
  bool is_db_inspect_render = clo.taguri || clo.script || clo.metadata || clo.timeline ||
                              clo.simple || clo.simple_timeline || clo.json || clo.simple_metadata;

  bool is_db_inspection = is_db_inspect_capture || is_db_inspect_render;

  // Arguments are forbidden with these options
  bool noargs =
      is_db_inspection || clo.init || clo.html || clo.global || clo.exports || clo.api || clo.exec;
  bool targets = clo.argc == 1 && !noargs;
  bool notype = clo.init || is_db_inspection || clo.parse;
  bool noexecute = notype || clo.html || clo.tcheck || clo.dumpssa || clo.global || clo.exports ||
                   clo.api || targets;

  if (noargs && clo.argc > 1) {
    std::cerr << "Unexpected positional arguments on the command-line!" << std::endl;
    std::cerr << "   ";
    for (int i = 1; i < clo.argc; i++) {
      std::cerr << " '" << clo.argv[i] << "'";
    }
    std::cerr << std::endl;
    return 1;
  }

  // wake_cwd is the path where wake was invoked, relative to the workspace root (may have leading
  // ../) src_dir is the chdir path (-C) used to select the default package, relative to the
  // workspace root (always a subdir)
  std::string wake_cwd, src_dir;  // form: "" | .+/
  if (clo.init) {
    if (!make_workspace(clo.init)) {
      std::cerr << "Unable to initialize a workspace in " << clo.init << std::endl;
      return 1;
    }
    return 0;
  }

  if (clo.workspace && !chdir_workspace(clo.chdir, wake_cwd, src_dir)) {
    std::cerr << "Unable to locate wake.db in any parent directory." << std::endl;
    return 1;
  }

  // Initialize Wake logging subsystem

  // Only log to wake.log for non-inspection operations
  if (!is_db_inspection) {
    // Log all events to wake.log
    auto res = JsonSubscriber::fd_t::open("wake.log");
    if (!res) {
      std::cerr << "Unable to init logging: wake.log failed to open: " << strerror(res.error())
                << std::endl;
      return 1;
    }
    wcl::log::subscribe(std::make_unique<JsonSubscriber>(std::move(*res)));
    wcl::log::info("Initialized logging")();
  }

  // Log urgent events to cerr
  auto cerr_subscriber = std::make_unique<wcl::log::SimpleFormatSubscriber>(std::cerr.rdbuf());
  auto filter_subscriber = std::make_unique<wcl::log::FilterSubscriber>(
      std::move(cerr_subscriber), [](const auto &e) { return e.get(wcl::log::URGENT) != nullptr; });
  wcl::log::subscribe(std::move(filter_subscriber));

  // Now check for any flags that override config options
  WakeConfigOverrides config_override;
  for (const auto &property : clo.properties) {
    size_t separator = property.find('=');
    if (separator == std::string::npos || separator == 0) {
      std::cerr << "--property: invalid property entry '" << property << "' (expected KEY=VALUE)"
                << std::endl;
      return 1;
    }
    config_override.properties.emplace_back(property.substr(0, separator),
                                            property.substr(separator + 1));
  }
  if (clo.label_filter) {
    config_override.label_filter = std::make_optional(std::optional<std::string>{clo.label_filter});
  }
  if (clo.log_header) {
    config_override.log_header = std::optional<std::string>{clo.log_header};
  }
  if (clo.user_config) {
    config_override.user_config = std::optional<std::string>{clo.user_config};
  }
  config_override.log_header_source_width = clo.log_header_source_width;
  config_override.log_header_align = clo.log_header_align;
  config_override.cache_miss_on_failure = clo.cache_miss_on_failure;

  if (clo.heapf) {
    char *tail;
    double v = strtod(clo.heapf, &tail);
    if (*tail || v < 1.1) {
      std::cerr << "Cannot run with " << clo.heapf << " heap-factor (must be >= 1.1)!" << std::endl;
      return 1;
    }
    config_override.heap_factor = v;
  }

  if (clo.heappivot) {
    char *tail;
    double v = strtod(clo.heappivot, &tail);
    if (*tail || v < 1.0) {
      std::cerr << "Cannot run with " << clo.heappivot << " heap-pivot (must be >= 1.0 MB)!"
                << std::endl;
      return 1;
    }
    config_override.heap_pivot_mb = v;
  }

  if (!WakeConfig::init(".wakeroot", config_override)) {
    return 1;
  }

  if (clo.config) {
    std::cout << *WakeConfig::get();
    return 0;
  }

  double heap_factor = WakeConfig::get()->heap_factor;
  double heap_pivot_mb = WakeConfig::get()->heap_pivot_mb;

  // Bulk logging
  std::string bulk_dir = WakeConfig::get()->bulk_logging_dir;
  if (!bulk_dir.empty()) {
    std::string pid = std::to_string(getpid());
    char buf[512];
    if (gethostname(buf, sizeof(buf)) != 0) {
      std::cerr << "Unable to init bulk logging: gethostname(): " << strerror(errno) << std::endl;
      return 1;
    }
    std::string hostname = buf;
    std::string bulk_log_file_path =
        wcl::join_paths(bulk_dir, hostname + "-" + pid + "-" + get_date() + "-wake.log");
    auto bulk_log_file_res = JsonSubscriber::fd_t::open(bulk_log_file_path.c_str());
    if (!bulk_log_file_res) {
      std::cerr << "Unable to init bulk logging: " << bulk_log_file_path
                << " failed to open: " << strerror(bulk_log_file_res.error()) << std::endl;
      return 1;
    }
    wcl::log::subscribe(std::make_unique<JsonSubscriber>(std::move(*bulk_log_file_res)));
  }

  // if specified, check that .wakeroot is compatible with the wake version
  if (WakeConfig::get()->version != "") {
    std::string version_check =
        check_version(clo.workspace, WakeConfig::get()->version.c_str(), VERSION_STR);
    if (!version_check.empty()) {
      std::cerr << ".wakeroot: " << version_check << std::endl;
      return 1;
    }
  }

  Database db(clo.debugdb);
  std::string fail = db.open(clo.wait, !clo.workspace, clo.tty, is_db_inspection);
  if (!fail.empty()) {
    std::cerr << "Failed to open wake.db: " << fail << std::endl;
    return 1;
  }

  // Initialize CAS context (needed for --rm and other operations)
  const std::string cas_dir = ".build/cas";
  CASContext cas_ctx(cas_dir);

  if (!is_db_inspection) {
    std::error_code ec;
    std::filesystem::create_directories(".build/staging", ec);
    if (!ec) {
      int sweep_fd = open(".build/staging/.sweep.lock", O_RDWR | O_CREAT | O_CLOEXEC, 0666);
      if (sweep_fd != -1) {
        // Try to get an exclusive lock, NON-BLOCKING. If another process is already
        // sweeping, we simply skip.
        struct flock fl = {};
        fl.l_type = F_WRLCK;
        fl.l_whence = SEEK_SET;
        fl.l_start = 0;
        fl.l_len = 0;
        if (fcntl(sweep_fd, F_SETLK, &fl) == 0) {
          cleanup_stale_staging(".build/staging");
        }
        close(sweep_fd);
      }
    }
  }

  // If the user asked to list all files we *would* clean.
  // This is the same as asking for all output files.
  if (clo.list_outputs) {
    // Find all the file we would need to delete.
    auto files = db.get_outputs();

    // print them all out
    for (const auto &file : files) {
      std::cout << file << std::endl;
    }

    return 0;
  }

  // If the user asked us to clean the local build, do so.
  if (clo.clean) {
    // First reap any dead runs so we don't block on crashed builds.
    db.reap_dead_runs();

    // Track if file deletion had errors.
    bool delete_error = false;

    // Atomically check for active builds and clear if safe.
    // File deletion happens inside the transaction to hold the write lock,
    // preventing new builds from starting until cleanup completes.
    bool cleaned = db.clear_jobs_if_safe([&](std::vector<std::string> paths) {
      // Sort so child directories come before parent directories
      std::sort(paths.begin(), paths.end(),
                [](const std::string &a, const std::string &b) { return a.size() > b.size(); });

      // Delete all the files
      for (const auto &path : paths) {
        // Don't delete the root directory
        if (path == ".") continue;

        // First we try to unlink the file
        if (unlink(path.c_str()) == -1) {
#if defined(__linux__)
          bool is_dir = (errno == EISDIR);
#else
          bool is_dir = (errno == EPERM || errno == EACCES);
#endif
          // If it was actually a directory we remove it instead
          if (is_dir) {
            if (rmdir(path.c_str()) == -1 && errno != ENOTEMPTY) {
              std::cerr << "error: rmdir(" << path << "): " << strerror(errno) << std::endl;
              delete_error = true;
            }
            continue;
          }

          // If the entry doesn't exist then nothing to delete
          if (errno == ENOENT) continue;

          // If it wasn't a directory then we fail
          std::cerr << "error: unlink(" << path << "): " << strerror(errno) << std::endl;
          delete_error = true;
        }
      }

      // Since the log is append only, we should clean it up from time to time.
      // TODO: this is just "unlink_no_fail". Those functions should be moved to
      // a more generic library
      if (unlink("wake.log") < 0 && errno != ENOENT) {
        wcl::log::error("unlink(wake.log): %s", strerror(errno)).urgent()();
        delete_error = true;
      }

      // Clean up lock directory (only succeeds if empty, which is safe)
      (void)rmdir(".wake/locks");
    });

    if (!cleaned) {
      std::cerr << "error: cannot clean while builds are in progress" << std::endl;
      std::cerr << "hint: use 'wake --history' to see active runs" << std::endl;
      return 1;
    }

    // Full vacuum, we likely just deleted most of the database.
    db.vacuum(/*incremental=*/false);

    // Blocking checkpoint, truncate the log file.
    db.checkpoint(/*blocking=*/true);

    return delete_error ? 1 : 0;
  }

  if (clo.prune) {
    db.reap_dead_runs();
    auto result =
        db.prune_to_workspace([](const std::string &path, const std::string &stored_type) {
          struct stat st;
          if (lstat(path.c_str(), &st) != 0) return false;
          if (stored_type == "directory") return S_ISDIR(st.st_mode);
          if (stored_type == "symlink") return S_ISLNK(st.st_mode);
          return S_ISREG(st.st_mode);
        });
    if (!result) {
      std::cerr << "error: cannot prune while builds are in progress" << std::endl;
      std::cerr << "hint: use 'wake --history' to see active runs" << std::endl;
      return 1;
    }
    std::cout << "Pruned " << *result << " job(s) with missing files." << std::endl;
    CASContext cas_ctx(".build/cas");
    if (cas_ctx.has_store()) {
      if (!gc_dead_cas_blobs(*cas_ctx.get_store(), db))
        std::cerr << "CAS GC encountered errors (prune result unaffected)" << std::endl;
    }
    return 0;
  }

  if (clo.rm) {
    std::string fail =
        db.open(/*wait=*/false, /*memory=*/false, /*tty=*/isatty(0), /*readonly=*/false);
    if (!fail.empty()) {
      std::cerr << "error: " << fail << std::endl;
      return EXIT_FAILURE;
    }

    // Collect all paths to remove.
    std::vector<std::string> paths;
    for (int i = 1; i < clo.argc; i++) {
      paths.push_back(clo.argv[i]);
    }

    return remove_paths(db, cas_ctx, paths, wake_cwd, clo.recursive);
  }

  // seed the keyed hash function
  {
    std::random_device rd;
    std::uniform_int_distribution<uint64_t> dist;
    sip_key[0] = dist(rd);
    sip_key[1] = dist(rd);
    db.entropy(&sip_key[0], 2);
  }

  if (is_db_inspection) {
    if (clo.attach) {
#if defined(__linux__)
      long job_id;
      try {
        job_id = std::stol(clo.attach_job_id);
      } catch (const std::exception &) {
        std::cerr << "wake --attach: invalid job id '" << clo.attach_job_id << "'" << std::endl;
        return 1;
      }
      return attach_job(db, job_id);
#else
      std::cerr << "wake --attach: only supported on Linux." << std::endl;
      return 1;
#endif
    }
    inspect_database(clo, db);
    return 0;
  }

  FILE *user_warn = stdout;
  wcl::opt_defer user_warn_defer;
  if (clo.quiet) {
    user_warn = fopen("/dev/null", "w");
    user_warn_defer = wcl::make_opt_defer([&]() { fclose(user_warn); });
  }

  bool enumok = true;
  std::string libdir = wcl::make_canonical(find_execpath() + "/../share/wake/lib");
  std::vector<std::string> wakefilenames;
  {
    auto start = std::chrono::steady_clock::now();
    wakefilenames = find_all_wakefiles(enumok, clo.workspace, clo.verbose, libdir, ".", user_warn);
    auto stop = std::chrono::steady_clock::now();
    auto duration = std::chrono::duration_cast<std::chrono::duration<double>>(stop - start).count();
    wcl::log::info("Find all wakefiles took %f seconds", duration)();
  }

  if (!enumok) {
    if (clo.verbose) std::cerr << "Workspace wake file enumeration failed" << std::endl;
    // Try to run the build anyway; if wake files are missing, it will fail later
    // The unreadable location might be irrelevant to the build
  }

  if (clo.profileh) {
    HeapAgeTracker::initTracker(true);
  }

  Profile tree;
  Runtime runtime(clo.profile ? &tree : nullptr, clo.profileh, heap_factor, heap_pivot_mb);
  bool sources = false;
  {
    auto start = std::chrono::steady_clock::now();
    sources = find_all_sources(runtime, clo.workspace);
    auto stop = std::chrono::steady_clock::now();
    auto duration = std::chrono::duration_cast<std::chrono::duration<double>>(stop - start).count();
    wcl::log::info("Find all sources took %f seconds", duration)();
  }

  if (!sources) {
    if (clo.verbose) std::cerr << "Source file enumeration failed" << std::endl;
    // Try to run the build anyway; if sources are missing, it will fail later
    // The unreadable location might be irrelevant to the build
  }

  // Select a default package
  int longest_src_dir = -1;
  bool warned_conflict = false;

  // Read all wake build files
  bool ok = true;
  Scope::debug = clo.debug;
  std::unique_ptr<Top> top(new Top);
  std::vector<ExternalFile> wakefiles;
  wakefiles.reserve(wakefilenames.size());

  {
    // While the slow cache alert is helpful, its also flakey.
    // In order to support automated flows better we only emit it when
    // a terminal is being used, which is a good indicator of a human
    // using wake rather than an automated flow.
    bool is_stdout_tty = isatty(1);
    bool alerted_slow_cache = false;

    auto start = std::chrono::steady_clock::now();

    for (size_t i = 0; i < wakefilenames.size(); i++) {
      auto &wakefile = wakefilenames[i];

      auto now = std::chrono::steady_clock::now();
      if (!clo.quiet && is_stdout_tty &&
          std::chrono::duration_cast<std::chrono::milliseconds>(now - wake_start).count() > 1000) {
        std::cout << "Scanning " << i + 1 << "/" << wakefilenames.size() << " wake files.\r"
                  << std::flush;
        wake_start = now;
        alerted_slow_cache = true;
      }

      if (clo.verbose && clo.debug) std::cerr << "Parsing " << wakefile << std::endl;

      wakefiles.emplace_back(terminalReporter, wakefile.c_str());
      FileContent &file = wakefiles.back();
      CST cst(file, terminalReporter);
      auto package = dst_top(cst.root(), *top);

      // Does this file inform our choice of a default package?
      size_t slash = wakefile.find_last_of('/');
      std::string dir(wakefile, 0, slash == std::string::npos ? 0 : (slash + 1));  // "" | .+/
      if (src_dir.compare(0, dir.size(), dir) == 0) {  // dir = prefix or parent of src_dir?
        int dirlen = dir.size();
        if (dirlen > longest_src_dir) {
          longest_src_dir = dirlen;
          top->def_package = package;
          warned_conflict = false;
        } else if (dirlen == longest_src_dir) {
          if (top->def_package != package && !warned_conflict) {
            std::cerr << "Directory " << (dir.empty() ? "." : dir.c_str())
                      << " has wakefiles with both package '" << top->def_package << "' and '"
                      << package << "'. This prevents default package selection;"
                      << " defaulting to no package." << std::endl;
            top->def_package = nullptr;
            warned_conflict = true;
          }
        }
      }
    }

    auto stop = std::chrono::steady_clock::now();
    auto duration = std::chrono::duration_cast<std::chrono::duration<double>>(stop - start).count();
    wcl::log::info("Scanning wake files took %f seconds", duration)();

    if (!clo.quiet && alerted_slow_cache && is_stdout_tty) {
      std::cout << "Scanning " << wakefilenames.size() << "/" << wakefilenames.size()
                << " wake files.\r" << std::endl;
    }
  }

  if (clo.in) {
    auto it = top->packages.find(clo.in);
    if (it == top->packages.end()) {
      std::cerr << "Package '" << clo.in << "' selected by --in does not exist!" << std::endl;
      ok = false;
    } else {
      top->def_package = clo.in;
    }
  }

  // No wake files in the path from workspace to the current directory
  if (!top->def_package) top->def_package = "nothing";
  std::string export_package = top->def_package;

  if (!flatten_exports(*top)) ok = false;

  std::vector<std::pair<std::string, std::string>> defs;
  std::set<std::string> types;

  if (targets) {
    auto it = top->packages.find(top->def_package);
    if (it != top->packages.end()) {
      for (auto &e : it->second->exports.defs) defs.emplace_back(e.first, e.second.qualified);
    }
    if (defs.empty()) {
      ok = false;
      std::cerr << "No targets were found to recommend for use on the command-line." << std::endl
                << std::endl
                << "Potential solutions include:" << std::endl
                << "  cd project-directory; wake # lists targets for current directory" << std::endl
                << "  wake --in project          # lists targets for a specific project"
                << std::endl
                << std::endl
                << "If you are a developer, you should also consider adding:" << std::endl
                << "  export target build string_list = ... # to your wake build scripts"
                << std::endl
                << std::endl;
    }
  }

  if (clo.global) {
    for (auto &g : top->globals.defs) defs.emplace_back(g.first, g.second.qualified);
    for (auto &t : top->globals.topics)
      defs.emplace_back("topic " + t.first, "topic " + t.second.qualified);
    for (auto &t : top->globals.types) types.insert(t.first);
  }

  if (clo.exports || clo.api) {
    auto it = top->packages.find(top->def_package);
    if (it != top->packages.end()) {
      for (auto &e : it->second->exports.defs) defs.emplace_back(e.first, e.second.qualified);
      for (auto &t : it->second->exports.topics)
        defs.emplace_back("topic " + t.first, "topic " + t.second.qualified);
      for (auto &t : it->second->exports.types) types.insert(t.first);
    }
  }

  char *none = nullptr;
  char **cmdline = &none;
  std::string command;

  if (clo.exec) {
    command = clo.exec;
  } else if (clo.argc > 1) {
    command = clo.argv[1];
    cmdline = clo.argv + 2;
  }

  ExprParser cmdExpr(command);
  if (clo.exec) {
    top->body = cmdExpr.expr(terminalReporter);
  } else if (clo.argc > 1) {
    top->body =
        std::unique_ptr<Expr>(new App(FRAGMENT_CPP_LINE, cmdExpr.expr(terminalReporter).release(),
                                      new Prim(FRAGMENT_CPP_LINE, "cmdline")));
  } else {
    top->body = std::unique_ptr<Expr>(new VarRef(FRAGMENT_CPP_LINE, "Nil@wake"));
  }

  TypeVar type = top->body->typeVar;

  if (clo.parse) top->format(std::cout, 0);
  if (notype) return (ok && !terminalReporter.errors) ? 0 : 1;

  /* Setup logging streams */

  if (clo.tty) {
    if (noexecute && !clo.fd1) clo.fd1 = "error";
    if (clo.debug && !clo.fd1) clo.fd1 = "debug,info,echo,interactive,report,warning,error";
    if (clo.verbose && !clo.fd1) clo.fd1 = "info,echo,interactive,report,warning,error";
    if (clo.quiet && !clo.fd1) clo.fd1 = "error";
    if (!clo.fd1) clo.fd1 = "interactive,report,warning,error";
    if (!clo.fd2) clo.fd2 = "error";
  } else {
    if (noexecute && !clo.fd1) clo.fd1 = "error";
    if (clo.debug && !clo.fd1) clo.fd1 = "debug,info,echo,report,warning,error";
    if (clo.verbose && !clo.fd1) clo.fd1 = "info,echo,report,warning,error";
    if (clo.quiet && !clo.fd1) clo.fd1 = "error";
    if (!clo.fd1) clo.fd1 = "report,warning,error";
    if (!clo.fd2) clo.fd2 = "error";
  }

  status_set_bulk_fd(1, clo.fd1);
  status_set_bulk_fd(2, clo.fd2);
  status_set_bulk_fd(3, clo.fd3);
  status_set_bulk_fd(4, clo.fd4);
  status_set_bulk_fd(5, clo.fd5);

  if (clo.check) {
    std::cerr << "error: '--check' feature is not currently supported." << std::endl;
    return 1;
  }

  /* Primitives */
  JobTable jobtable(&db, memory_budget, cpu_budget, clo.debug, clo.verbose, clo.quiet, clo.check,
                    clo.batch);
  StringInfo info(clo.verbose, clo.debug, clo.quiet, VERSION_STR, wcl::make_canonical(wake_cwd),
                  cmdline);

  PrimMap pmap = prim_register_all(&info, &jobtable, &cas_ctx);

  bool isTreeBuilt = true;
  std::unique_ptr<Expr> root = bind_refs(std::move(top), pmap, isTreeBuilt);
  if (!isTreeBuilt) ok = false;

  sums_ok();

  if (clo.tcheck) std::cout << root.get();

  if (!ok || terminalReporter.errors || (clo.fwarning && terminalReporter.warnings)) {
    std::cerr << ">>> Aborting without execution <<<" << std::endl;
    return 1;
  }

  if (clo.html) markup_html(libdir, std::cout, root.get());

  if (clo.api) {
    std::vector<std::string> mixed(types.begin(), types.end());
    std::cout << "package " << clo.api << std::endl;
    format_reexports(std::cout, export_package.c_str(), "type", mixed);
  } else if (!types.empty()) {
    std::cout << "types";
    for (auto &t : types) {
      std::cout << " ";
      if (t.compare(0, 7, "binary ") == 0) {
        std::cout << t.c_str() + 7;
      } else if (t.compare(0, 6, "unary ") == 0) {
        std::cout << t.c_str() + 6;
      } else {
        std::cout << t.c_str();
      }
    }
    std::cout << std::endl;
  }

  if (targets) std::cout << "Available wake targets:" << std::endl;

  if (clo.api) {
    std::vector<std::string> def, topic;
    for (auto &d : defs) {
      if (d.first.compare(0, 6, "topic ") == 0) {
        topic.emplace_back(d.first.substr(6));
      } else {
        def.emplace_back(d.first);
      }
    }
    format_reexports(std::cout, export_package.c_str(), "def", def);
    format_reexports(std::cout, export_package.c_str(), "topic", topic);
  } else {
    for (auto &g : defs) {
      Expr *e = root.get();
      while (e && e->type == &DefBinding::type) {
        DefBinding *d = static_cast<DefBinding *>(e);
        e = d->body.get();
        auto i = d->order.find(g.second);
        if (i != d->order.end()) {
          int idx = i->second.index;
          Expr *v =
              idx < (int)d->val.size() ? d->val[idx].get() : d->fun[idx - d->val.size()].get();
          if (targets) {
            TypeVar clone;
            v->typeVar.clone(clone);
            TypeVar fn1(FN, 2);
            TypeVar fn2(FN, 2);
            TypeVar list;
            Data::typeList.clone(list);
            fn1[0].unify(list);
            list[0].unify(Data::typeString);
            if (!clone.tryUnify(fn1)) continue;    // must accept List String
            if (clone[1].tryUnify(fn2)) continue;  // and not return a function
            std::cout << "  " << g.first << std::endl;
          } else {
            std::cout << g.first << ": ";
            v->typeVar.format(std::cout, v->typeVar);
            std::cout << " = <" << v->fragment.location() << ">" << std::endl;
          }
        }
      }
    }
  }

  // Convert AST to optimized SSA
  std::unique_ptr<Term> ssa = Term::fromExpr(std::move(root), runtime);
  if (clo.optim) ssa = Term::optimize(std::move(ssa), runtime);

  // Upon request, dump out the SSA
  if (clo.dumpssa) {
    TermFormat format;
    ssa->format(std::cout, format);
  }

  // Implement scope
  ssa = Term::scope(std::move(ssa), runtime);

  // Exit without execution for these arguments
  if (noexecute) return 0;

  db.prepare(original_command_line);
  runtime.init(static_cast<RFun *>(ssa.get()));

  // Flush buffered IO before we enter the main loop (which uses unbuffered IO exclusively)
  std::cout << std::flush;
  std::cerr << std::flush;
  fflush(stdout);
  fflush(stderr);

  runtime.abort = false;

  status_init();
  do {
    runtime.run();
  } while (!runtime.abort && jobtable.wait(runtime));
  const bool cancellation_deadline_exceeded = jobtable.drain(runtime);
  runtime.abort_open_steps();
  if (runtime.step_metadata_omissions())
    std::cerr << "Native steps: omitted " << runtime.step_metadata_omissions()
              << " metadata records or associations" << std::endl;
  const long run_id = db.current_run_id();
  if (JobTable::exit_now() &&
      has_recovery_manifest_for_run(run_id, db.unfinished_current_run_jobs())) {
    std::cerr << "Wake run " << run_id << " canceled";
    if (cancellation_deadline_exceeded) std::cerr << "; the cancellation deadline was exceeded";
    std::cerr << "; staged outputs remain to be recovered." << std::endl;
    std::cerr << "Recover the staged outputs with:\n"
              << "  wakebox --materialize-previous " << run_id << std::endl;
  }
  status_finish();

  runtime.heap.report();
  tree.report(clo.profile, command);

  bool pass = true;
  if (runtime.abort) {
    dont_report_future_targets();
    pass = false;
  } else if (JobTable::exit_now()) {
    dont_report_future_targets();
    std::cerr << "Early termination requested" << std::endl;
    pass = false;
  } else {
    HeapObject *v = runtime.output.get();
    if (!v) {
      pass = false;
    } else if (Record *r = dynamic_cast<Record *>(v)) {
      if (r->cons->ast.name == "Fail") pass = false;
    }
    std::ostream &os = pass ? (std::cout) : (std::cerr);
    if (clo.verbose) {
      os << command << ": ";
      type.format(os, type);
      os << " = ";
    }
    if (!clo.quiet || !pass) {
      HeapObject::format(os, v, clo.debug, clo.verbose ? 0 : -1);
      os << std::endl;
    }
  }

  db.finish_run();
  db.clean();

  if (!gc_dead_cas_blobs(*cas_ctx.get_store(), db))
    std::cerr << "CAS GC encountered errors (run result unaffected)" << std::endl;

  return pass ? 0 : 1;
}
