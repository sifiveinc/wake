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

#ifndef DATABASE_H
#define DATABASE_H

#include <sys/types.h>

#include <memory>
#include <optional>
#include <string>
#include <tuple>
#include <unordered_set>
#include <utility>
#include <vector>

#include "cas/cas.h"
#include "json/json5.h"
#include "run_lock.h"
#include "wcl/function_ref.h"

struct FileReflection {
  std::string path;
  std::string type;
  std::string hash;
  long mode;
  long modified;  // mtime in nanoseconds
  bool deleted;   // true if CAS blob has been removed
  FileReflection(std::string &&path_, std::string &&type_, std::string &&hash_, long mode_,
                 long modified_, bool deleted_ = false)
      : path(std::move(path_)),
        type(std::move(type_)),
        hash(std::move(hash_)),
        mode(mode_),
        modified(modified_),
        deleted(deleted_) {}
};

struct Usage {
  bool found;
  int status;  // -signal, +code
  double runtime;
  double cputime;
  uint64_t membytes;
  uint64_t ibytes;
  uint64_t obytes;

  Usage() : found(false) {}
};

struct JobTag {
  long job;
  std::string uri;
  std::string content;
  JobTag(JobTag &&o) = default;
  JobTag(long job_, std::string &&uri_, std::string &&content_)
      : job(job_), uri(std::move(uri_)), content(std::move(content_)) {}
};

struct DBTime {
  int64_t t;
  DBTime() : t(0) {}
  explicit DBTime(int64_t _t) : t(_t) {}
  int64_t as_int64() const { return t; }
  std::string as_string() const;
};

struct RunReflection {
  int id;
  DBTime start_time;
  std::optional<int64_t> end_time;  // nullopt=running, >0=completed, -1=reaped
  std::string cmdline;
  RunReflection() = default;
};

struct OpenRunJobReflection {
  int run_id;
  long job_id;
  std::string label;
  int64_t starttime;  // 0 = queued (not yet forked), non-zero = wall-clock ns at fork
};

struct HistoryJobReflection {
  int run_id;  // run this entry is grouped under
  long job_id;
  std::string label;
  int64_t starttime;   // 0 = never started, non-zero = wall-clock ns at fork
  int64_t endtime;     // 0 = unfinished (canceled), non-zero = wall-clock ns at stop
  bool cached;         // true if reused from cache (j.run_id != run_jobs.run_id)
  bool finished;       // true if stat_id IS NOT NULL
  int status;          // exit code (>0), -signal (<0), or 0 (valid when finished == true)
  bool runner_failed;  // true if runner_status IS NOT NULL
};

// Host pid, run, and working directory of a currently-running job.
struct LiveJobInfo {
  pid_t pid;
  long run_id;
  std::string directory;
};

struct JobReflection {
  long job;
  bool stale;
  std::string label;
  std::string directory;
  std::vector<std::string> commandline;
  std::vector<std::string> environment;
  std::string stack;
  std::string stdin_file;
  DBTime starttime;
  DBTime endtime;
  DBTime wake_start;
  std::string wake_cmdline;
  // List of interleaved writes to (1) stdout, (2) stderr, (3) runner output, and (4) runner errors
  std::vector<std::pair<std::string, int>> std_writes;
  Usage usage;
  std::vector<FileReflection> visible;
  std::vector<FileReflection> outputs;
  std::vector<JobTag> tags;
  std::pair<bool, std::string> runner_status;  // bool=true if error present, false if NULL

  JAST to_json() const;
  JAST to_structured_json() const;
  JAST to_simple_json() const;
};

struct JobEdge {
  long user;
  long used;
  JobEdge(long user_, long used_) : user(user_), used(used_) {}
};

struct FileDependency {
  long writer;  // The job that writes a file
  long reader;  // The job that reads said file

  JAST to_json() const;
};

// Encapsulates filter conditions for job matching queries.
// Tracks both the filter vectors and metadata about what database features they require.
struct MatchingQueryFilters {
  // Filter vectors: outer vec = AND groups, inner vec = OR conditions within each group
  std::vector<std::vector<std::string>> core_filters;
  std::vector<std::vector<std::string>> input_file_filters;
  std::vector<std::vector<std::string>> output_file_filters;

  // Metadata: what features do the filters require?
  bool needs_tag_concat = false;  // True if filters use the concatenated 'tags' column (e.g., LIKE)
};

struct Database {
  struct detail;
  std::unique_ptr<detail> imp;

  Database(bool debugdb, int _checkpoint_interval = 50);
  ~Database();

  std::string open(bool wait, bool memory, bool tty, bool readonly = false);
  void close();

  void entropy(uint64_t *key, int words);

  void prepare(const std::string &cmdline);  // prepare for job execution
  long current_run_id() const;               // Returns the current WakeDB run ID
  void finish_run();                         // mark run as complete (sets end_time)
  void clean();                              // finished execution; sweep stale jobs

  // Reap dead runs: probe lock files and mark crashed runs as reaped.
  // Automatically excludes our own run_id if prepare() was called.
  void reap_dead_runs();

  // Reclaim space on disk from deleted records.
  // If not incremental, will lock DB exclusively for duration.
  // Recommend a blocking checkpoint after full.
  void vacuum(bool incremental = true);

  // Force SQLite WAL checkpoint to sync changes to main database file
  // Needed to prevent WAL from growing unbounded during long builds
  // and ensure data is persisted to the main database file
  //
  // blocking=true: TRUNCATE mode, waits for all readers to finish and truncates log file
  // blocking=false: PASSIVE mode, non-blocking sync attempt
  void checkpoint(bool blocking = false);

