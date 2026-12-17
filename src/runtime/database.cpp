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

#include "database.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <sqlite3.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstring>
#include <iostream>
#include <set>
#include <sstream>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "cas_context.h"
#include "prim.h"
#include "run_lock.h"
#include "schema.h"
#include "status.h"
#include "types/data.h"
#include "types/datatype.h"
#include "types/sums.h"
#include "types/type.h"
#include "util/mkdir_parents.h"
#include "value.h"
#include "wcl/iterator.h"

#define VISIBLE 0
// INPUT previously 1; now deprecated
#define OUTPUT 2
#define INDEXES 3

enum class DbAccess {
  ReadWrite,
  ReadOnly,
  // Fallback read mode to enable point-in-time inspection of workspaces owned by other users.
  ReadOnlyImmutable,
};

struct Database::detail {
  bool debugdb;
  DbAccess access;
  sqlite3 *db;
  sqlite3_stmt *get_entropy;
  sqlite3_stmt *set_entropy;
  sqlite3_stmt *add_run;
  sqlite3_stmt *begin_ro_txn;
  sqlite3_stmt *begin_rw_txn;
  sqlite3_stmt *commit_txn;
  sqlite3_stmt *predict_job;
  sqlite3_stmt *stats_job;
  sqlite3_stmt *insert_job;
  sqlite3_stmt *insert_tree;
  sqlite3_stmt *insert_log;
  sqlite3_stmt *insert_file;
  sqlite3_stmt *reset_deleted;
  sqlite3_stmt *claim_file;
  sqlite3_stmt *mark_stale_path_files;
  sqlite3_stmt *get_log;
  sqlite3_stmt *replay_log;
  sqlite3_stmt *get_tree;
  sqlite3_stmt *get_tree_id;
  sqlite3_stmt *add_stats;
  sqlite3_stmt *link_stats;
  sqlite3_stmt *detect_overlap;
  sqlite3_stmt *delete_overlap;
  sqlite3_stmt *find_prior;
  sqlite3_stmt *delete_prior;
  sqlite3_stmt *delete_jobs;
  sqlite3_stmt *delete_stale_files;
  sqlite3_stmt *delete_dups;
  sqlite3_stmt *delete_stats;
  sqlite3_stmt *revtop_order;
  sqlite3_stmt *setcrit_path;
  sqlite3_stmt *tag_job;
  sqlite3_stmt *get_tags;
  sqlite3_stmt *get_all_tags;
  sqlite3_stmt *get_all_runs;
  sqlite3_stmt *get_edges;
  sqlite3_stmt *get_file_dependency;
  sqlite3_stmt *get_output_files;
  sqlite3_stmt *remove_output_files;
  sqlite3_stmt *get_all_file_paths;
  sqlite3_stmt *delete_jobs_by_dead_file;
  sqlite3_stmt *remove_all_jobs;
  sqlite3_stmt *get_unhashed_file_paths;
  sqlite3_stmt *insert_unhashed_file;
  sqlite3_stmt *get_interleaved_output;
  sqlite3_stmt *set_runner_status;
  sqlite3_stmt *get_runner_status;
  sqlite3_stmt *insert_run_job;
  sqlite3_stmt *check_job_exists;
  sqlite3_stmt *get_gc_watermark;
  sqlite3_stmt *set_run_end_time;
  sqlite3_stmt *get_incomplete_runs;
  sqlite3_stmt *clear_run_files;
  sqlite3_stmt *set_starttime;
  sqlite3_stmt *get_dead_hashes;
  sqlite3_stmt *insert_live_job;
  sqlite3_stmt *clear_live_job;
  sqlite3_stmt *clear_live_jobs_by_run;
  sqlite3_stmt *get_live_job;

  long run_id;
  long gc_watermark;
  std::unordered_set<long> unfinished_current_run_jobs;
  std::optional<RunLock> run_lock;
  detail(bool debugdb_)
      : debugdb(debugdb_),
        access(DbAccess::ReadWrite),
        db(0),
        get_entropy(0),
        set_entropy(0),
        add_run(0),
        begin_ro_txn(0),
        begin_rw_txn(0),
        commit_txn(0),
        predict_job(0),
        stats_job(0),
        insert_job(0),
        insert_tree(0),
        insert_log(0),
        insert_file(0),
        reset_deleted(0),
        claim_file(0),
        mark_stale_path_files(0),
        get_log(0),
        replay_log(0),
        get_tree(0),
        get_tree_id(0),
        add_stats(0),
        link_stats(0),
        detect_overlap(0),
        delete_overlap(0),
        find_prior(0),
        delete_prior(0),
        delete_jobs(0),
        delete_stale_files(0),
        delete_dups(0),
        delete_stats(0),
        revtop_order(0),
        setcrit_path(0),
        tag_job(0),
        get_tags(0),
        get_all_tags(0),
        get_all_runs(0),
        get_edges(0),
        get_file_dependency(0),
        get_output_files(0),
        remove_output_files(0),
        get_all_file_paths(0),
        delete_jobs_by_dead_file(0),
        remove_all_jobs(0),
        get_unhashed_file_paths(0),
        insert_unhashed_file(0),
        get_interleaved_output(0),
        set_runner_status(0),
        get_runner_status(0),
        insert_run_job(0),
        check_job_exists(0),
        get_gc_watermark(0),
        set_run_end_time(0),
        get_incomplete_runs(0),
        clear_run_files(0),
        set_starttime(0),
        get_dead_hashes(0),
        insert_live_job(0),
        clear_live_job(0),
        clear_live_jobs_by_run(0),
        get_live_job(0),
        run_id(0),
        gc_watermark(0) {}

  bool is_readonly() const { return access != DbAccess::ReadWrite; }
  bool stale_read_suspected() const;
  std::string errmsg() const;
  void finish_stmt(const char *why, sqlite3_stmt *stmt) const;
  void single_step(const char *why, sqlite3_stmt *stmt) const;
};

bool Database::detail::stale_read_suspected() const {
  if (access != DbAccess::ReadOnlyImmutable) return false;
  int ext = sqlite3_extended_errcode(db);
  int primary = ext & 0xff;
  return primary == SQLITE_CORRUPT || primary == SQLITE_NOTADB || ext == SQLITE_IOERR_SHORT_READ;
}

std::string Database::detail::errmsg() const {
  std::string raw = sqlite3_errmsg(db);
  if (!stale_read_suspected()) return raw;
  return raw +
         "; wake.db was read without locking because its directory is not writable, and it may "
         "have been changed by another Wake while being read. Please re-run the command; if the "
         "error persists, wake.db may be corrupted.";
}

class WaitingIndicator {
 private:
  bool waiting = false;
  bool tty;

 public:
  WaitingIndicator(bool tty_) : tty(tty_) {}

  void show_waiting(const std::string &message) {
    if (!tty) return;

    if (!waiting) {
      waiting = true;
      std::cerr << message << " .";
    } else {
      std::cerr << ".";
    }
  }

  void finish() {
    if (waiting && tty) {
      std::cerr << std::endl;
      waiting = false;
    }
  }

  ~WaitingIndicator() { finish(); }
};

static int64_t gettime_ns() {
  using namespace std::chrono;
  auto now = system_clock::now();
  return duration_cast<nanoseconds>(now.time_since_epoch()).count();
}

static void close_db(Database *db) {
  if (!db || !db->imp || !db->imp->db) {
    return;
  }

  int ret = sqlite3_close(db->imp->db);
  if (ret != SQLITE_OK) {
    std::cerr << "Could not close wake.db: " << sqlite3_errmsg(db->imp->db) << std::endl;
    return;
  }

  db->imp->db = 0;
}

Database::Database(bool debugdb, int _checkpoint_interval)
    : imp(new detail(debugdb)), checkpoint_interval(_checkpoint_interval) {}
Database::~Database() { close(); }

