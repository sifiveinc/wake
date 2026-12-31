#ifndef WAKE_SCHEMA_H
#define WAKE_SCHEMA_H

#define SCHEMA_VERSION "17"

// Per-connection settings to always apply.  Do this first!
inline const char *getCommonPragmaSQL() {
  // Busy timeout must be absolutely first.
  return "pragma busy_timeout=30000;"  // Wait up to 30s for locks
         "pragma foreign_keys=on;";    // Enforce FK constraints
}

// Writer-specific pragmas. After the above.
// Database-level pragmas (auto_vacuum, journal_mode) persist.
// Do not change those without changing version.
inline const char *getWriterPragmaSQL() {
  // Order matters here, WAL first especially.
  return "pragma journal_mode=wal;"         // Multiple readers + one writer concurrently
         "pragma auto_vacuum=incremental;"  // Enable incremental vacuuming
         "pragma locking_mode=normal;"      // Allow other connections
         "pragma synchronous=0;"            // Faster writes (durability)
         "pragma cache_size=-16384;";       // Cache up to 16MiB of pages (default is 2MiB)
}

// Database-level pragmas and schema DDL.
// Increment the SCHEMA_VERSION every time the below string changes.
// Also add migrations to the wake-migration tool if needed.
inline const char *getWakeSchemaSQLTxn() {
  return "BEGIN IMMEDIATE;"
         "create table if not exists entropy("
         "  row_id integer primary key autoincrement,"
         "  seed   integer not null);"
         "create table if not exists schema("
         "  version integer primary key);"
         "create table if not exists runs("
         "  run_id   integer primary key autoincrement,"
         "  time     integer not null,"
         "  cmdline  text    not null,"
         "  end_time integer);"
         "create table if not exists files("
         "  file_id   integer primary key,"
         "  path      text    not null,"
         "  hash      text    not null,"
         "  type      text    not null,"
         "  mode      integer not null,"
         "  deleted   integer not null default 0);"
         "create unique index if not exists file_path_hash_type_mode on files(path, hash, type, "
         "mode);"
         "create index if not exists filenames on files(path);"
         "create index if not exists hashes on files(hash);"
         "create table if not exists stats("
         "  stat_id    integer primary key autoincrement,"
         "  hashcode   integer not null,"  // on collision, prefer largest stat_id (ie: newest)
         "  status     integer not null,"
         "  runtime    real    not null,"
         "  cputime    real    not null,"
         "  membytes   integer not null,"
         "  ibytes     integer not null,"
         "  obytes     integer not null,"
         "  pathtime   real);"
         "create index if not exists stathash on stats(hashcode);"
         "create table if not exists jobs("
         "  job_id      integer primary key autoincrement,"
         "  run_id      integer not null references runs(run_id),"
         "  label       text    not null,"
         "  directory   text    not null,"
         "  commandline blob    not null,"
         "  environment blob    not null,"
         "  stdin       text    not null,"  // might point outside the workspace
         "  signature   integer not null,"  // hash(Command, Resources, FnOutputs, Keep)
         "  stack       blob    not null,"
         "  stat_id     integer references stats(stat_id),"  // null if unmerged
         "  starttime   integer not null default 0,"
         "  endtime     integer not null default 0,"
         "  keep        integer not null default 0,"
         "  is_atty     integer not null default 0,"  // 0=false, 1=true
         "  runner_status text);"  // NULL=success, non-null string=failure message
         "create index if not exists job on jobs(directory, commandline, environment, stdin, "
         "signature, keep, job_id, stat_id);"
         "create index if not exists runner_status_idx on jobs(runner_status) WHERE runner_status "
         "IS NOT NULL;"
         "create index if not exists jobstats on jobs(stat_id);"
         "create table if not exists filetree("
         "  tree_id  integer primary key autoincrement,"
         "  access   integer not null,"  // 0=visible, 1=DEPRECATED, 2=output
         "  job_id   integer not null references jobs(job_id) on delete cascade,"
         "  file_id  integer not null references files(file_id),"
         "  modified integer not null,"
         "  unique(job_id, access, file_id) on conflict ignore);"
         "create index if not exists filesearch on filetree(file_id, access, job_id);"
         "create table if not exists log("
         "  log_id     integer primary key autoincrement,"
         "  job_id     integer not null references jobs(job_id) on delete cascade,"
         "  descriptor integer not null,"  // 1=stdout, 2=stderr, 3=runner_out, 4=runner_err
         "  seconds    real    not null,"  // seconds after job start
         "  output     text    not null);"
         "create index if not exists logorder on log(job_id, descriptor, log_id);"
         "create table if not exists tags("
         "  job_id  integer not null references jobs(job_id) on delete cascade,"
         "  uri     text,"
         "  content text,"
         "  unique(job_id, uri) on conflict replace);"
         "create table if not exists unhashed_files("
         "  unhashed_file_id integer primary key autoincrement,"
         "  job_id integer not null references jobs(job_id) on delete cascade,"
         "  path             text not null);"
         "create index if not exists unhashed_outputs on unhashed_files(job_id);"
         "create table if not exists run_jobs("
         "  run_id integer not null references runs(run_id) on delete cascade,"
         "  job_id integer not null references jobs(job_id) on delete cascade,"
         "  primary key(job_id, run_id));"
         "create index if not exists run_jobs_by_run on run_jobs(run_id, job_id);"
         "create table if not exists run_files("
         "  run_id integer not null references runs(run_id) on delete cascade,"
         "  file_id integer not null references files(file_id) on delete cascade,"
         "  primary key(file_id, run_id));"
         "create index if not exists run_files_by_run on run_files(run_id, file_id);"
         "create table if not exists live_jobs("
         "  job_id integer primary key references jobs(job_id) on delete cascade,"
         "  run_id integer not null references runs(run_id) on delete cascade,"
         "  pid    integer not null);"
         "create index if not exists live_jobs_by_run on live_jobs(run_id, job_id);"
         // clang-format off
         "insert or ignore into schema(version) values(" SCHEMA_VERSION ");"
         "pragma user_version=" SCHEMA_VERSION ";"
         // clang-format on
         "COMMIT;";
}

#endif