  Usage reuse_job(const std::string &directory, const std::string &environment,
                  const std::string &commandline,
                  const std::string &stdin_file,  // "" -> /dev/null
                  uint64_t signature, bool is_atty, const std::string &visible, bool check,
                  long &job, std::string &label, std::vector<FileReflection> &out,
                  double *pathtime);
  Usage predict_job(uint64_t hashcode, double *pathtime);
  void insert_job(  // also wipes out any old runs
      const std::string &directory, const std::string &environment, const std::string &commandline,
      const std::string &stdin_file,  // "" -> /dev/null
      // ^^^ only these matter to identify the job
      uint64_t signature,  // this must match to qualify for reuse
      const std::string &label, const std::string &stack, bool is_atty, const std::string &visible,
      long *job);  // key used for accesses below

  void start_job(long job, int64_t starttime);  // record wall-clock start time eagerly
  // Like above, but also records the host pid of the just-forked runner process
  // in live_jobs, for `wake --attach`. Use for real (forked) jobs only.
  void start_job(long job, int64_t starttime, pid_t pid);
  // Returns the recorded pid, run, and working directory for a still-running job, if any.
  std::optional<LiveJobInfo> get_live_job(long job_id) const;
  // True when the run is unfinished and its owning wake process still holds its lock.
  bool is_live_run(long run_id) const;
  void finish_job(long job,
                  const std::string &outputs,      // null separated
                  const std::string &all_outputs,  // null seperated
                  int64_t starttime, int64_t endtime, uint64_t hashcode, bool keep, Usage reality);
  std::vector<FileReflection> get_tree(int kind, long job);

  void tag_job(long job, const std::string &uri, const std::string &content);

  void save_output(  // call only if needs_build -> true
      long job, int descriptor, const char *buffer, int size, double runtime);
  std::string get_output(long job, int descriptor) const;
  void replay_output(long job, const char *stdout, const char *stderr, const char *runner_out,
                     const char *runner_err);

  // Returns all files created by wake jobs
  std::vector<std::string> get_outputs() const;

  // A single transaction that does the following
  // 1) finds all files created by wake jobs
  // 2) clears all jobs
  // 3) removes all of those files
  // 4) finishes the transaction and returns the paths
  //    of the removed files
  std::vector<std::string> clear_jobs();

  // Returns started jobs in the current run that have not completed finalization.
  std::vector<long> unfinished_current_run_jobs() const;

  // Like clear_jobs(), but first checks for active builds atomically.
  // Returns false if there are incomplete runs (active builds).
  // The check, DB clear, and file deletion (via callback) all happen
  // within the same transaction to prevent races with new builds.
  bool clear_jobs_if_safe(wcl::function_ref<void(std::vector<std::string>)> delete_files);

  // Remove DB records for jobs that reference any file failing exists().
  // exists() receives the workspace path and stored type ("file"/"symlink"/"directory").
  // Returns the number of jobs pruned, or empty if refused due to active builds.
  std::optional<size_t> prune_to_workspace(
      wcl::function_ref<bool(const std::string &path, const std::string &type)> exists);

  struct RemovalManifest {
    std::vector<std::string> files;          // Files which need to be unlinked from the workspace
    std::vector<std::string> directories;    // Directories to rmdir (ordered shallowest-first)
    std::vector<std::string> deleted_blobs;  // Hashes of CAS blobs *already* removed
    std::vector<std::string> skipped_paths;  // Paths which should *not* be deleted
  };

  // Remove files from workspace and CAS within a single exclusive transaction.
  // For each path, finds all jobs that output it, removes the CAS blobs, and marks them as deleted.
  // Does *not* remove blobs which are still referenced by other files.
  // Paths in exclude_paths will not be removed (use empty set for no exclusions).
  // If recursive is true, directories will recursively include all their children.
  RemovalManifest remove_blobs(cas::Cas *cas, const std::unordered_set<std::string> &paths,
                               const std::unordered_set<std::string> &exclude_paths,
                               bool recursive);

  void add_hash(const std::string &file, const std::string &type, const std::string &hash,
                long mode);

  // Returns all jobs matching the provided filters.
  std::vector<JobReflection> matching(MatchingQueryFilters filters);

  std::vector<JobEdge> get_edges();
  std::vector<JobTag> get_tags();

  std::vector<RunReflection> get_runs() const;

  // Returns all unfinished jobs matching the provided filters.
  // Ordered by run_id, starttime, job_id — queued (starttime==0) sort before running.
  // Additional filtering needed to determine if runs are "actually" live.
  std::vector<OpenRunJobReflection> matching_open_runs(MatchingQueryFilters filters);

  // Returns historical jobs matching the provided filters for `--history`, grouped by run.
  // If `run_ids` is non-empty, restricts results to those runs; otherwise includes all runs.
  // If `executed_only` is true (default), only includes jobs executed by each run (j.run_id);
  // if false (when `--cached` is passed), includes all jobs referenced by each run in run_jobs
  // (including cached/reused jobs).
  // Ordered by run_id, cached (executed first), starttime, job_id.
  std::vector<HistoryJobReflection> matching_history_jobs(MatchingQueryFilters filters,
                                                          const std::vector<int> &run_ids,
                                                          bool executed_only);

  std::vector<FileDependency> get_file_dependencies() const;

  std::vector<std::pair<std::string, int>> get_interleaved_output(long job_id) const;

  void set_runner_status(long job_id);  // Sets to NULL (successful runner case)
  void set_runner_status(long job_id, const std::string &status_message);

  // bool=true if error present, false if NULL
  std::pair<bool, std::string> get_runner_status(long job_id);

  void gc_if_dead(const std::vector<std::string> &hashes,
                  wcl::function_ref<void(std::vector<std::string>)> callback);

 private:
  void begin_ro_txn() const;
  void begin_rw_txn() const;
  void end_txn() const;

  int checkpoint_interval;
};

#endif