std::string Database::open(bool wait, bool memory, bool tty, bool readonly) {
  if (imp->db) return "";

  imp->access = readonly ? DbAccess::ReadOnly : DbAccess::ReadWrite;
  int flags = readonly ? SQLITE_OPEN_READONLY : SQLITE_OPEN_READWRITE;

  WaitingIndicator indicator(tty);
  int ret;

  while (true) {
    int open_flags = flags;
    const char *target;
    if (memory) {
      target = ":memory:";
    } else if (imp->access == DbAccess::ReadOnlyImmutable) {
      target = "file:wake.db?immutable=1";
      open_flags |= SQLITE_OPEN_URI;
    } else {
      target = "wake.db";
    }
    ret = sqlite3_open_v2(target, &imp->db, open_flags, 0);
    if (ret != SQLITE_OK) {
      if (!imp->db) return "sqlite3_open: out of memory";
      std::string out = imp->errmsg();
      close_db(this);
      return out;
    }

#if SQLITE_VERSION_NUMBER >= 3007011
    if (sqlite3_db_readonly(imp->db, 0) && !readonly) {
      return "read-only";
    }
#endif

    auto apply_pragmas = [this](const char *pragmas, const char *label,
                                unsigned retries = 0) -> std::optional<std::string> {
      char *pragma_fail = nullptr;
      do {
        int ret = sqlite3_exec(imp->db, pragmas, 0, 0, &pragma_fail);
        if (ret == SQLITE_OK) return std::nullopt;
        if (ret != SQLITE_BUSY && ret != SQLITE_LOCKED) break;
        sqlite3_free(pragma_fail);
        usleep(100000);  // 100ms between retries
      } while (retries-- > 0);

      std::string out = pragma_fail ? pragma_fail : "unknown error";
      sqlite3_free(pragma_fail);
      return std::string("Could not ") + label + ": " + out;
    };
    if (auto res = apply_pragmas(getCommonPragmaSQL(), "set common pragmas")) {
      close_db(this);
      return *res;
    }
    if (!readonly) {
      if (auto res = apply_pragmas(getWriterPragmaSQL(), "set writer pragmas", 5)) {
        close_db(this);
        return *res;
      }
    }

    if (readonly && !memory) {
      // The most consistent way of validating that we can read a database without running into
      // read-only permission errors from the WAL/SHM is to actually just read something from it.
      // If we can't, then we can use the `immutable=1` flag to sidestep those files... at the risk
      // of stale or even corrupted results if the database is held open while another instance
      // writes to it; that workaround obviously needs to be a last resort.
      // Using `sqlite_master` instead of `sqlite_schema` for (ancient) legacy support.
      int prc = sqlite3_exec(imp->db, "select 1 from sqlite_master limit 1;", 0, 0, nullptr);
      if (imp->access == DbAccess::ReadOnly && (prc & 0xff) == SQLITE_READONLY) {
        close_db(this);
        imp->access = DbAccess::ReadOnlyImmutable;
        continue;
      }
      if (prc != SQLITE_OK) {
        std::string out = "Could not read wake.db: " + imp->errmsg();
        close_db(this);
        return out;
      }
    }

    // use PRAGMA user_version to store the schema version in the DB header for quick access.
    int header_ver = 0;
    {
      sqlite3_stmt *st = nullptr;
      if (sqlite3_prepare_v2(imp->db, "PRAGMA user_version;", -1, &st, nullptr) == SQLITE_OK &&
          sqlite3_step(st) == SQLITE_ROW)
        header_ver = sqlite3_column_int(st, 0);
      sqlite3_finalize(st);
    }

    // since older wake.db files may not have the header set, we need to check the legacy table,
    // to differentiate between a brand-new DB and an old one.
    // TODO: remove this check once most wake.db instances have the newer version.
    int legacy_ver = 0;
    if (header_ver == 0) {
      sqlite3_stmt *st = nullptr;
      const char *q = "SELECT max(version) FROM schema;";
      int rc = sqlite3_prepare_v2(imp->db, q, -1, &st, nullptr);

      if (rc == SQLITE_OK) {
        rc = sqlite3_step(st);
        if (rc == SQLITE_ROW) legacy_ver = sqlite3_column_int(st, 0);
      }

      sqlite3_finalize(st);

      if (rc == SQLITE_BUSY) {
        close_db(this);
        if (!wait) return "Database wake.db is busy.";
        indicator.show_waiting("Database wake.db is busy; waiting");
        sleep(1);
        continue;
      }
    }

    int db_ver = header_ver ? header_ver : legacy_ver;

    auto schema_version = atoi(SCHEMA_VERSION);
    if (db_ver && db_ver != schema_version) {
      close_db(this);
      return db_ver > schema_version
                 ? "wake.db was created by a newer version of Wake; please upgrade Wake."
                 : "wake.db was created by an older version of Wake; please remove it or run "
                   "'wake-migrate wake.db' to upgrade it.";
    }

    if (readonly) {
      // Note: Database may be entirely empty (db_ver == 0).
      // We could observe database before schema created, either between another wake creating it
      // and schema, OR due to how `wake --init .` works (truncates to zero bytes). Continue to
      // consider this a "success" for now.
      indicator.finish();
      break;
    }

    char *fail = nullptr;
    ret = sqlite3_exec(imp->db, getWakeSchemaSQLTxn(), 0, 0, &fail);
    if (ret == SQLITE_OK) {
      indicator.finish();
      break;
    }

    // We must close the DB so that we don't hold it shared, preventing an eventual exclusive
    // winner.
    close_db(this);

    std::string out = fail;
    sqlite3_free(fail);

    if (!wait || ret != SQLITE_BUSY) {
      indicator.finish();
      return "Could not apply schema version " + std::string(SCHEMA_VERSION) +
             " to the wake.db. Please remove the wake.db and try again: " + out;
    } else {
      indicator.show_waiting("Database wake.db is busy; waiting");
      sleep(1);
    }
  }

  // prepare statements
  const char *sql_get_entropy = "select seed from entropy order by row_id";
  const char *sql_set_entropy = "insert into entropy(seed) values(?)";
  const char *sql_add_run = "insert into runs(time, cmdline) values(?, ?)";
  const char *sql_begin_ro_txn = "begin transaction";
  const char *sql_begin_rw_txn = "begin immediate transaction";
  const char *sql_commit_txn = "commit transaction";
  const char *sql_predict_job =
      "select status, runtime, cputime, membytes, ibytes, obytes, pathtime"
      " from stats where hashcode=? order by stat_id desc limit 1";
  const char *sql_stats_job =
      "select status, runtime, cputime, membytes, ibytes, obytes, pathtime"
      " from stats where stat_id=?";
  const char *sql_insert_job =
      "insert into jobs(run_id, label, directory, commandline, environment, stdin, "
      "signature, stack, is_atty)"
      " values(?, ?, ?, ?, ?, ?, ?, ?, ?)";
  const char *sql_insert_tree =
      "insert into filetree(access, job_id, file_id, modified)"
      " values(?, ?, (select file_id from files where path=? and hash=? and type=? and mode=?), ?)";
  const char *sql_insert_log =
      "insert into log(job_id, descriptor, seconds, output)"
      " values(?, ?, ?, ?)";
  // The `where deleted=1` on the upsert's on-conflict branch (and on sql_reset_deleted below) is
  // load-bearing, not just a no-op guard: it makes sqlite3_changes() report 0 whenever the row was
  // already live at this exact (path, hash, type, mode), which callers use to skip the far more
  // expensive mark_stale_path_files scan in that idempotent case -- see add_hash/reuse_job.
  const char *sql_insert_file =
      "insert into files(hash, type, mode, path, deleted) values (?, ?, ?, ?, 0)"
      " on conflict(hash, type, mode, path) do update set deleted=0 where deleted=1";
  const char *sql_reset_deleted =
      "update files set deleted=0 where path=? and hash=? and type=? and mode=? and deleted=1";
  const char *sql_claim_file =
      "insert or ignore into run_files(run_id, file_id)"
      " values(?, (select file_id from files where path=? and hash=? and type=? and mode=?))";
  // When a path is (re)materialized, any other files row for that same path is stale -- the
  // filesystem can only ever save one file to that path, so a different (hash, type, mode) at that
  // path now describes content that is no longer on disk.  Mark it deleted rather than removing
  // the row, so cheap DB-only bookkeeping (e.g. CAS blob liveness) stays correct.
  const char *sql_mark_stale_path_files =
      "update files set deleted=1 where path=? and not (hash=? and type=? and mode=?)";
  const char *sql_get_log =
      "select output from log where job_id=? and descriptor=? order by log_id";
  const char *sql_replay_log = "select descriptor, output from log where job_id=? order by log_id";
  const char *sql_get_tree =
      "select f.path, f.hash, f.type, f.mode, t.modified, f.deleted,"
      " exists(select 1 from files f2 where f2.hash=f.hash and f2.deleted=false) as blob_available"
      " from filetree t, files f"
      " where t.job_id=? and t.access=? and f.file_id=t.file_id order by t.tree_id";
  const char *sql_get_tree_id =
      "select f.path, f.file_id, t.modified from filetree t, files f"
      " where t.job_id=? and t.access=? and f.file_id=t.file_id order by t.tree_id";
  const char *sql_add_stats =
      "insert into stats(hashcode, status, runtime, cputime, membytes, ibytes, obytes)"
      " values(?, ?, ?, ?, ?, ?, ?)";
  const char *sql_link_stats = "update jobs set stat_id=?, endtime=?, keep=? where job_id=?";
  const char *sql_detect_overlap =
      "select f1.path, f1.hash, f1.mode, f1.type, f2.hash, f2.mode, f2.type, t2.job_id from "
      "filetree t1, filetree t2, files f1, files f2, run_jobs rj"
      " where t1.job_id=?1 and t1.access=2"
      " and f1.file_id=t1.file_id"
      " and f2.path=f1.path"         // Same path
      " and t2.file_id<>t1.file_id"  // And different file record (hash or other detail)
      " and t2.file_id=f2.file_id and t2.access=2 and t2.job_id<>?1"
      " and rj.run_id=?2 and rj.job_id=t2.job_id";
  const char *sql_delete_overlap =
      "delete from jobs where job_id in ("
      "  select t2.job_id from filetree t1, filetree t2, files f1, files f2"
      "  where t1.job_id=?2 and t1.access=2"
      "  and f1.file_id=t1.file_id"
      "  and f2.path=f1.path"  // Same path, possibly different hash/file_id
      "  and t2.file_id=f2.file_id and t2.access=2"
      "  and t2.job_id<>?2"
      "  and (select coalesce(max(run_id), 0) from run_jobs where job_id=t2.job_id) <= ?1"
      ")";
  const char *sql_find_prior =
      "select job_id, stat_id, label from jobs where "
      "directory=? and commandline=? and environment=? and stdin=? and signature=? and is_atty=? "
      "and keep=1 and stat_id is not null";
  const char *sql_delete_prior =
      "delete from jobs where job_id in ("
      "  select j2.job_id from jobs j1, jobs j2"
      "  where j1.job_id=?2 and j1.directory=j2.directory and j1.commandline=j2.commandline"
      "  and j1.environment=j2.environment and j1.stdin=j2.stdin and j1.is_atty=j2.is_atty"
      "  and j2.job_id<>?2"
      "  and (select coalesce(max(run_id), 0) from run_jobs where job_id=j2.job_id) <= ?1"
      ")";
  const char *sql_delete_jobs =
      "delete from jobs where keep=0"
      "  and not exists (select 1 from filetree where"
      "                  filetree.job_id=jobs.job_id and"
      "                  filetree.access=2)"
      "  and (select coalesce(max(run_id), 0) from run_jobs where job_id=jobs.job_id) <= ?1"
      // Avoid deleting failed jobs to work around a bug where anything that produced *no* output
      // would be immediately cleaned up on the very next run, potentially before the user had a
      // chance to debug what went wrong.
      "  and coalesce((select status from stats where stats.stat_id=jobs.stat_id), 0) = 0"
      "  and jobs.runner_status is null";
  // A deleted=1 row never owns the physical file at its path -- some other (live) row does, or
  // nothing in Wake does -- and once no `filetree` entry references it the metadata which had been
  // saved for Job bookkeeping is likewise no longer needed.
  //
  // This doesn't attempt to exclude the current run from the is-active-Path check of `run_files`
  // as this is meant to only be cleanup and should specifically *not* break Paths unexpectedly.
  // Because of that, when this is called in functions intended for *end-of-run* cleanup, it should
  // only be called after `finish_run()` or some other means of clearing out the current run.
  const char *sql_delete_stale_files =
      "delete from files"
      "  where deleted = 1"
      "  and file_id not in (select file_id from run_files)"
      "  and not exists (select 1 from filetree where filetree.file_id = files.file_id)";
  const char *sql_delete_dups =
      "delete from stats where stat_id in"
      " (select stat_id from (select hashcode, count(*) as num, max(stat_id) as keep from stats "
      "group by hashcode) d, stats s"
      "  where d.num>1 and s.hashcode=d.hashcode and s.stat_id<>d.keep except select stat_id from "
      "jobs)";
  const char *sql_delete_stats =
      "delete from stats where stat_id in"
      " (select stat_id from stats"
      "  where stat_id not in (select stat_id from jobs)"
      "  order by stat_id desc limit 9999999 offset 4*(select count(*) from jobs))";
  const char *sql_revtop_order = "select job_id from run_jobs where run_id=? order by job_id desc";
  const char *sql_setcrit_path =
      "update stats set pathtime=runtime+("
      "  select coalesce(max(s.pathtime),0) from filetree f1, filetree f2, jobs j, stats s"
      "  where f1.job_id=?1 and f1.access=2 and f1.file_id=f2.file_id and f2.access=0 and "
      "f2.job_id=j.job_id and j.stat_id=s.stat_id and f1.modified=f2.modified"
      ") where stat_id=(select stat_id from jobs where job_id=?1)";
  const char *sql_tag_job = "insert into tags(job_id, uri, content) values(?, ?, ?)";
  const char *sql_get_tags = "select job_id, uri, content from tags where job_id=?";
  const char *sql_get_all_tags = "select job_id, uri, content from tags";
  const char *sql_get_all_runs =
      "select run_id, time, end_time, cmdline from runs order by time ASC";
  const char *sql_get_edges =
      "select distinct user.job_id as user, used.job_id as used"
      "  from filetree user, filetree used"
      "   where user.access=0 and user.file_id=used.file_id and used.access=2";
  const char *sql_get_file_dependency =
      "SELECT l.job_id, r.job_id"
      " FROM filetree l"
      " INNER JOIN filetree r"
      " ON l.file_id = r.file_id"
      " WHERE l.access = 2 AND r.access = 0";
  // Every file *except* those owned by a source/claim job is a candidate output to remove in the
  // course of `wake --clean`.  However, in some cases (e.g. jobs with nondeterministic outputs)
  // the `files` entry can outlive its originating job, so `files` needs to be the outer table.
  const char *sql_get_output_files =
      "select distinct f.path"
      " from files f"
      " where f.deleted = 0"
      " and not exists ("
      "   select 1 from filetree ft join jobs j on ft.job_id=j.job_id"
      "   where ft.file_id = f.file_id"
      "   and ft.access = 2"
      "   and (substr(cast(j.commandline as varchar), 1, 8) = '<source>'"
      "        or substr(cast(j.commandline as varchar), 1, 7) = '<claim>')"
      " )";
  const char *sql_remove_output_files =
      "delete from files"
      " where deleted = 0"
      " and not exists ("
      "   select 1 from filetree ft join jobs j on ft.job_id=j.job_id"
      "   where ft.file_id = files.file_id"
      "   and ft.access = 2"
      "   and (substr(cast(j.commandline as varchar), 1, 8) = '<source>'"
      "        or substr(cast(j.commandline as varchar), 1, 7) = '<claim>')"
      " )";
  const char *sql_get_all_file_paths = "select file_id, path, type, deleted from files";
  const char *sql_delete_jobs_by_dead_file =
      "delete from jobs where job_id in"
      " (select distinct job_id from filetree where file_id=?)";
  const char *sql_remove_all_jobs = "delete from jobs";
  const char *sql_get_unhashed_file_paths = "select path from unhashed_files";
  const char *sql_insert_unhashed_file = "insert into unhashed_files(job_id, path) values(?, ?)";
  const char *sql_get_interleaved_output =
      "select l.output, l.descriptor"
      " from log l"
      " where l.job_id = ?"
      " order by l.seconds";
  const char *sql_set_runner_status = "update jobs set runner_status=? where job_id=?";
  const char *sql_get_runner_status = "select runner_status from jobs where job_id=?";
  const char *sql_insert_run_job = "insert or ignore into run_jobs(run_id, job_id) values(?, ?)";
  const char *sql_check_job_exists = "select 1 from jobs where job_id=?";
  const char *sql_get_gc_watermark = "select min(run_id) - 1 from runs where end_time is null";
  const char *sql_set_run_end_time = "update runs set end_time = ? where run_id = ?";
  const char *sql_get_incomplete_runs = "select run_id, time from runs where end_time is null";
  const char *sql_clear_run_files = "delete from run_files where run_id = ?";
  const char *sql_set_starttime = "update jobs set starttime=? where job_id=?";
  const char *sql_get_dead_hashes =
      "with disk_batch(hash) as ("
      " VALUES "
      "   (?), (?), (?), (?), (?), (?), (?), (?), (?), (?), (?), (?), (?), (?), (?), (?),"
      "   (?), (?), (?), (?), (?), (?), (?), (?), (?), (?), (?), (?), (?), (?), (?), (?),"
      "   (?), (?), (?), (?), (?), (?), (?), (?), (?), (?), (?), (?), (?), (?), (?), (?),"
      "   (?), (?), (?), (?), (?), (?), (?), (?), (?), (?), (?), (?), (?), (?), (?), (?),"
      "   (?), (?), (?), (?), (?), (?), (?), (?), (?), (?), (?), (?), (?), (?), (?), (?),"
      "   (?), (?), (?), (?), (?), (?), (?), (?), (?), (?), (?), (?), (?), (?), (?), (?),"
      "   (?), (?), (?), (?), (?), (?), (?), (?), (?), (?), (?), (?), (?), (?), (?), (?),"
      "   (?), (?), (?), (?), (?), (?), (?), (?), (?), (?), (?), (?), (?), (?), (?), (?),"
      "   (?), (?), (?), (?), (?), (?), (?), (?), (?), (?), (?), (?), (?), (?), (?), (?),"
      "   (?), (?), (?), (?), (?), (?), (?), (?), (?), (?), (?), (?), (?), (?), (?), (?),"
      "   (?), (?), (?), (?), (?), (?), (?), (?), (?), (?), (?), (?), (?), (?), (?), (?),"
      "   (?), (?), (?), (?), (?), (?), (?), (?), (?), (?), (?), (?), (?), (?), (?), (?),"
      "   (?), (?), (?), (?), (?), (?), (?), (?), (?), (?), (?), (?), (?), (?), (?), (?),"
      "   (?), (?), (?), (?), (?), (?), (?), (?), (?), (?), (?), (?), (?), (?), (?), (?),"
      "   (?), (?), (?), (?), (?), (?), (?), (?), (?), (?), (?), (?), (?), (?), (?), (?),"
      "   (?), (?), (?), (?), (?), (?), (?), (?), (?), (?), (?), (?), (?), (?), (?), (?))"
      "select d.hash from disk_batch d where d.hash is not null and not exists ("
      "  select 1 from files where hash=d.hash and deleted=0"
      ")";
  const char *sql_insert_live_job =
      "insert or replace into live_jobs(job_id, run_id, pid) values(?, ?, ?)";
  const char *sql_clear_live_job = "delete from live_jobs where job_id = ?";
  const char *sql_clear_live_jobs_by_run = "delete from live_jobs where run_id = ?";
  const char *sql_get_live_job =
      "select lj.pid, lj.run_id, j.directory from live_jobs lj"
      " join jobs j on lj.job_id = j.job_id"
      " join runs r on lj.run_id = r.run_id and r.end_time is null"
      " where lj.job_id = ?";

#define PREPARE(sql, member)                                                           \
  ret = sqlite3_prepare_v2(imp->db, sql, -1, &imp->member, 0);                         \
  if (ret != SQLITE_OK) {                                                              \
    std::string out = std::string("sqlite3_prepare_v2 " #member ": ") + imp->errmsg(); \
    close();                                                                           \
    return out;                                                                        \
  }

  PREPARE(sql_get_entropy, get_entropy);
  PREPARE(sql_set_entropy, set_entropy);
  PREPARE(sql_add_run, add_run);
  PREPARE(sql_begin_ro_txn, begin_ro_txn);
  PREPARE(sql_begin_rw_txn, begin_rw_txn);
  PREPARE(sql_commit_txn, commit_txn);
  PREPARE(sql_predict_job, predict_job);
  PREPARE(sql_stats_job, stats_job);
  PREPARE(sql_insert_job, insert_job);
  PREPARE(sql_insert_tree, insert_tree);
  PREPARE(sql_insert_log, insert_log);
  PREPARE(sql_insert_file, insert_file);
  PREPARE(sql_reset_deleted, reset_deleted);
  PREPARE(sql_claim_file, claim_file);
  PREPARE(sql_mark_stale_path_files, mark_stale_path_files);
  PREPARE(sql_get_log, get_log);
  PREPARE(sql_replay_log, replay_log);
  PREPARE(sql_get_tree, get_tree);
  PREPARE(sql_get_tree_id, get_tree_id);
  PREPARE(sql_add_stats, add_stats);
  PREPARE(sql_link_stats, link_stats);
  PREPARE(sql_detect_overlap, detect_overlap);
  PREPARE(sql_delete_overlap, delete_overlap);
  PREPARE(sql_find_prior, find_prior);
  PREPARE(sql_delete_prior, delete_prior);
  PREPARE(sql_delete_jobs, delete_jobs);
  PREPARE(sql_delete_stale_files, delete_stale_files);
  PREPARE(sql_delete_dups, delete_dups);
  PREPARE(sql_delete_stats, delete_stats);
  PREPARE(sql_revtop_order, revtop_order);
  PREPARE(sql_setcrit_path, setcrit_path);
  PREPARE(sql_tag_job, tag_job);
  PREPARE(sql_get_tags, get_tags);
  PREPARE(sql_get_all_tags, get_all_tags);
  PREPARE(sql_get_all_runs, get_all_runs);
  PREPARE(sql_get_edges, get_edges);
  PREPARE(sql_get_file_dependency, get_file_dependency);
  PREPARE(sql_get_output_files, get_output_files);
  PREPARE(sql_remove_output_files, remove_output_files);
  PREPARE(sql_get_all_file_paths, get_all_file_paths);
  PREPARE(sql_delete_jobs_by_dead_file, delete_jobs_by_dead_file);
  PREPARE(sql_remove_all_jobs, remove_all_jobs);
  PREPARE(sql_get_unhashed_file_paths, get_unhashed_file_paths);
  PREPARE(sql_insert_unhashed_file, insert_unhashed_file);
  PREPARE(sql_get_interleaved_output, get_interleaved_output);
  PREPARE(sql_set_runner_status, set_runner_status);
  PREPARE(sql_get_runner_status, get_runner_status);
  PREPARE(sql_insert_run_job, insert_run_job);
  PREPARE(sql_check_job_exists, check_job_exists);
  PREPARE(sql_get_gc_watermark, get_gc_watermark);
  PREPARE(sql_set_run_end_time, set_run_end_time);
  PREPARE(sql_get_incomplete_runs, get_incomplete_runs);
  PREPARE(sql_clear_run_files, clear_run_files);
  PREPARE(sql_set_starttime, set_starttime);
  PREPARE(sql_get_dead_hashes, get_dead_hashes);
  PREPARE(sql_insert_live_job, insert_live_job);
  PREPARE(sql_clear_live_job, clear_live_job);
  PREPARE(sql_clear_live_jobs_by_run, clear_live_jobs_by_run);
  PREPARE(sql_get_live_job, get_live_job);

  return "";
}

void Database::close() {
  int ret;

#define FINALIZE(member)                                                                       \
  if (imp->member) {                                                                           \
    ret = sqlite3_finalize(imp->member);                                                       \
    if (ret != SQLITE_OK) {                                                                    \
      std::cerr << "Could not sqlite3_finalize " << #member << ": " << sqlite3_errmsg(imp->db) \
                << std::endl;                                                                  \
      return;                                                                                  \
    }                                                                                          \
  }                                                                                            \
  imp->member = 0;

  FINALIZE(get_entropy);
  FINALIZE(set_entropy);
  FINALIZE(add_run);
  FINALIZE(begin_ro_txn);
  FINALIZE(begin_rw_txn);
  FINALIZE(commit_txn);
  FINALIZE(predict_job);
  FINALIZE(stats_job);
  FINALIZE(insert_job);
  FINALIZE(insert_tree);
  FINALIZE(insert_log);
  FINALIZE(insert_file);
  FINALIZE(reset_deleted);
  FINALIZE(claim_file);
  FINALIZE(mark_stale_path_files);
  FINALIZE(get_log);
  FINALIZE(replay_log);
  FINALIZE(get_tree);
  FINALIZE(get_tree_id);
  FINALIZE(add_stats);
  FINALIZE(link_stats);
  FINALIZE(detect_overlap);
  FINALIZE(delete_overlap);
  FINALIZE(find_prior);
  FINALIZE(delete_prior);
  FINALIZE(delete_jobs);
  FINALIZE(delete_stale_files);
  FINALIZE(delete_dups);
  FINALIZE(delete_stats);
  FINALIZE(revtop_order);
  FINALIZE(setcrit_path);
  FINALIZE(tag_job);
  FINALIZE(get_tags);
  FINALIZE(get_all_tags);
  FINALIZE(get_all_runs);
  FINALIZE(get_edges);
  FINALIZE(get_file_dependency);
  FINALIZE(get_output_files);
  FINALIZE(remove_output_files);
  FINALIZE(get_all_file_paths);
  FINALIZE(delete_jobs_by_dead_file);
  FINALIZE(remove_all_jobs);
  FINALIZE(get_unhashed_file_paths);
  FINALIZE(insert_unhashed_file);
  FINALIZE(get_interleaved_output);
  FINALIZE(set_runner_status);
  FINALIZE(get_runner_status);
  FINALIZE(insert_run_job);
  FINALIZE(check_job_exists);
  FINALIZE(get_gc_watermark);
  FINALIZE(set_run_end_time);
  FINALIZE(get_incomplete_runs);
  FINALIZE(clear_run_files);
  FINALIZE(set_starttime);
  FINALIZE(get_dead_hashes);
  FINALIZE(insert_live_job);
  FINALIZE(clear_live_job);
  FINALIZE(clear_live_jobs_by_run);
  FINALIZE(get_live_job);

  imp->run_lock.reset();

  close_db(this);
}

void Database::detail::finish_stmt(const char *why, sqlite3_stmt *stmt) const {
  int ret;

  if (debugdb) {
    std::stringstream s;
    s << "DB:: ";
#if SQLITE_VERSION_NUMBER >= 3014000
    char *tmp = sqlite3_expanded_sql(stmt);
    s << tmp;
    sqlite3_free(tmp);
#else
    s << sqlite3_sql(stmt);
#endif
    s << std::endl;
    status_get_generic_stream(STREAM_LOG) << s.str() << std::endl;
  }

  ret = sqlite3_reset(stmt);
  if (ret != SQLITE_OK) {
    std::cerr << why << "; sqlite3_reset: " << errmsg() << std::endl;
    exit(1);
  }

  ret = sqlite3_clear_bindings(stmt);
  if (ret != SQLITE_OK) {
    std::cerr << why << "; sqlite3_clear_bindings: " << errmsg() << std::endl;
    exit(1);
  }
}

void Database::detail::single_step(const char *why, sqlite3_stmt *stmt) const {
  auto print_failing_statement = [&] {
    std::cerr << "The failing statement was: ";
#if SQLITE_VERSION_NUMBER >= 3014000
    char *tmp = sqlite3_expanded_sql(stmt);
    std::cerr << tmp;
    sqlite3_free(tmp);
#else
    std::cerr << sqlite3_sql(stmt);
#endif
    std::cerr << std::endl;
  };

  if (is_readonly() && !sqlite3_stmt_readonly(stmt)) {
    // Defense in depth: SQLite's own SQLITE_OPEN_READONLY (and, for the ReadOnlyImmutable
    // fallback, the relaxed-locking immutable=1 mode) should already prevent this, but Wake
    // itself also knows this connection is supposed to be read-only. Catching it here gives a
    // specific, immediate diagnostic rather than relying solely on SQLite's own rejection —
    // which, in the ReadOnlyImmutable fallback mode, has deliberately weaker guarantees.
    std::cerr << why
              << "; attempted to execute a write statement on a read-only database connection."
              << std::endl;
    print_failing_statement();
    exit(1);
  }

  int ret;
  int retries = 0;
  const int max_retries = 3;

  while (true) {
    ret = sqlite3_step(stmt);
    if ((ret == SQLITE_BUSY || ret == SQLITE_LOCKED) && retries < max_retries) {
      retries++;
      std::cerr << "DB retry " << retries << " for: " << why << std::endl;
      usleep(100000 * retries);  // 100ms, 200ms, 300ms backoff
      sqlite3_reset(stmt);
      continue;
    }
    break;
  }

  if (ret != SQLITE_DONE) {
    std::cerr << why << "; sqlite3_step: " << errmsg() << std::endl;
    std::cerr << "Error code: " << ret << " (SQLITE_BUSY=" << SQLITE_BUSY
              << ", SQLITE_LOCKED=" << SQLITE_LOCKED << ")" << std::endl;
    print_failing_statement();
    exit(1);
  }

  finish_stmt(why, stmt);
}

static void bind_blob(const char *why, sqlite3_stmt *stmt, int index, const char *str, size_t len) {
  int ret;
  ret = sqlite3_bind_blob(stmt, index, str, len, SQLITE_STATIC);
  if (ret != SQLITE_OK) {
    std::cerr << why << "; sqlite3_bind_blob(" << index
              << "): " << sqlite3_errmsg(sqlite3_db_handle(stmt)) << std::endl;
    exit(1);
  }
}

static void bind_blob(const char *why, sqlite3_stmt *stmt, int index, const std::string &x) {
  bind_blob(why, stmt, index, x.data(), x.size());
}

static void bind_string(const char *why, sqlite3_stmt *stmt, int index, const char *str,
                        size_t len) {
  int ret;
  ret = sqlite3_bind_text(stmt, index, str, len, SQLITE_STATIC);
  if (ret != SQLITE_OK) {
    std::cerr << why << "; sqlite3_bind_text(" << index
              << "): " << sqlite3_errmsg(sqlite3_db_handle(stmt)) << std::endl;
    exit(1);
  }
}

static void bind_string(const char *why, sqlite3_stmt *stmt, int index, std::string_view x) {
  bind_string(why, stmt, index, x.data(), x.size());
}

static void bind_integer(const char *why, sqlite3_stmt *stmt, int index, long x) {
  int ret;
  ret = sqlite3_bind_int64(stmt, index, x);
  if (ret != SQLITE_OK) {
    std::cerr << why << "; sqlite3_bind_int64(" << index
              << "): " << sqlite3_errmsg(sqlite3_db_handle(stmt)) << std::endl;
    exit(1);
  }
}

static void bind_double(const char *why, sqlite3_stmt *stmt, int index, double x) {
  int ret;
  ret = sqlite3_bind_double(stmt, index, x);
  if (ret != SQLITE_OK) {
    std::cerr << why << "; sqlite3_bind_double(" << index
              << "): " << sqlite3_errmsg(sqlite3_db_handle(stmt)) << std::endl;
    exit(1);
  }
}

static void bind_null(const char *why, sqlite3_stmt *stmt, int index) {
  int ret;
  ret = sqlite3_bind_null(stmt, index);
  if (ret != SQLITE_OK) {
    std::cerr << why << "; sqlite3_bind_null(" << index
              << "): " << sqlite3_errmsg(sqlite3_db_handle(stmt)) << std::endl;
    exit(1);
  }
}

static std::string rip_column(sqlite3_stmt *stmt, int col) {
  return std::string(static_cast<const char *>(sqlite3_column_blob(stmt, col)),
                     sqlite3_column_bytes(stmt, col));
}

void Database::entropy(uint64_t *key, int words) {
  const char *why = "Could not restore entropy";
  int word;

  begin_ro_txn();

  // Use entropy from DB
  for (word = 0; word < words; ++word) {
    if (sqlite3_step(imp->get_entropy) != SQLITE_ROW) break;
    key[word] = sqlite3_column_int64(imp->get_entropy, 0);
  }
  imp->finish_stmt(why, imp->get_entropy);
  end_txn();

  if (word == words) return;

  if (imp->is_readonly()) {
    // A read-only inspection needs a consistent key only within this invocation; when persisted
    // entropy is missing, its generated in-memory values can be discarded without comparison to
    // later invocations because inspections never persist data.
    return;
  }

  begin_rw_txn();

  for (word = 0; word < words; ++word) {
    if (sqlite3_step(imp->get_entropy) != SQLITE_ROW) break;
    key[word] = sqlite3_column_int64(imp->get_entropy, 0);
  }
  imp->finish_stmt(why, imp->get_entropy);

  // Save any additional entropy needed
  for (; word < words; ++word) {
    bind_integer(why, imp->set_entropy, 1, key[word]);
    imp->single_step(why, imp->set_entropy);
  }

  end_txn();
}

void Database::prepare(const std::string &cmdline) {
  auto ts = gettime_ns();

  const char *why = "Could not insert run";
  begin_rw_txn();
  bind_integer(why, imp->add_run, 1, ts);
  bind_string(why, imp->add_run, 2, cmdline);
  imp->single_step(why, imp->add_run);
  imp->run_id = sqlite3_last_insert_rowid(imp->db);

  // Acquire lock before committing, so we never appear incomplete without one.
  auto lock = RunLock::create_and_acquire(imp->run_id, true);
  if (!lock) {
    std::cerr << "error: " << lock.error() << std::endl;
    exit(1);
  }
  imp->run_lock = std::move(*lock);
  end_txn();

  // Reap any dead runs (our run_id is automatically excluded).
  reap_dead_runs();

  begin_ro_txn();
  why = "Could not compute GC watermark";
  if (sqlite3_step(imp->get_gc_watermark) == SQLITE_ROW) {
    imp->gc_watermark = sqlite3_column_int64(imp->get_gc_watermark, 0);
  } else {
    std::cerr << "warning: unable to compute GC watermark" << std::endl;
    imp->gc_watermark = 0;
  }
  imp->finish_stmt(why, imp->get_gc_watermark);

  end_txn();
}

long Database::current_run_id() const { return imp->run_id; }

std::vector<long> Database::unfinished_current_run_jobs() const {
  return {imp->unfinished_current_run_jobs.begin(), imp->unfinished_current_run_jobs.end()};
}

void Database::finish_run() {
  auto ts = gettime_ns();

  const char *why = "Could not set run end_time";
  begin_rw_txn();
  bind_integer(why, imp->set_run_end_time, 1, ts);
  bind_integer(why, imp->set_run_end_time, 2, imp->run_id);
  imp->single_step(why, imp->set_run_end_time);
  bind_integer(why, imp->clear_run_files, 1, imp->run_id);
  imp->single_step("Could not clear run_files for finished run", imp->clear_run_files);
  bind_integer(why, imp->clear_live_jobs_by_run, 1, imp->run_id);
  imp->single_step("Could not clear live_jobs for finished run", imp->clear_live_jobs_by_run);
  end_txn();

  // Remove our own lock file - we're done with this run
  if (imp->run_lock) {
    imp->run_lock->unlink_file();
  }
}

void Database::reap_dead_runs() {
  auto ts = gettime_ns();

  // Query incomplete runs, excluding our own (imp->run_id is 0 if no run).
  auto *why = "Could not query incomplete runs";
  std::vector<std::pair<long, int64_t>> incomplete_runs;  // (run_id, start_time)
  begin_ro_txn();
  while (sqlite3_step(imp->get_incomplete_runs) == SQLITE_ROW) {
    long run_id = sqlite3_column_int64(imp->get_incomplete_runs, 0);
    int64_t start_time = sqlite3_column_int64(imp->get_incomplete_runs, 1);
    if (run_id != imp->run_id) {
      incomplete_runs.emplace_back(run_id, start_time);
    }
  }
  imp->finish_stmt(why, imp->get_incomplete_runs);
  end_txn();

  // Probe locks outside any transaction to avoid blocking DB during IO.
  // If we can acquire a run's lock, that process is dead.
  std::vector<long> dead_runs;
  for (const auto &[run_id, start_time] : incomplete_runs) {
    auto result = RunLockProbe::probe(run_id, start_time, ts, /*cleanup=*/true);
    if (!result) {
      std::cerr << "warning: " << result.error() << std::endl;
    } else if (*result) {
      dead_runs.push_back(run_id);
    }
  }

  // Mark dead runs as reaped (end_time := -1).
  if (!dead_runs.empty()) {
    begin_rw_txn();
    why = "Could not reap dead run";
    for (long dead_run : dead_runs) {
      bind_integer(why, imp->set_run_end_time, 1, static_cast<int64_t>(-1));
      bind_integer(why, imp->set_run_end_time, 2, dead_run);
      imp->single_step(why, imp->set_run_end_time);
      bind_integer(why, imp->clear_run_files, 1, dead_run);
      imp->single_step("Could not clear run_files for dead run", imp->clear_run_files);
      bind_integer(why, imp->clear_live_jobs_by_run, 1, dead_run);
      imp->single_step("Could not clear live_jobs for dead run", imp->clear_live_jobs_by_run);
    }
    end_txn();
  }
}

void Database::clean() {
  const char *why = "Could not compute critical path";
  begin_rw_txn();
  bind_integer(why, imp->revtop_order, 1, imp->run_id);
  while (sqlite3_step(imp->revtop_order) == SQLITE_ROW) {
    bind_integer(why, imp->setcrit_path, 1, sqlite3_column_int64(imp->revtop_order, 0));
    imp->single_step(why, imp->setcrit_path);
  }
  imp->finish_stmt(why, imp->revtop_order);

  bind_integer(why, imp->delete_jobs, 1, imp->gc_watermark);
  imp->single_step("Could not clean database jobs", imp->delete_jobs);

  imp->single_step("Could not clean database dups", imp->delete_dups);
  imp->single_step("Could not clean database stats", imp->delete_stats);
  imp->single_step("Could not clean stale file entries", imp->delete_stale_files);

  end_txn();

  // Add checkpoint after cleanup operations
  checkpoint(false);  // Non-blocking checkpoint for sync point

  vacuum();
}

void Database::vacuum(bool incremental) {
  // Non-incremental requires extended exclusive access to entire DB.
  auto *command = incremental ? "PRAGMA incremental_vacuum;" : "vacuum;";

  char *fail = nullptr;
  int ret = sqlite3_exec(imp->db, command, 0, 0, &fail);
  auto *err = fail ? fail : "unknown error";
  auto *kind = incremental ? "incremental" : "full";
  if (ret != SQLITE_OK)
    std::cerr << "Could not recover space (" << kind << "): " << err << std::endl;
  sqlite3_free(fail);
}

void Database::checkpoint(bool blocking) {
  if (!imp->db) return;

  int mode = blocking ? SQLITE_CHECKPOINT_TRUNCATE : SQLITE_CHECKPOINT_PASSIVE;
  int wal_pages, checkpointed_pages;

  int ret = sqlite3_wal_checkpoint_v2(imp->db, nullptr, mode, &wal_pages, &checkpointed_pages);

  if (imp->debugdb && ret == SQLITE_OK) {
    std::cerr << "Checkpoint: " << checkpointed_pages << "/" << wal_pages << " pages transferred"
              << std::endl;
  }
}

void Database::begin_ro_txn() const {
  imp->single_step("Could not begin a deferred transaction", imp->begin_ro_txn);
}

void Database::begin_rw_txn() const {
  imp->single_step("Could not begin an immediate transaction", imp->begin_rw_txn);
}

void Database::end_txn() const {
  imp->single_step("Could not commit a transaction", imp->commit_txn);
}

namespace {
struct PathInfo {
  std::string_view path;
  std::string_view hash;
  std::string_view type;
  long mode;
  long modified;

  // Compare, ignoring mtime.
  bool same_identity(const PathInfo &b) const {
    return path == b.path && hash == b.hash && type == b.type && mode == b.mode;
  }
  bool operator==(const PathInfo &b) const { return same_identity(b) && modified == b.modified; }
  bool operator!=(const PathInfo &b) const { return !(*this == b); }
};
}  // end namespace

template <typename F>
static bool foreach_pathinfo(std::string_view s, F &&f) {
  static_assert(std::is_invocable_v<F &, PathInfo>, "Callback must be invocable with PathInfo");
  using R = std::invoke_result_t<F &, PathInfo>;

  static_assert(std::is_same_v<R, void> || std::is_same_v<R, bool>,
                "Callback must return void or bool");

  if (!s.empty() && s.back() != '\0') return false;

  size_t pos = 0;
  size_t sz = s.size();
  while (pos < sz) {
    size_t p_end = s.find('\0', pos);
    if (p_end == pos) return false;

    size_t h_start = p_end + 1;
    size_t h_end = s.find('\0', h_start);
    if (h_end == std::string_view::npos || h_end == h_start) return false;

    size_t t_start = h_end + 1;
    size_t t_end = s.find('\0', t_start);
    if (t_end == std::string_view::npos || t_end == t_start) return false;

    size_t m_start = t_end + 1;
    size_t m_end = s.find('\0', m_start);
    if (m_end == std::string_view::npos || m_end == m_start) return false;

    long mode;
    if (auto [_, ec] = std::from_chars(s.data() + m_start, s.data() + m_end, mode);
        ec != std::errc())
      return false;

    size_t mod_start = m_end + 1;
    size_t mod_end = s.find('\0', mod_start);
    if (mod_end == std::string_view::npos || mod_end == mod_start) return false;

    long modified;
    if (auto [_, ec] = std::from_chars(s.data() + mod_start, s.data() + mod_end, modified);
        ec != std::errc())
      return false;

    const PathInfo pi{s.substr(pos, p_end - pos), s.substr(h_start, h_end - h_start),
                      s.substr(t_start, t_end - t_start), mode, modified};

    if constexpr (!std::is_void_v<R>) {
      if (!std::invoke(f, pi)) return false;
    } else {
      std::invoke(f, pi);
    }

    pos = mod_end + 1;
  }

  return true;
}

static std::optional<std::unordered_map<std::string_view, PathInfo>> build_path_to_pathinfo(
    std::string_view s) {
  std::unordered_map<std::string_view, PathInfo> m;

  bool res = foreach_pathinfo(s, [&m](const PathInfo &pi) { m.emplace(pi.path, pi); });

  if (!res) return std::nullopt;

  return m;
}

// This function needs to be able to run twice in succession and return the same results
// ... because heap allocations are created to hold the file list output by this function.
Usage Database::reuse_job(const std::string &directory, const std::string &environment,
                          const std::string &commandline, const std::string &stdin_file,
                          uint64_t signature, bool is_atty, const std::string &visible, bool check,
                          long &job, std::string &label, std::vector<FileReflection> &files,
                          double *pathtime) {
  Usage out;
  const char *why = "Could not check for a cached job";

  auto vis_hashes = build_path_to_pathinfo(visible);
  if (!vis_hashes) {
    status_get_generic_stream(STREAM_ERROR)
        << "reuse_job given invalid 'visible' string" << std::endl;
    exit(1);
  }

  struct JobCandidate {
    long job;
    long stat_id;
    std::string label;
  };
  std::vector<JobCandidate> matches;

  // (RO) Look for candidate prior jobs, check visible set.
  begin_ro_txn();
  bind_string(why, imp->find_prior, 1, directory);
  bind_blob(why, imp->find_prior, 2, commandline);
  bind_blob(why, imp->find_prior, 3, environment);
  bind_string(why, imp->find_prior, 4, stdin_file);
  bind_integer(why, imp->find_prior, 5, signature);
  bind_integer(why, imp->find_prior, 6, is_atty);
  while (sqlite3_step(imp->find_prior) == SQLITE_ROW) {
    auto job = static_cast<long>(sqlite3_column_int64(imp->find_prior, 0));
    auto stat_id = static_cast<long>(sqlite3_column_int64(imp->find_prior, 1));
    auto label = rip_column(imp->find_prior, 2);
    matches.push_back({job, stat_id, std::move(label)});
  }
  imp->finish_stmt(why, imp->find_prior);

  if (matches.empty()) {
    out.found = false;
    end_txn();
    return out;
  }

  auto match_it = std::find_if(matches.begin(), matches.end(), [&](const auto &candidate) -> bool {
    bind_integer(why, imp->get_tree, 1, candidate.job);
    bind_integer(why, imp->get_tree, 2, VISIBLE);

    while (sqlite3_step(imp->get_tree) == SQLITE_ROW) {
      auto path = rip_column(imp->get_tree, 0);
      auto hash = rip_column(imp->get_tree, 1);
      auto type = rip_column(imp->get_tree, 2);
      long mode = sqlite3_column_int64(imp->get_tree, 3);
      PathInfo vis{path, hash, type, mode, /*modified=*/0};

      // Deliberately do not consider 'modified' for purposes of job reuse.
      auto it = vis_hashes->find(path);
      if (it == vis_hashes->end() || !it->second.same_identity(vis)) {
        imp->finish_stmt(why, imp->get_tree);
        return false;
      }
    }
    imp->finish_stmt(why, imp->get_tree);
    return true;
  });
  out.found = match_it != matches.end();
  if (!out.found) {
    end_txn();
    return out;
  }

  job = match_it->job;
  label = match_it->label;

  // Gather statistics
  bind_integer(why, imp->stats_job, 1, match_it->stat_id);
  if (sqlite3_step(imp->stats_job) == SQLITE_ROW) {
    out.status = sqlite3_column_int64(imp->stats_job, 0);
    out.runtime = sqlite3_column_double(imp->stats_job, 1);
    out.cputime = sqlite3_column_double(imp->stats_job, 2);
    out.membytes = sqlite3_column_int64(imp->stats_job, 3);
    out.ibytes = sqlite3_column_int64(imp->stats_job, 4);
    out.obytes = sqlite3_column_int64(imp->stats_job, 5);
    *pathtime = sqlite3_column_double(imp->stats_job, 6);
  } else {
    out.found = false;
  }
  imp->finish_stmt(why, imp->stats_job);

  if (!out.found) {
    end_txn();
    return out;
  }

  // Gather list of outputs.
  bind_integer(why, imp->get_tree, 1, job);
  bind_integer(why, imp->get_tree, 2, OUTPUT);
  while (sqlite3_step(imp->get_tree) == SQLITE_ROW) {
    std::string path = rip_column(imp->get_tree, 0);
    std::string hash = rip_column(imp->get_tree, 1);
    std::string type = rip_column(imp->get_tree, 2);
    long mode = sqlite3_column_int64(imp->get_tree, 3);
    long modified = sqlite3_column_int64(imp->get_tree, 4);
    bool deleted = sqlite3_column_int64(imp->get_tree, 5) != 0;
    bool blob_available = sqlite3_column_int64(imp->get_tree, 6) != 0;
    files.emplace_back(std::move(path), std::move(type), std::move(hash), mode, modified, deleted);
    // If the CAS blob is not available (no live files reference this hash), invalidate the cache.
    out.found = out.found && blob_available;
  }
  imp->finish_stmt(why, imp->get_tree);

  end_txn();  // End RO transaction

  if (!out.found) {
    return out;
  }

  // Only grab write lock if plan to actually use this!
  begin_rw_txn();

  // Double-check our job match is still present...
  bind_integer(why, imp->check_job_exists, 1, job);
  if (sqlite3_step(imp->check_job_exists) != SQLITE_ROW) {
    imp->finish_stmt(why, imp->check_job_exists);
    files.clear();
    end_txn();
    out.found = false;
    return out;
  }
  imp->finish_stmt(why, imp->check_job_exists);

  // Claim it!
  bind_integer(why, imp->insert_run_job, 1, imp->run_id);
  bind_integer(why, imp->insert_run_job, 2, job);
  imp->single_step(why, imp->insert_run_job);

  // Additionally claim all output files into run_files for GC protection,
  // and reset the deleted flag.
  for (const auto &file : files) {
    bind_integer(why, imp->claim_file, 1, imp->run_id);
    bind_string(why, imp->claim_file, 2, file.path);
    bind_string(why, imp->claim_file, 3, file.hash);
    bind_string(why, imp->claim_file, 4, file.type);
    bind_integer(why, imp->claim_file, 5, file.mode);
    imp->single_step(why, imp->claim_file);

    // The ability to perform this update within the same `claim_file` statement is gated behind
    // the `RETURNING` clause introduced in SQLite 3.35.0
    bind_string(why, imp->reset_deleted, 1, file.path);
    bind_string(why, imp->reset_deleted, 2, file.hash);
    bind_string(why, imp->reset_deleted, 3, file.type);
    bind_integer(why, imp->reset_deleted, 4, file.mode);
    imp->single_step(why, imp->reset_deleted);
    bool file_row_changed = sqlite3_changes(imp->db) != 0;

    // Reusing this job re-materializes file.path from CAS, so any other files row for that
    // path (e.g. from a job that superseded this one and was itself since reaped) is now stale.
    // We can skip the scan entirely when this row was already live (deleted=0) since the other
    // rows at that path would have been marked stale when this was originally added/updated.
    if (file_row_changed) {
      bind_string(why, imp->mark_stale_path_files, 1, file.path);
      bind_string(why, imp->mark_stale_path_files, 2, file.hash);
      bind_string(why, imp->mark_stale_path_files, 3, file.type);
      bind_integer(why, imp->mark_stale_path_files, 4, file.mode);
      imp->single_step(why, imp->mark_stale_path_files);
    }
  }

  end_txn();

  return out;
}

Usage Database::predict_job(uint64_t hashcode, double *pathtime) {
  Usage out;
  const char *why = "Could not predict a job";
  begin_ro_txn();
  bind_integer(why, imp->predict_job, 1, hashcode);
  if (sqlite3_step(imp->predict_job) == SQLITE_ROW) {
    out.found = true;
    out.status = sqlite3_column_int(imp->predict_job, 0);
    out.runtime = sqlite3_column_double(imp->predict_job, 1);
    out.cputime = sqlite3_column_double(imp->predict_job, 2);
    out.membytes = sqlite3_column_int64(imp->predict_job, 3);
    out.ibytes = sqlite3_column_int64(imp->predict_job, 4);
    out.obytes = sqlite3_column_int64(imp->predict_job, 5);
    *pathtime = sqlite3_column_double(imp->predict_job, 6);
  } else {
    out.found = false;
    out.status = 0;
    out.runtime = 0;
    out.cputime = 0;
    out.membytes = 0;
    out.ibytes = 0;
    out.obytes = 0;
    *pathtime = 0;
  }
  imp->finish_stmt(why, imp->predict_job);
  end_txn();
  return out;
}

void Database::insert_job(const std::string &directory, const std::string &commandline,
                          const std::string &environment, const std::string &stdin_file,
                          uint64_t signature, const std::string &label, const std::string &stack,
                          bool is_atty, const std::string &visible, long *job) {
  const char *why = "Could not insert a job";
  begin_rw_txn();
  bind_integer(why, imp->insert_job, 1, imp->run_id);
  bind_string(why, imp->insert_job, 2, label);
  bind_string(why, imp->insert_job, 3, directory);
  bind_blob(why, imp->insert_job, 4, commandline);
  bind_blob(why, imp->insert_job, 5, environment);
  bind_string(why, imp->insert_job, 6, stdin_file);
  bind_integer(why, imp->insert_job, 7, signature);
  bind_blob(why, imp->insert_job, 8, stack);
  bind_integer(why, imp->insert_job, 9, is_atty);
  imp->single_step(why, imp->insert_job);
  *job = sqlite3_last_insert_rowid(imp->db);

  // Record this job as part of the current run
  bind_integer(why, imp->insert_run_job, 1, imp->run_id);
  bind_integer(why, imp->insert_run_job, 2, *job);
  imp->single_step(why, imp->insert_run_job);

  bool valid_vis = foreach_pathinfo(visible, [&](const PathInfo &pi) {
    // Insert into filetree (using file_id looked up by path details).
    bind_integer(why, imp->insert_tree, 1, VISIBLE);
    bind_integer(why, imp->insert_tree, 2, *job);
    bind_string(why, imp->insert_tree, 3, pi.path);
    bind_string(why, imp->insert_tree, 4, pi.hash);
    bind_string(why, imp->insert_tree, 5, pi.type);
    bind_integer(why, imp->insert_tree, 6, pi.mode);
    bind_integer(why, imp->insert_tree, 7, pi.modified);
    imp->single_step(why, imp->insert_tree);
  });

  end_txn();

  if (!valid_vis) {
    status_get_generic_stream(STREAM_ERROR)
        << "insert_job given invalid 'visible' string" << std::endl;
    exit(1);
  }
}

template <class F>
static void scan_until_sep(char sep, const std::string &to_scan, F f) {
  auto begin = to_scan.begin();
  auto cur_start = begin;
  auto end = to_scan.end();
  while (begin < end) {
    if (*begin == sep) {
      // TODO: This would be better as a string_view. Since the allocation
      //       would not be forced. To compremise we can use an r-value string
      //       so that the user doesn't have to pay an *additional* allocation
      //       if they don't want to. This means its identical for user's that
      //       want to allocate this string anyway.
      f(std::string(cur_start, begin));
      ++begin;
      cur_start = begin;
    } else {
      ++begin;
    }
  }
}

void Database::finish_job(long job, const std::string &outputs, const std::string &all_outputs,
                          int64_t starttime, int64_t endtime, uint64_t hashcode, bool keep,
                          Usage reality) {
  std::unordered_set<std::string_view> output_set;
  std::vector<PathInfo> output_paths;

  bool res = foreach_pathinfo(outputs, [&output_set, &output_paths](const auto &pi) {
    output_set.insert(pi.path);
    output_paths.emplace_back(pi);
  });
  if (!res) {
    status_get_generic_stream(STREAM_ERROR)
        << "finish_job given invalid 'output' string" << std::endl;
    exit(1);
  }

  // Compute the unhashed_outputs
  std::vector<std::string> unhashed_outputs;
  scan_until_sep('\0', all_outputs, [&](std::string &&path) {
    if (!output_set.count(path)) unhashed_outputs.emplace_back(std::move(path));
  });

  const char *why = "Could not save job outputs";
  begin_rw_txn();

  bind_integer(why, imp->clear_live_job, 1, job);
  imp->single_step(why, imp->clear_live_job);

  bind_integer(why, imp->add_stats, 1, hashcode);
  bind_integer(why, imp->add_stats, 2, reality.status);
  bind_double(why, imp->add_stats, 3, reality.runtime);
  bind_double(why, imp->add_stats, 4, reality.cputime);
  bind_integer(why, imp->add_stats, 5, reality.membytes);
  bind_integer(why, imp->add_stats, 6, reality.ibytes);
  bind_integer(why, imp->add_stats, 7, reality.obytes);
  imp->single_step(why, imp->add_stats);
  bind_integer(why, imp->link_stats, 1, sqlite3_last_insert_rowid(imp->db));
  bind_integer(why, imp->link_stats, 2, endtime);
  bind_integer(why, imp->link_stats, 3, keep ? 1 : 0);
  bind_integer(why, imp->link_stats, 4, job);
  imp->single_step(why, imp->link_stats);

  // Insert outputs.
  for (const auto &output : output_paths) {
    bind_integer(why, imp->insert_tree, 1, OUTPUT);
    bind_integer(why, imp->insert_tree, 2, job);
    bind_string(why, imp->insert_tree, 3, output.path);
    bind_string(why, imp->insert_tree, 4, output.hash);
    bind_string(why, imp->insert_tree, 5, output.type);
    bind_integer(why, imp->insert_tree, 6, output.mode);
    bind_integer(why, imp->insert_tree, 7, output.modified);
    imp->single_step(why, imp->insert_tree);
  }

  // Insert unhashed outputs
  for (const auto &unhashed_output : unhashed_outputs) {
    bind_integer(why, imp->insert_unhashed_file, 1, job);
    bind_string(why, imp->insert_unhashed_file, 2, unhashed_output);
    imp->single_step(why, imp->insert_unhashed_file);
  }

  // Eagerly delete duplicate jobs (same command signature) from completed runs
  bind_integer(why, imp->delete_prior, 1, imp->gc_watermark);
  bind_integer(why, imp->delete_prior, 2, job);
  imp->single_step(why, imp->delete_prior);

  // Eagerly delete jobs with overlapping outputs from completed runs
  bind_integer(why, imp->delete_overlap, 1, imp->gc_watermark);
  bind_integer(why, imp->delete_overlap, 2, job);
  imp->single_step(why, imp->delete_overlap);

  // Detect if multiple jobs in this run output the same file (an error condition).
  // The run_jobs table tracks all jobs in the current run, allowing us to constrain
  // the overlap check to only jobs in this run (not jobs from previous runs).
  bool fail = false;
  bind_integer(why, imp->detect_overlap, 1, job);
  bind_integer(why, imp->detect_overlap, 2, imp->run_id);
  while (sqlite3_step(imp->detect_overlap) == SQLITE_ROW) {
    std::stringstream s;
    auto path = rip_column(imp->detect_overlap, 0);
    auto hash1 = rip_column(imp->detect_overlap, 1);
    long mode1 = sqlite3_column_int64(imp->detect_overlap, 2);
    auto type1 = rip_column(imp->detect_overlap, 3);
    auto hash2 = rip_column(imp->detect_overlap, 4);
    long mode2 = sqlite3_column_int64(imp->detect_overlap, 5);
    auto type2 = rip_column(imp->detect_overlap, 6);
    auto job2 = sqlite3_column_int64(imp->detect_overlap, 7);
    s << "File output by multiple Jobs: " << path << ":\n\tjob " << job << " has hash '" << hash1
      << "', mode: " << std::oct << mode1 << ", type: " << type1 << ";\n\tjob " << job2
      << " has hash '" << hash2 << "', mode: " << std::oct << mode2 << ", type: " << type2;
    status_get_generic_stream(STREAM_ERROR) << s.str() << std::endl;
    fail = true;
  }
  imp->finish_stmt(why, imp->detect_overlap);

  end_txn();

  imp->unfinished_current_run_jobs.erase(job);

  if (fail) exit(1);

  static int job_count = 0;
  if (++job_count % checkpoint_interval ==
      0) {  // Keep WAL manageable by checkpoinging each interval
    checkpoint(false);
  }
}

std::vector<std::string> Database::clear_jobs() {
  const char *why = "Could not clear jobs";
  std::vector<std::string> out;

  begin_rw_txn();

  while (sqlite3_step(imp->get_output_files) == SQLITE_ROW) {
    out.emplace_back(rip_column(imp->get_output_files, 0));
  }
  imp->finish_stmt(why, imp->get_output_files);

  while (sqlite3_step(imp->get_unhashed_file_paths) == SQLITE_ROW) {
    out.emplace_back(rip_column(imp->get_unhashed_file_paths, 0));
  }
  imp->finish_stmt(why, imp->get_unhashed_file_paths);

  // Now clear everything.
  imp->single_step(why, imp->remove_all_jobs);
  imp->single_step(why, imp->remove_output_files);
  imp->single_step(why, imp->delete_stale_files);

  end_txn();

  return out;
}

bool Database::clear_jobs_if_safe(wcl::function_ref<void(std::vector<std::string>)> delete_files) {
  const char *why = "Could not clear jobs";
  std::vector<std::string> out;

  // Ensure no new runs while we're cleaning, and that we have latest + consistent view.
  begin_rw_txn();

  if (sqlite3_step(imp->get_incomplete_runs) == SQLITE_ROW) {
    imp->finish_stmt(why, imp->get_incomplete_runs);
    end_txn();
    return false;
  }
  imp->finish_stmt(why, imp->get_incomplete_runs);
  while (sqlite3_step(imp->get_output_files) == SQLITE_ROW) {
    out.emplace_back(rip_column(imp->get_output_files, 0));
  }
  imp->finish_stmt(why, imp->get_output_files);

  while (sqlite3_step(imp->get_unhashed_file_paths) == SQLITE_ROW) {
    out.emplace_back(rip_column(imp->get_unhashed_file_paths, 0));
  }
  imp->finish_stmt(why, imp->get_unhashed_file_paths);

  imp->single_step(why, imp->remove_all_jobs);
  imp->single_step(why, imp->remove_output_files);
  imp->single_step(why, imp->delete_stale_files);

  // Delete files while still holding write lock. This prevents new
  // builds from starting until cleanup is complete.
  delete_files(std::move(out));

  end_txn();

  return true;
}

std::optional<size_t> Database::prune_to_workspace(
    wcl::function_ref<bool(const std::string &path, const std::string &type)> exists) {
  const char *why = "Could not prune workspace";

  // Hold the write lock for the entire operation so no new run can start between the
  // active check and the scan/delete, matching the pattern in clear_jobs_if_safe.
  begin_rw_txn();

  if (sqlite3_step(imp->get_incomplete_runs) == SQLITE_ROW) {
    imp->finish_stmt(why, imp->get_incomplete_runs);
    end_txn();
    return std::nullopt;
  }
  imp->finish_stmt(why, imp->get_incomplete_runs);

  // Check each unique output file_id once; collect those that fail the exists check.
  std::vector<int64_t> dead_files;
  while (sqlite3_step(imp->get_all_file_paths) == SQLITE_ROW) {
    int64_t file_id = sqlite3_column_int64(imp->get_all_file_paths, 0);
    const char *path = (const char *)sqlite3_column_text(imp->get_all_file_paths, 1);
    const char *type = (const char *)sqlite3_column_text(imp->get_all_file_paths, 2);
    bool deleted = sqlite3_column_int64(imp->get_all_file_paths, 3) != 0;
    if (path && type && (deleted || !exists(path, type))) dead_files.push_back(file_id);
  }
  imp->finish_stmt(why, imp->get_all_file_paths);

  size_t pruned = 0;
  for (int64_t file_id : dead_files) {
    bind_integer(why, imp->delete_jobs_by_dead_file, 1, file_id);
    imp->single_step(why, imp->delete_jobs_by_dead_file);
    pruned += sqlite3_changes(imp->db);
  }

  end_txn();

  if (pruned > 0) {
    checkpoint(false);
    vacuum();
  }

  return pruned;
}

void Database::tag_job(long job, const std::string &uri, const std::string &content) {
  const char *why = "Could not tag a job";
  begin_rw_txn();
  bind_integer(why, imp->tag_job, 1, job);
  bind_string(why, imp->tag_job, 2, uri);
  bind_string(why, imp->tag_job, 3, content);
  imp->single_step(why, imp->tag_job);
  end_txn();
}

std::vector<FileReflection> Database::get_tree(int kind, long job) {
  std::vector<FileReflection> out;
  const char *why = "Could not read job tree";
  begin_ro_txn();
  bind_integer(why, imp->get_tree, 1, job);
  bind_integer(why, imp->get_tree, 2, kind);
  while (sqlite3_step(imp->get_tree) == SQLITE_ROW) {
    std::string path = rip_column(imp->get_tree, 0);
    std::string hash = rip_column(imp->get_tree, 1);
    std::string type = rip_column(imp->get_tree, 2);
    long mode = sqlite3_column_int64(imp->get_tree, 3);
    long modified = sqlite3_column_int64(imp->get_tree, 4);
    bool deleted = sqlite3_column_int64(imp->get_tree, 5) != 0;
    out.emplace_back(std::move(path), std::move(type), std::move(hash), mode, modified, deleted);
  }
  imp->finish_stmt(why, imp->get_tree);
  end_txn();
  return out;
}

void Database::save_output(long job, int descriptor, const char *buffer, int size, double runtime) {
  const char *why = "Could not save job output";
  begin_rw_txn();
  bind_integer(why, imp->insert_log, 1, job);
  bind_integer(why, imp->insert_log, 2, descriptor);
  bind_double(why, imp->insert_log, 3, runtime);
  bind_string(why, imp->insert_log, 4, buffer, size);
  imp->single_step(why, imp->insert_log);
  end_txn();
}

std::string Database::get_output(long job, int descriptor) const {
  std::stringstream out;
  const char *why = "Could not read job output";
  begin_ro_txn();
  bind_integer(why, imp->get_log, 1, job);
  bind_integer(why, imp->get_log, 2, descriptor);
  while (sqlite3_step(imp->get_log) == SQLITE_ROW) {
    out.write(static_cast<const char *>(sqlite3_column_blob(imp->get_log, 0)),
              sqlite3_column_bytes(imp->get_log, 0));
  }
  imp->finish_stmt(why, imp->get_log);
  end_txn();
  return out.str();
}

void Database::replay_output(long job, const char *stdout, const char *stderr,
                             const char *runner_out, const char *runner_err) {
  const char *why = "Could not replay job output";
  begin_ro_txn();
  bind_integer(why, imp->replay_log, 1, job);
  while (sqlite3_step(imp->replay_log) == SQLITE_ROW) {
    int fd = sqlite3_column_int64(imp->replay_log, 0);
    const char *str = static_cast<const char *>(sqlite3_column_blob(imp->replay_log, 1));
    int len = sqlite3_column_bytes(imp->replay_log, 1);
    if (len) {
      if (fd == 1) {
        status_get_generic_stream(stdout) << std::string(str, len);
      } else if (fd == 2) {
        status_get_generic_stream(stderr) << std::string(str, len);
      } else if (fd == 3) {
        status_get_generic_stream(runner_out) << std::string(str, len);
      } else if (fd == 4) {
        status_get_generic_stream(runner_err) << std::string(str, len);
      }
    }
  }
  imp->finish_stmt(why, imp->replay_log);
  end_txn();
}

void Database::add_hash(const std::string &file, const std::string &type, const std::string &hash,
                        long mode) {
  const char *why = "Could not insert a hash";
  begin_rw_txn();
  bind_string(why, imp->insert_file, 1, hash);
  bind_string(why, imp->insert_file, 2, type);
  bind_integer(why, imp->insert_file, 3, mode);
  bind_string(why, imp->insert_file, 4, file);
  imp->single_step(why, imp->insert_file);
  bool file_row_changed = sqlite3_changes(imp->db) != 0;

  bind_integer(why, imp->claim_file, 1, imp->run_id);
  bind_string(why, imp->claim_file, 2, file);
  bind_string(why, imp->claim_file, 3, hash);
  bind_string(why, imp->claim_file, 4, type);
  bind_integer(why, imp->claim_file, 5, mode);
  imp->single_step(why, imp->claim_file);

  // We can skip the scan entirely when this row was already live (deleted=0) since the other
  // rows at that path would have been marked stale when this was originally added/updated.
  if (file_row_changed) {
    bind_string(why, imp->mark_stale_path_files, 1, file);
    bind_string(why, imp->mark_stale_path_files, 2, hash);
    bind_string(why, imp->mark_stale_path_files, 3, type);
    bind_integer(why, imp->mark_stale_path_files, 4, mode);
    imp->single_step(why, imp->mark_stale_path_files);
  }

  end_txn();
}

static std::vector<std::string> chop_null(const std::string &str) {
  std::vector<std::string> out;
  const char *tok = str.c_str();
  const char *end = tok + str.size();
  for (const char *scan = tok; scan != end; ++scan) {
    if (*scan == 0 && scan != tok) {
      out.emplace_back(tok, scan - tok);
      tok = scan + 1;
    }
  }
  return out;
}

std::string DBTime::as_string() const {
  char buf[100];
  struct tm tm;
  time_t time = t / 1000000000;
  localtime_r(&time, &tm);
  strftime(buf, sizeof(buf) - 10, "%Y-%m-%d %H:%M:%S", &tm);
  return buf;
}

JAST JobReflection::to_simple_json() const {
  JAST json(JSON_OBJECT);
  json.add("job", job);
  json.add("label", label.c_str());

  std::stringstream commandline_stream;
  for (const std::string &line : commandline) {
    commandline_stream << line << " ";
  }
  json.add("commandline", commandline_stream.str());

  json.add("starttime", starttime.as_int64());
  json.add("endtime", endtime.as_int64());
  json.add("wake_start", wake_start.as_int64());

  std::stringstream tags_stream;
  for (const auto &tag : tags) {
    tags_stream << "{<br>"
                << "  job: " << tag.job << ",<br>"
                << "  uri: " << tag.uri << ",<br>"
                << "  content: " << tag.content << "<br>},<br>";
  }
  json.add("tags", tags_stream.str());

  return json;
}

JAST JobReflection::to_structured_json() const {
  JAST json(JSON_OBJECT);
  json.add("job", job);
  json.add("label", label);
  json.add("directory", directory);

  JAST &commandline_json = json.add("commandline", JSON_ARRAY);
  for (const std::string &line : commandline) {
    commandline_json.add("", line);
  }

  JAST &environment_json = json.add("environment", JSON_ARRAY);
  for (const std::string &line : environment) {
    environment_json.add("", line);
  }

  json.add("stack", stack);
  json.add("stdin_file", stdin_file);
  json.add("starttime", starttime.as_int64());
  json.add("endtime", endtime.as_int64());
  json.add("wake_start", wake_start.as_int64());
  json.add("wake_cmdline", wake_cmdline);

  std::string out_stream;
  std::string err_stream;
  std::string runner_out_stream;
  std::string runner_err_stream;

  for (auto &write : std_writes) {
    switch (write.second) {
      case 1:  // stdout
        out_stream += write.first;
        break;
      case 2:  // stderr
        err_stream += write.first;
        break;
      case 3:  // runner_output
        runner_out_stream += write.first;
        break;
      case 4:  // runner_error
        runner_err_stream += write.first;
        break;
    }
  }

  json.add("stdout", out_stream);
  json.add("stderr", err_stream);
  json.add("runner_output", runner_out_stream);
  json.add("runner_error", runner_err_stream);

  JAST &usage_json = json.add("usage", JSON_OBJECT);
  usage_json.add("status", usage.status);
  usage_json.add("runtime", usage.runtime);
  usage_json.add("cputime", usage.cputime);
  usage_json.add("membytes", usage.membytes);
  usage_json.add("ibytes", usage.ibytes);
  usage_json.add("obytes", usage.obytes);
  // For JSON, represent runner_status as the string if error present, null if success
  if (runner_status.first) {
    usage_json.add("runner_status", runner_status.second);
  } else {
    usage_json.add("runner_status", JSON_NULLVAL);
  }

  JAST &visible_json = json.add("visible_files", JSON_ARRAY);
  for (const auto &visible_file : visible) {
    visible_json.add("", visible_file.path);
  }

  JAST &output_json = json.add("output_files", JSON_ARRAY);
  for (const auto &output : outputs) {
    output_json.add("", output.path);
  }

  JAST &tags_json = json.add("tags", JSON_ARRAY);
  for (const auto &tag : tags) {
    JAST &tag_json = tags_json.add("", JSON_OBJECT);
    tag_json.add("uri", tag.uri);
    tag_json.add("content", tag.content);
  }

  return json;
}

// TODO: Delete this and update --timeline to use to_structured_json()
JAST JobReflection::to_json() const {
  JAST json(JSON_OBJECT);
  json.add("job", job);
  json.add("label", label.c_str());
  json.add("directory", directory.c_str());

  std::stringstream commandline_stream;
  for (const std::string &line : commandline) {
    commandline_stream << line << " ";
  }
  json.add("commandline", commandline_stream.str());

  std::stringstream environment_stream;
  for (const std::string &line : environment) {
    environment_stream << line << " ";
  }
  json.add("environment", environment_stream.str());

  json.add("stack", stack.c_str());

  json.add("stdin_file", stdin_file.c_str());

  json.add("starttime", starttime.as_int64());
  json.add("endtime", endtime.as_int64());
  json.add("wake_start", wake_start.as_int64());

  json.add("wake_cmdline", wake_cmdline.c_str());

  std::string out_stream;
  std::string err_stream;
  for (auto &write : std_writes) {
    if (write.second == 1) {
      out_stream += write.first;
    }
    if (write.second == 2) {
      err_stream += write.first;
    }
  }

  json.add("stdout_payload", out_stream.c_str());
  json.add("stderr_payload", err_stream.c_str());

  std::stringstream usage_stream;
  usage_stream << "status: " << usage.status << "<br>"
               << "runtime: " << usage.runtime << "<br>"
               << "cputime: " << usage.cputime << "<br>"
               << "membytes: " << std::to_string(usage.membytes) << "<br>"
               << "ibytes: " << std::to_string(usage.ibytes) << "<br>"
               << "obytes: " << std::to_string(usage.obytes);
  json.add("usage", usage_stream.str());

  std::stringstream visible_stream;
  for (const auto &visible_file : visible) {
    visible_stream << visible_file.path << "<br>";
  }
  json.add("visible", visible_stream.str());

  std::stringstream outputs_stream;
  for (const auto &output : outputs) {
    outputs_stream << output.path << "<br>";
  }
  json.add("outputs", outputs_stream.str());

  std::stringstream tags_stream;
  for (const auto &tag : tags) {
    tags_stream << "{<br>"
                << "  job: " << tag.job << ",<br>"
                << "  uri: " << tag.uri << ",<br>"
                << "  content: " << tag.content << "<br>},<br>";
  }
  json.add("tags", tags_stream.str());

  return json;
}

JAST FileDependency::to_json() const {
  JAST json(JSON_OBJECT);
  json.add("writer", writer);
  json.add("reader", reader);
  return json;
}

static std::vector<std::pair<std::string, int>> get_interleaved_output_impl(const Database *db,
                                                                            long job_id) {
  std::vector<std::pair<std::string, int>> out;

  const char *why = "Could not get interleaved output";
  bind_integer(why, db->imp->get_interleaved_output, 1, job_id);
  while (sqlite3_step(db->imp->get_interleaved_output) == SQLITE_ROW) {
    out.emplace_back(rip_column(db->imp->get_interleaved_output, 0),
                     sqlite3_column_int(db->imp->get_interleaved_output, 1));
  }
  db->imp->finish_stmt(why, db->imp->get_interleaved_output);

  return out;
}

static JobReflection find_one(const Database *db, sqlite3_stmt *query) {
  const char *why = "Could not describe job";
  JobReflection desc;
  // grab flat values
  desc.job = sqlite3_column_int64(query, 0);
  desc.label = rip_column(query, 1);
  desc.directory = rip_column(query, 2);
  desc.commandline = chop_null(rip_column(query, 3));
  desc.environment = chop_null(rip_column(query, 4));
  desc.stack = rip_column(query, 5);
  desc.stdin_file = rip_column(query, 6);
  desc.starttime = DBTime(sqlite3_column_int64(query, 7));
  desc.endtime = DBTime(sqlite3_column_int64(query, 8));
  desc.wake_start = DBTime(sqlite3_column_int64(query, 9));
  desc.wake_cmdline = rip_column(query, 10);
  desc.usage.status = sqlite3_column_int64(query, 11);
  desc.usage.runtime = sqlite3_column_double(query, 12);
  desc.usage.cputime = sqlite3_column_double(query, 13);
  desc.usage.membytes = sqlite3_column_int64(query, 14);
  desc.usage.ibytes = sqlite3_column_int64(query, 15);
  desc.usage.obytes = sqlite3_column_int64(query, 16);

  int runner_status_type = sqlite3_column_type(query, 17);
  if (runner_status_type == SQLITE_NULL) {
    // NULL in database - return false to indicate success (no error)
    desc.runner_status = {false, ""};
  } else {
    // Non-NULL value (including empty string) - return true with the actual status message
    desc.runner_status = {true, rip_column(query, 17)};
  }

  if (desc.stdin_file.empty()) desc.stdin_file = "/dev/null";

  desc.std_writes = get_interleaved_output_impl(db, desc.job);

  // visible
  bind_integer(why, db->imp->get_tree, 1, desc.job);
  bind_integer(why, db->imp->get_tree, 2, VISIBLE);
  while (sqlite3_step(db->imp->get_tree) == SQLITE_ROW) {
    std::string path = rip_column(db->imp->get_tree, 0);
    std::string hash = rip_column(db->imp->get_tree, 1);
    std::string type = rip_column(db->imp->get_tree, 2);
    long mode = sqlite3_column_int64(db->imp->get_tree, 3);
    long modified = sqlite3_column_int64(db->imp->get_tree, 4);
    desc.visible.emplace_back(std::move(path), std::move(type), std::move(hash), mode, modified);
  }
  db->imp->finish_stmt(why, db->imp->get_tree);
  // tags
  bind_integer(why, db->imp->get_tags, 1, desc.job);
  while (sqlite3_step(db->imp->get_tags) == SQLITE_ROW)
    desc.tags.emplace_back(sqlite3_column_int64(db->imp->get_tags, 0),
                           rip_column(db->imp->get_tags, 1), rip_column(db->imp->get_tags, 2));
  db->imp->finish_stmt(why, db->imp->get_tags);

  // outputs
  bind_integer(why, db->imp->get_tree, 1, desc.job);
  bind_integer(why, db->imp->get_tree, 2, OUTPUT);
  while (sqlite3_step(db->imp->get_tree) == SQLITE_ROW) {
    std::string path = rip_column(db->imp->get_tree, 0);
    std::string hash = rip_column(db->imp->get_tree, 1);
    std::string type = rip_column(db->imp->get_tree, 2);
    long mode = sqlite3_column_int64(db->imp->get_tree, 3);
    long modified = sqlite3_column_int64(db->imp->get_tree, 4);
    desc.outputs.emplace_back(std::move(path), std::move(type), std::move(hash), mode, modified);
  }
  db->imp->finish_stmt(why, db->imp->get_tree);

  return desc;
}

static std::vector<JobReflection> find_all(const Database *db, sqlite3_stmt *query) {
  const char *why = "Could not explain file";
  std::vector<JobReflection> out;

  while (sqlite3_step(query) == SQLITE_ROW) out.emplace_back(find_one(db, query));
  db->imp->finish_stmt(why, query);

  return out;
}

std::vector<std::string> Database::get_outputs() const {
  const char *why = "Could not get outputs";
  std::vector<std::string> out;

  begin_ro_txn();
  while (sqlite3_step(imp->get_output_files) == SQLITE_ROW) {
    out.emplace_back(rip_column(imp->get_output_files, 0));
  }
  imp->finish_stmt(why, imp->get_output_files);
  while (sqlite3_step(imp->get_unhashed_file_paths) == SQLITE_ROW) {
    out.emplace_back(rip_column(imp->get_unhashed_file_paths, 0));
  }
  imp->finish_stmt(why, imp->get_unhashed_file_paths);
  end_txn();

  return out;
}

Database::RemovalManifest Database::remove_blobs(
    cas::Cas *cas, const std::unordered_set<std::string> &paths,
    const std::unordered_set<std::string> &exclude_paths, bool recursive) {
  RemovalManifest result;

  if (paths.empty()) {
    return result;
  }

  // Query SQLite's parameter limit once at the start.  `SQLITE_MAX_VARIABLE_NUMBER` would provide
  // a constant based on the SQLite version, but it theoretically could have been lowered.
  const size_t max_params = sqlite3_limit(imp->db, SQLITE_LIMIT_VARIABLE_NUMBER, -1);

  // Begin exclusive transaction to prevent concurrent builds from referencing files we're in the
  // middle of deleting.
  begin_rw_txn();

  // First stage: Get all requested paths that exist in the database.  A path is skipped (like an
  // excluded source) rather than removed if it's claimed via run_files by another active run --
  // e.g. a file some other concurrent wake process wrote and is still relying on being present.
  const char *why_paths = "Could not get paths to remove";
  auto paths_iter = paths.begin();
  for (size_t batch_start = 0; batch_start < paths.size(); batch_start += max_params) {
    size_t batch_size = std::min(max_params, paths.size() - batch_start);

    std::string input_placeholders = "?";
    for (size_t i = 1; i < batch_size; ++i) {
      input_placeholders += ", ?";
    }

    // For multi-wake safety, a file is also excluded from removal if it is itself claimed via
    // run_files by another active run (except for the current run, to allow prim usage with
    // Paths that are going out of scope).
    std::string paths_query =
        "select distinct f.path, f.type, exists ("
        "   select 1 from run_files rf"
        "   join runs r on rf.run_id = r.run_id"
        "   where rf.file_id = f.file_id"
        "   and r.end_time is null"
        "   and r.run_id != ?"
        " ) as active_elsewhere"
        " from files f where f.path in (" +
        input_placeholders + ") and f.deleted = 0";
    sqlite3_stmt *paths_stmt = nullptr;
    int ret = sqlite3_prepare_v2(imp->db, paths_query.c_str(), -1, &paths_stmt, 0);
    if (ret != SQLITE_OK) {
      std::cerr << why_paths << "; sqlite3_prepare_v2: " << imp->errmsg() << std::endl;
      end_txn();
      return {};
    }
    bind_integer(why_paths, paths_stmt, 1, imp->run_id);
    for (size_t i = 1; i <= batch_size; ++i) {
      bind_string(why_paths, paths_stmt, i + 1, *paths_iter);
      ++paths_iter;
    }

    while (sqlite3_step(paths_stmt) == SQLITE_ROW) {
      std::string path = rip_column(paths_stmt, 0);
      std::string type = rip_column(paths_stmt, 1);
      bool active_elsewhere = sqlite3_column_int64(paths_stmt, 2) != 0;

      if (exclude_paths.count(path) || active_elsewhere) {
        result.skipped_paths.emplace_back(path);
      } else if (type == "directory") {
        if (recursive) {
          result.directories.emplace_back(path);
        } else {
          std::cerr << "wake --rm: skipping directory: '" << path << "'" << std::endl;
          result.skipped_paths.emplace_back(path);
        }
      } else {
        result.files.emplace_back(path);
      }
    }

    imp->finish_stmt(why_paths, paths_stmt);
    sqlite3_finalize(paths_stmt);
  }

  // If recursive (i.e. directories were marked for further processing), query for
  // all files with paths that start with any of those directories' paths.
  const char *why_dirs = "Could not get directory children";
  if (!result.directories.empty()) {
    // `result.directories` will grow over the course of this loop, but we only care about the
    // original contents -- the new elements are just implicit descendents being made explicit.
    size_t original_directory_size = result.directories.size();
    for (size_t batch_start = 0; batch_start < original_directory_size; batch_start += max_params) {
      size_t batch_size = std::min(max_params, original_directory_size - batch_start);

      std::string dir_input_placeholders = "?";
      for (size_t i = 1; i < batch_size; ++i) {
        dir_input_placeholders += ", ?";
      }

      // Build a query to find all descendants of the directories.
      std::string dir_children_prefix_test = "(f.path like ? || '/%')";
      std::string dir_children_query =
          "select distinct f.path, f.type, exists ("
          "   select 1 from run_files rf"
          "   join runs r on rf.run_id = r.run_id"
          "   where rf.file_id = f.file_id"
          "   and r.end_time is null"
          "   and r.run_id != ?"
          " ) as active_elsewhere"
          " from files f where f.deleted = 0 and (" +
          dir_children_prefix_test;
      for (size_t i = 1; i < batch_size; ++i) {
        dir_children_query += " or " + dir_children_prefix_test;
      }
      // The exact order of the descendants isn't critical, so long as the parent/child
      // relationships are predictable.  Thus, the length is used for a faster sort --
      // a child necessarily has a longer path than its parent, no matter where it might
      // fall alphabetically among "cousins".
      dir_children_query += ") order by length(f.path)";

      sqlite3_stmt *dir_stmt = nullptr;
      int ret = sqlite3_prepare_v2(imp->db, dir_children_query.c_str(), -1, &dir_stmt, 0);
      if (ret != SQLITE_OK) {
        std::cerr << why_dirs << "; sqlite3_prepare_v2: " << imp->errmsg() << std::endl;
        end_txn();
        return {};
      }
      bind_integer(why_dirs, dir_stmt, 1, imp->run_id);
      for (size_t i = 0; i < batch_size; ++i) {
        bind_string(why_dirs, dir_stmt, i + 2, result.directories[batch_start + i]);
      }

      while (sqlite3_step(dir_stmt) == SQLITE_ROW) {
        std::string child_path = rip_column(dir_stmt, 0);
        std::string child_type = rip_column(dir_stmt, 1);
        bool active_elsewhere = sqlite3_column_int64(dir_stmt, 2) != 0;

        // Note: This currently only checks exact path matches, not ancestor directories:
        // if "foo/bar" is excluded, "foo/bar/baz.txt" will *not* be automatically excluded.
        // This is acceptable for now since the only current use case (excluding source files
        // given in runtime.sources) only populates exclude_paths with files, not directories.
        if (exclude_paths.count(child_path) || active_elsewhere) {
          result.skipped_paths.emplace_back(child_path);
        } else if (child_type == "directory") {
          // The prefix match (LIKE 'dir/%') naturally handles arbitrary nesting depth;
          // e.g., 'a/' matches both 'a/b.txt' and 'a/subdir/c.txt'.
          result.directories.emplace_back(child_path);
        } else {
          result.files.emplace_back(child_path);
        }
      }

      imp->finish_stmt(why_dirs, dir_stmt);
      sqlite3_finalize(dir_stmt);
    }
  }

  if (result.files.empty()) {
    end_txn();
    return result;
  }

  // Second stage: Find hashes whose CAS blobs can be safely deleted.
  // Only delete a blob if ALL files with that hash are being removed.
  std::vector<std::string> blobs_to_delete;
  const char *why_hashes = "Could not get blob hashes for paths";
  for (size_t batch_start = 0; batch_start < result.files.size(); batch_start += max_params) {
    size_t batch_size = std::min(max_params - 1, result.files.size() - batch_start);

    std::string hashes_input_placeholders = "(?)";
    for (size_t i = 1; i < batch_size; ++i) {
      hashes_input_placeholders += ", (?)";
    }
    std::string hashes_query =
        // Use a CTE to define the removal list once for both select operations.
        "with paths_to_remove(path) as (values " + hashes_input_placeholders +
        ")"
        " select distinct f1.hash from files f1"
        " where f1.path in paths_to_remove"
        " and f1.deleted = 0"
        // Only include hashes where *all* files with that hash are in our removal list
        // (i.e., exclude hashes that are shared with files we're *not* removing).
        " and not exists ("
        "   select 1 from files f2"
        "   where f2.hash = f1.hash"
        "   and f2.path not in paths_to_remove"
        "   and f2.deleted = 0"
        " )"
        // For multi-wake safety, also exclude hashes currently in use by active runs
        // (except for the current run, to allow prim usage with Paths that are going out of scope).
        " and not exists ("
        "   select 1 from run_files rf"
        "   join runs r on rf.run_id = r.run_id"
        "   join files f2 on rf.file_id = f2.file_id"
        "   where f2.hash = f1.hash"
        "   and r.end_time is null"
        "   and r.run_id != ?"
        " )";

    sqlite3_stmt *hashes_stmt = nullptr;
    int ret = sqlite3_prepare_v2(imp->db, hashes_query.c_str(), -1, &hashes_stmt, 0);
    if (ret != SQLITE_OK) {
      std::cerr << why_hashes << "; sqlite3_prepare_v2: " << imp->errmsg() << std::endl;
      end_txn();
      return result;
    }
    for (size_t i = 0; i < batch_size; ++i) {
      bind_string(why_hashes, hashes_stmt, i + 1, result.files[batch_start + i]);
    }
    // Bind the current run_id to exclude it from the multi-wake safety check.
    bind_integer(why_hashes, hashes_stmt, batch_size + 1, imp->run_id);

    while (sqlite3_step(hashes_stmt) == SQLITE_ROW) {
      std::string hash = rip_column(hashes_stmt, 0);
      blobs_to_delete.emplace_back(hash);
    }

    imp->finish_stmt(why_hashes, hashes_stmt);
    sqlite3_finalize(hashes_stmt);
  }

  // Third stage: Remove the resulting blobs from the CAS (if any need deletion).
  for (const auto &hash : blobs_to_delete) {
    // Parse and remove the CAS blob if CAS is available.
    if (cas) {
      auto hash_result = cas::ContentHash::from_hex(hash);
      if (hash_result) {
        auto remove_error = cas->remove_blob(*hash_result);
        if (!remove_error) {
          // Store hash for later batch database marking, if it was actually removed.
          // If it wasn't this time, it likely was already handled in a previous iteration of this
          // loop; either way, we don't have to visit this (twice) when updating the DB metadata.
          result.deleted_blobs.push_back(hash);
        }
      }
    } else {
      // If there's no CAS, we still need to mark the hash for deletion in the database.
      // This won't benefit from each element in the vector being unique, but some duplication
      // here shouldn't cause any significant overhead.
      result.deleted_blobs.push_back(hash);
    }
  }

  // Combine directories and paths into a single vector for easier batching.
  std::vector<std::string> all_paths_to_mark;
  all_paths_to_mark.reserve(result.directories.size() + result.files.size());
  all_paths_to_mark.insert(all_paths_to_mark.end(), result.directories.begin(),
                           result.directories.end());
  all_paths_to_mark.insert(all_paths_to_mark.end(), result.files.begin(), result.files.end());

  // Mark all requested files as deleted in the database, even if their CAS blobs weren't removed
  // (e.g., because they're shared with other files).  This *could* be implemented as a pre-prepared
  // query by performing the `update` within the vector iteration, but we've seen repeated queries
  // like that cause measurable overhead in the past.
  const char *why_mark = "Could not mark files as deleted";
  for (size_t batch_start = 0; batch_start < all_paths_to_mark.size(); batch_start += max_params) {
    size_t batch_size = std::min(max_params, all_paths_to_mark.size() - batch_start);

    std::string mark_input_placeholders = "?";
    for (size_t i = 1; i < batch_size; ++i) {
      mark_input_placeholders += ", ?";
    }
    std::string mark_query =
        "update files set deleted=1 where path in (" + mark_input_placeholders + ")";
    sqlite3_stmt *mark_stmt = nullptr;
    int ret = sqlite3_prepare_v2(imp->db, mark_query.c_str(), -1, &mark_stmt, 0);
    if (ret != SQLITE_OK) {
      // This is a bad place to error.  We can't roll back since we've already unlinked the CAS
      // files, but we can't realistically recover since it was the same database update we'd need
      // to make in order to rectify the database which caused the error in the first place.
      // The best thing to do is to tell the user to run a (slower) command to check the DB and CAS
      // against each other and fix any inconsistencies.
      // TODO: Write that command and update this.  It'll likely be a manually-triggered deep GC.
      std::cerr << why_mark << "; sqlite3_prepare_v2: " << imp->errmsg() << std::endl
                << "The wake.db is likely corrupted." << std::endl;

      end_txn();
      return result;
    }
    for (size_t i = 0; i < batch_size; ++i) {
      bind_string(why_mark, mark_stmt, i + 1, all_paths_to_mark[batch_start + i]);
    }

    imp->single_step(why_mark, mark_stmt);
    sqlite3_finalize(mark_stmt);
  }

  // Release the database lock now that both the CAS and the DB have been updated.
  end_txn();

  return result;
}

// prim "rm_generated" : Bool -> List String -> Result Unit String
// Remove generated files from workspace, excluding source files.
static PRIMTYPE(type_rm_generated) {
  TypeVar list_string;
  Data::typeList.clone(list_string);
  list_string[0].unify(Data::typeString);

  TypeVar result;
  Data::typeResult.clone(result);
  result[0].unify(Data::typeUnit);
  result[1].unify(Data::typeString);

  return args.size() == 2 && args[0]->unify(Data::typeBoolean) && args[1]->unify(list_string) &&
         out->unify(result);
}

static PRIMFN(prim_rm_generated) {
  auto *ctx = static_cast<std::pair<Database *, CASContext *> *>(data);
  EXPECT(2);
  RECORD(bool_rec, 0);
  RECORD(path_list, 1);

  // Extract recursive flag (True = members[0], False = members[1])
  bool recursive = bool_rec->cons == &Boolean->members[0];

  // Extract the list of paths
  std::unordered_set<std::string> paths;
  for (Record *node = path_list; node->cons == &List->members[1];
       node = static_cast<Record *>(node->at(1)->coerce<HeapObject>())) {
    HeapObject *head = node->at(0)->coerce<HeapObject>();
    REQUIRE(typeid(*head) == typeid(String));
    paths.insert(static_cast<String *>(head)->as_str());
  }

  // Build exclusion set from source files; it makes little sense to remove them within wakelang.
  std::unordered_set<std::string> exclude_paths;
  if (runtime.sources) {
    for (size_t i = 0; i < runtime.sources->size(); ++i) {
      String *s = runtime.sources->at(i)->coerce<String>();
      if (s) {
        exclude_paths.insert(s->as_str());
      }
    }
  }

  // Remove files from database and CAS within a single transaction.
  cas::Cas *cas = ctx->second ? ctx->second->get_store() : nullptr;
  Database::RemovalManifest manifest =
      ctx->first->remove_blobs(cas, paths, exclude_paths, recursive);

  // Unlink files and directories (in reverse order, deepest first) from the workspace.
  // Attempt every removal even after a failure, and report only the first error found.
  std::string error_msg;
  for (const auto &file : manifest.files) {
    if (unlink(file.c_str()) != 0 && errno != ENOENT && error_msg.empty()) {
      error_msg = "Failed to remove file '" + file + "': " + strerror(errno);
    }
  }
  for (auto it = manifest.directories.rbegin(); it != manifest.directories.rend(); ++it) {
    if (rmdir(it->c_str()) != 0 && errno != ENOENT && error_msg.empty()) {
      error_msg = "Failed to remove directory '" + *it + "': " + strerror(errno);
    }
  }

  if (error_msg.empty()) {
    // Return success
    runtime.heap.reserve(reserve_result() + reserve_unit());
    RETURN(claim_result(runtime.heap, true, claim_unit(runtime.heap)));
  } else {
    // Return failure
    runtime.heap.reserve(reserve_result() + String::reserve(error_msg.size()));
    RETURN(claim_result(runtime.heap, false, String::claim(runtime.heap, error_msg)));
  }
}

static PRIMTYPE(type_current_run_id) { return args.empty() && out->unify(Data::typeInteger); }

static PRIMFN(prim_current_run_id) {
  auto *db = static_cast<Database *>(data);
  EXPECT(0);
  MPZ result(db->current_run_id());
  RETURN(Integer::alloc(runtime.heap, result));
}

static std::vector<FileDependency> get_all_file_dependencies_impl(const Database *db,
                                                                  sqlite3_stmt *query) {
  const char *why = "Could not get file dependencies";
  std::vector<FileDependency> out;

  while (sqlite3_step(query) == SQLITE_ROW) {
    FileDependency dep;
    dep.writer = sqlite3_column_int64(query, 0);
    dep.reader = sqlite3_column_int64(query, 1);
    out.emplace_back(dep);
  }
  db->imp->finish_stmt(why, query);

  return out;
}

std::string collapse_or(const std::vector<std::string> &ors) {
  if (ors.empty()) {
    return "";
  }

  if (ors.size() == 1) {
    return ors.front();
  }

  std::string out = "(";

  for (std::vector<std::string>::size_type i = 0; i < ors.size() - 1; i++) {
    out += ors[i] + " OR ";
  }

  out += ors.back() + ")";

  return out;
}

std::string collapse_and(const std::vector<std::vector<std::string>> &ands, int nest) {
  if (ands.empty()) {
    return "";
  }

  if (ands.size() == 1) {
    return collapse_or(ands.front());
  }

  std::string out = "";

  std::string indent = "";
  for (int i = 0; i < nest; i++) {
    indent += "    ";
  }
  std::string query_indent = indent + "    ";

  for (std::vector<std::vector<std::string>>::size_type i = 0; i < ands.size() - 1; i++) {
    out += collapse_or(ands[i]) + "\n" + indent + "AND\n" + query_indent;
  }

  out += collapse_or(ands.back());

  return out;
}

static std::string build_matching_id_query(MatchingQueryFilters filters) {
  std::string input_file_join = "";
  if (!filters.input_file_filters.empty()) {
    filters.input_file_filters.push_back({"access = 0"});
    std::string conds = collapse_and(filters.input_file_filters, 3);
    input_file_join =
        "        INNER JOIN (\n"
        "            SELECT filetree.job_id FROM filetree\n"
        "            INNER JOIN files\n"
        "            ON filetree.file_id=files.file_id\n"
        "            WHERE\n"
        "                " +
        conds + "\n" + "        ) ft_input ON core.job_id = ft_input.job_id\n";
  }

  std::string output_file_join = "";
  if (!filters.output_file_filters.empty()) {
    filters.output_file_filters.push_back({"access = 2"});
    std::string conds = collapse_and(filters.output_file_filters, 3);
    output_file_join =
        "        INNER JOIN (\n"
        "            SELECT filetree.job_id FROM filetree\n"
        "            INNER JOIN files\n"
        "            ON filetree.file_id=files.file_id\n"
        "            WHERE\n"
        "                " +
        conds + "\n" + "        ) ft_output ON core.job_id = ft_output.job_id\n";
  }

  // Build the core table based on what features the filters need.
  // Performance optimization: skip expensive GROUP BY + tag concatenation if not needed.
  std::string core_table;

  if (filters.needs_tag_concat) {
    // Full query with GROUP BY for tag concatenation (needed for LIKE queries on tags)
    core_table = R"delim(        (
            SELECT
                j.job_id,
                j.label,
                j.run_id,
                j.starttime,
                j.endtime,
                j.stat_id,
                j.commandline,
                j.runner_status,
                s.status,
                s.runtime,
                '<d>' || group_concat(t.tag, '<d>') || '<d>' tags
            FROM jobs j
            LEFT JOIN (
                SELECT stat_id, status, runtime FROM stats
            ) s
            ON j.stat_id=s.stat_id
            LEFT JOIN (
                SELECT job_id, uri || '=' || content tag FROM tags
            ) t
            ON j.job_id = t.job_id
            GROUP BY
                j.job_id
        ) core
)delim";
  } else {
    // Simplified query without tag concatenation (much faster!)
    core_table = R"delim(        (
            SELECT
                j.job_id,
                j.label,
                j.run_id,
                j.starttime,
                j.endtime,
                j.stat_id,
                j.commandline,
                j.runner_status,
                s.status,
                s.runtime
            FROM jobs j
            LEFT JOIN (
                SELECT stat_id, status, runtime FROM stats
            ) s
            ON j.stat_id=s.stat_id
        ) core
)delim";
  }

  std::string subtable = core_table + input_file_join + output_file_join;

  // This query selects from the subtable, applies the requested filters,
  // and returns matching job_ids.
  std::string id_query =
      "    SELECT core.job_id\n"
      "    FROM\n" +
      subtable;

  if (!filters.core_filters.empty()) {
    id_query +=
        "\n"
        "    WHERE\n"
        "        " +
        collapse_and(filters.core_filters, 1);
  }

  return id_query;
}

