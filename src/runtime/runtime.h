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

#ifndef RUNTIME_H
#define RUNTIME_H

#include <chrono>
#include <optional>
#include <vector>

#include "gc.h"
#include "step.h"

struct RFun;
struct Closure;
struct Runtime;
struct Continuation;
struct Record;
struct Scope;

struct Work : public HeapObject {
  HeapPointer<Work> next;

  virtual void execute(Runtime &runtime) = 0;
  void format(std::ostream &os, FormatState &state) const override;
  Category category() const override;

  template <typename T, T (HeapPointerBase::*memberfn)(T x)>
  T recurse(T arg) {
    arg = HeapObject::recurse<T, memberfn>(arg);
    arg = (next.*memberfn)(arg);
    return arg;
  }
};

struct Profile;
struct Runtime {
  bool abort;
  Profile *profile;
  Heap heap;
  RootPointer<Work> stack;
  RootPointer<HeapObject> output;
  RootPointer<Record> sources;  // Vector String

  Runtime(Profile *profile_, int profile_heap, double heap_factor, double heap_pivot_mb);
  ~Runtime();
  void run();

  void schedule(Work *work) {
#ifdef DEBUG_GC
    assert(!work->next);
#endif
    work->next = stack;
    stack = work;
  }

  void init(RFun *root);

  // Apply one argument, including to a partially applied or multi-argument closure.
  // An override belongs to this application, never to the captured lexical scope.
  static size_t reserve_apply(RFun *fun);
  void claim_apply(Closure *clo, HeapObject *value, Continuation *cont, Scope *caller,
                   std::optional<uint64_t> job_request_step = std::nullopt,
                   bool job_request_pending = false);

  StepId begin_step(std::string name);
  bool mark_step_body_start(StepId step);
  bool finish_step(StepId step, StepState outcome);
  void abort_open_steps();
  int64_t now_ns() const;
  JobOccurrenceId record_job_occurrence(int64_t database_job_id, StepId initiating_step);
  bool attach_step_job(StepId step, JobOccurrenceId occurrence);
  bool valid_step_handle(const StepHandle &handle) const;
  bool step_is_running(StepId step) const;
  std::optional<StepRecord> step_snapshot(StepId step) const;
  std::optional<JobOccurrence> occurrence_snapshot(JobOccurrenceId occurrence) const;
  size_t step_count() const { return steps_.size(); }
  size_t job_occurrence_count() const { return job_occurrences_.size(); }
  uint64_t step_metadata_omissions() const { return step_metadata_omissions_; }

 private:
  std::chrono::steady_clock::time_point run_steady_origin_;
  int64_t run_epoch_origin_ns_;
  std::vector<StepRecord> steps_;
  std::vector<JobOccurrence> job_occurrences_;
  uint64_t step_metadata_omissions_ = 0;
  bool step_allocation_warned_ = false;
  void omit_step_metadata();
};

struct Continuation : public Work {
  HeapPointer<HeapObject> value;

  void resume(Runtime &runtime, HeapObject *obj) {
    value = obj;
    runtime.schedule(this);
  }

  template <typename T, T (HeapPointerBase::*memberfn)(T x)>
  T recurse(T arg) {
    arg = Work::recurse<T, memberfn>(arg);
    arg = (value.*memberfn)(arg);
    return arg;
  }
};

#endif