std::vector<JobReflection> Database::matching(MatchingQueryFilters filters) {
  auto id_query = build_matching_id_query(std::move(filters));

  // Adapts the id_query to match the columns needed to create a JobReflection
  std::string query =
      "SELECT j.job_id, j.label, j.directory, j.commandline, j.environment, j.stack, j.stdin, "
      "j.starttime, j.endtime, r.time, r.cmdline, s.status, s.runtime, s.cputime, "
      "s.membytes, s.ibytes, s.obytes, j.runner_status\n"
      "FROM jobs j\n"
      "LEFT JOIN stats s\n"
      "ON j.stat_id=s.stat_id\n"
      "LEFT JOIN runs r\n"
      "ON j.run_id=r.run_id\n"
      "WHERE j.job_id IN (\n" +
      id_query +
      "\n)\n"
      "ORDER BY j.job_id";

  sqlite3_stmt *stmt;
  if (sqlite3_prepare_v2(imp->db, query.c_str(), -1, &stmt, 0) != SQLITE_OK) {
    std::string out = std::string("sqlite3_prepare_v2 (dyn matching): ") + imp->errmsg();
    std::cerr << out << std::endl;
    sqlite3_finalize(stmt);
    return {};
  }

  begin_ro_txn();
  auto out = find_all(this, stmt);
  end_txn();

  sqlite3_finalize(stmt);
  return out;
}

std::vector<OpenRunJobReflection> Database::matching_open_runs(MatchingQueryFilters filters) {
  auto id_query = build_matching_id_query(std::move(filters));

  auto query = R"(
    SELECT rj.run_id, j.job_id, j.label, j.starttime
    FROM run_jobs rj
    JOIN jobs j ON rj.job_id = j.job_id
    JOIN runs r on rj.run_id = r.run_id
    WHERE r.end_time IS NULL and j.stat_id IS NULL and j.job_id IN (
  )" + id_query +
               R"()
    ORDER BY rj.run_id, j.starttime, j.job_id;
  )";

  sqlite3_stmt *stmt;
  if (sqlite3_prepare_v2(imp->db, query.c_str(), -1, &stmt, 0) != SQLITE_OK) {
    std::string out = std::string("sqlite3_prepare_v2 (dyn ps): ") + imp->errmsg();
    std::cerr << out << std::endl;
    sqlite3_finalize(stmt);
    return {};
  }

  std::vector<OpenRunJobReflection> out;
  begin_ro_txn();
  while (sqlite3_step(stmt) == SQLITE_ROW) {
    auto run_id = sqlite3_column_int(stmt, 0);
    auto job_id = sqlite3_column_int64(stmt, 1);
    auto label = rip_column(stmt, 2);
    auto starttime = sqlite3_column_int64(stmt, 3);
    out.emplace_back(OpenRunJobReflection{run_id, job_id, std::move(label), starttime});
  }
  sqlite3_finalize(stmt);
  end_txn();

  return out;
}

std::vector<HistoryJobReflection> Database::matching_history_jobs(MatchingQueryFilters filters,
                                                                  const std::vector<int> &run_ids,
                                                                  bool executed_only) {
  auto id_query = build_matching_id_query(std::move(filters));

  // Restrict to specific runs when requested (e.g. --run-id or --last*).
  // Empty run_ids means all runs (e.g. --history -v or --history --failed).
  std::string run_filter;
  if (!run_ids.empty()) {
    run_filter = executed_only ? " AND j.run_id IN (" : " AND rj.run_id IN (";
    for (size_t i = 0; i < run_ids.size(); ++i) {
      if (i > 0) run_filter += ',';
      run_filter += std::to_string(run_ids[i]);
    }
    run_filter += ")";
  }

  std::string query;
  if (executed_only) {
    // Query jobs directly by j.run_id to skip run_jobs and avoid duplicating cached hits across
    // runs.
    query =
        "SELECT j.run_id, j.job_id, j.label, j.starttime, j.endtime,\n"
        "       0, j.stat_id IS NOT NULL, COALESCE(s.status, 0), j.runner_status IS NOT NULL\n"
        "FROM jobs j\n"
        "LEFT JOIN stats s ON j.stat_id = s.stat_id\n"
        "WHERE j.job_id IN (\n" +
        id_query + "\n)" + run_filter + "\nORDER BY j.run_id, j.starttime, j.job_id;";
  } else {
    // Join run_jobs so cached jobs reused by a run appear under rj.run_id (cached = j.run_id !=
    // rj.run_id). Sort cached hits before executed jobs, then by starttime and job_id, so
    // truncating to the last N jobs keeps newly executed jobs visible at the bottom.
    query =
        "SELECT rj.run_id, j.job_id, j.label, j.starttime, j.endtime,\n"
        "       (j.run_id != rj.run_id), j.stat_id IS NOT NULL, COALESCE(s.status, 0),\n"
        "       j.runner_status IS NOT NULL\n"
        "FROM run_jobs rj\n"
        "JOIN jobs j ON rj.job_id = j.job_id\n"
        "LEFT JOIN stats s ON j.stat_id = s.stat_id\n"
        "WHERE j.job_id IN (\n" +
        id_query + "\n)" + run_filter +
        "\nORDER BY rj.run_id, (j.run_id == rj.run_id), j.starttime, j.job_id;";
  }

  sqlite3_stmt *stmt = nullptr;
  if (sqlite3_prepare_v2(imp->db, query.c_str(), -1, &stmt, 0) != SQLITE_OK) {
    std::string out = std::string("sqlite3_prepare_v2 (dyn history): ") + sqlite3_errmsg(imp->db);
    std::cerr << out << std::endl;
    sqlite3_finalize(stmt);
    return {};
  }

  std::vector<HistoryJobReflection> out;
  begin_ro_txn();
  while (sqlite3_step(stmt) == SQLITE_ROW) {
    auto run_id = sqlite3_column_int(stmt, 0);
    auto job_id = sqlite3_column_int64(stmt, 1);
    auto label = rip_column(stmt, 2);
    auto starttime = sqlite3_column_int64(stmt, 3);
    auto endtime = sqlite3_column_int64(stmt, 4);
    bool cached = sqlite3_column_int(stmt, 5) != 0;
    bool finished = sqlite3_column_int(stmt, 6) != 0;
    int status = sqlite3_column_int(stmt, 7);
    bool runner_failed = sqlite3_column_int(stmt, 8) != 0;
    out.emplace_back(HistoryJobReflection{run_id, job_id, std::move(label), starttime, endtime,
                                          cached, finished, status, runner_failed});
  }
  sqlite3_finalize(stmt);
  end_txn();

  return out;
}

void Database::set_runner_status(long job_id) {
  const char *why = "Could not set runner status";
  begin_rw_txn();
  // Explicitly bind NULL (successful runner case)
  int ret = sqlite3_bind_null(imp->set_runner_status, 1);
  if (ret != SQLITE_OK) {
    std::cerr << why << "; sqlite3_bind_null(1): "
              << sqlite3_errmsg(sqlite3_db_handle(imp->set_runner_status)) << std::endl;
    exit(1);
  }
  bind_integer(why, imp->set_runner_status, 2, job_id);
  imp->single_step(why, imp->set_runner_status);
  end_txn();
}

void Database::set_runner_status(long job_id, const std::string &status_message) {
  const char *why = "Could not set runner status";
  begin_rw_txn();
  bind_string(why, imp->set_runner_status, 1, status_message);
  bind_integer(why, imp->set_runner_status, 2, job_id);
  imp->single_step(why, imp->set_runner_status);
  end_txn();
}

std::pair<bool, std::string> Database::get_runner_status(long job_id) {
  const char *why = "Could not get runner status";
  begin_ro_txn();
  bind_integer(why, imp->get_runner_status, 1, job_id);
  std::pair<bool, std::string> status{false, ""};
  if (sqlite3_step(imp->get_runner_status) == SQLITE_ROW) {
    if (SQLITE_NULL == sqlite3_column_type(imp->get_runner_status, 0)) {
      // NULL in database - return false to indicate success (no error)
      status = {false, ""};
    } else {
      // Non-NULL value (including empty string) - return true with the actual status message
      status = {true, rip_column(imp->get_runner_status, 0)};
    }
  }
  imp->finish_stmt(why, imp->get_runner_status);
  end_txn();
  return status;
}

std::vector<JobEdge> Database::get_edges() {
  std::vector<JobEdge> out;
  begin_ro_txn();
  while (sqlite3_step(imp->get_edges) == SQLITE_ROW) {
    out.emplace_back(sqlite3_column_int64(imp->get_edges, 0),
                     sqlite3_column_int64(imp->get_edges, 1));
  }
  imp->finish_stmt("Could not retrieve edges", imp->get_edges);
  end_txn();
  return out;
}

std::vector<JobTag> Database::get_tags() {
  std::vector<JobTag> out;
  begin_ro_txn();
  while (sqlite3_step(imp->get_all_tags) == SQLITE_ROW) {
    out.emplace_back(sqlite3_column_int64(imp->get_all_tags, 0), rip_column(imp->get_all_tags, 1),
                     rip_column(imp->get_all_tags, 2));
  }
  imp->finish_stmt("Could not retrieve tags", imp->get_all_tags);
  end_txn();
  return out;
}

std::vector<RunReflection> Database::get_runs() const {
  std::vector<RunReflection> out;
  begin_ro_txn();
  while (sqlite3_step(imp->get_all_runs) == SQLITE_ROW) {
    RunReflection run;
    run.id = sqlite3_column_int(imp->get_all_runs, 0);
    run.start_time = DBTime(sqlite3_column_int64(imp->get_all_runs, 1));
    if (sqlite3_column_type(imp->get_all_runs, 2) == SQLITE_NULL) {
      run.end_time = std::nullopt;
    } else {
      run.end_time = sqlite3_column_int64(imp->get_all_runs, 2);
    }
    run.cmdline = rip_column(imp->get_all_runs, 3);
    out.emplace_back(run);
  }
  imp->finish_stmt("Could not retrieve runs", imp->get_all_runs);
  end_txn();
  return out;
}

void Database::start_job(long job, int64_t starttime) {
  const char *why = "Could not record job start time";
  begin_rw_txn();
  bind_integer(why, imp->set_starttime, 1, starttime);
  bind_integer(why, imp->set_starttime, 2, job);
  imp->single_step(why, imp->set_starttime);
  end_txn();
  imp->unfinished_current_run_jobs.insert(job);
}

void Database::start_job(long job, int64_t starttime, pid_t pid) {
  const char *why = "Could not record job start time";
  begin_rw_txn();
  bind_integer(why, imp->set_starttime, 1, starttime);
  bind_integer(why, imp->set_starttime, 2, job);
  imp->single_step(why, imp->set_starttime);
  why = "Could not record live job pid";
  bind_integer(why, imp->insert_live_job, 1, job);
  bind_integer(why, imp->insert_live_job, 2, imp->run_id);
  bind_integer(why, imp->insert_live_job, 3, pid);
  imp->single_step(why, imp->insert_live_job);
  end_txn();
  imp->unfinished_current_run_jobs.insert(job);
}

std::optional<LiveJobInfo> Database::get_live_job(long job_id) const {
  const char *why = "Could not query live job";
  begin_ro_txn();
  bind_integer(why, imp->get_live_job, 1, job_id);
  std::optional<LiveJobInfo> out;
  if (sqlite3_step(imp->get_live_job) == SQLITE_ROW) {
    out = LiveJobInfo{static_cast<pid_t>(sqlite3_column_int64(imp->get_live_job, 0)),
                      sqlite3_column_int64(imp->get_live_job, 1), rip_column(imp->get_live_job, 2)};
  }
  imp->finish_stmt(why, imp->get_live_job);
  end_txn();
  return out;
}

bool Database::is_live_run(long run_id) const {
  for (const auto &run : get_runs()) {
    if (run.id == run_id) return !run.end_time && RunLockProbe::is_live(run_id);
  }
  return false;
}

std::vector<std::pair<std::string, int>> Database::get_interleaved_output(long job_id) const {
  begin_ro_txn();
  auto out = get_interleaved_output_impl(this, job_id);
  end_txn();
  return out;
}

std::vector<FileDependency> Database::get_file_dependencies() const {
  begin_ro_txn();
  auto out = get_all_file_dependencies_impl(this, imp->get_file_dependency);
  end_txn();
  return out;
}

void Database::gc_if_dead(const std::vector<std::string> &hashes,
                          wcl::function_ref<void(std::vector<std::string>)> callback) {
  constexpr size_t BATCH_SIZE = 256;            // number of hashes per query, must match statement!
  constexpr size_t TXN_DEAD_SIZE = 1ULL << 11;  // transaction limit for dead hashes
  constexpr size_t TXN_HASHES = 1ULL << 13;     // transaction limit for total hashes checked
  size_t idx = 0;
  size_t n = hashes.size();
  const char *why = "Could not lookup dead hashes";
  while (idx < n) {
    std::vector<std::string> dead;
    size_t hashes_count = 0;
    begin_rw_txn();
    // Check batches of hashes until hit one of two limits.
    while (idx < n && dead.size() < TXN_DEAD_SIZE && hashes_count < TXN_HASHES) {
      for (size_t off = 0; off < BATCH_SIZE; ++off) {
        auto t = idx + off;
        if (t < n)
          bind_string(why, imp->get_dead_hashes, off + 1, hashes[t]);
        else
          bind_null(why, imp->get_dead_hashes, off + 1);
      }
      idx += BATCH_SIZE;
      hashes_count += BATCH_SIZE;
      while (sqlite3_step(imp->get_dead_hashes) == SQLITE_ROW) {
        dead.emplace_back(rip_column(imp->get_dead_hashes, 0));
      }
      imp->finish_stmt(why, imp->get_dead_hashes);
    }

    if (!dead.empty()) callback(std::move(dead));
    end_txn();
  }
}

void prim_register_database(Database *db, CASContext *cas_ctx, PrimMap &pmap) {
  static std::pair<Database *, CASContext *> rm_ctx(db, cas_ctx);
  prim_register(pmap, "rm_generated", prim_rm_generated, type_rm_generated, PRIM_IMPURE, &rm_ctx);
  prim_register(pmap, "current_run_id", prim_current_run_id, type_current_run_id, PRIM_PURE, db);
}
