/*
 * Copyright 2026 SiFive, Inc.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *    https://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#include "step.h"

#include <algorithm>
#include <new>

#include "prim.h"
#include "status.h"
#include "types/data.h"
#include "types/datatype.h"
#include "types/sums.h"
#include "value.h"

namespace {
constexpr size_t max_step_name = 256;

void step_warning(const char *message) {
  status_get_generic_stream(STREAM_WARNING) << "Native steps: " << message << std::endl;
}
}  // namespace

void StepHandle::format(std::ostream &os, FormatState &state) const {
  if (APP_PRECEDENCE < state.p()) os << "(";
  os << "StepHandle " << step;
  if (APP_PRECEDENCE < state.p()) os << ")";
}

Hash StepHandle::shallow_hash() const { return Hash(step) ^ TYPE_STEP_HANDLE; }

void Runtime::omit_step_metadata() {
  ++step_metadata_omissions_;
  if (!step_allocation_warned_) {
    step_allocation_warned_ = true;
    step_warning("metadata allocation failed; record or association omitted");
  }
}

int64_t Runtime::now_ns() const {
  auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(
      std::chrono::steady_clock::now() - run_steady_origin_);
  return run_epoch_origin_ns_ + elapsed.count();
}

StepId Runtime::begin_step(std::string name) {
  if (name.size() > max_step_name) {
    size_t end = max_step_name;
    while (end && (static_cast<unsigned char>(name[end]) & 0xc0) == 0x80) --end;
    name.resize(end);
  }
  try {
    steps_.push_back(
        StepRecord{std::move(name), StepState::Running, {}, now_ns(), std::nullopt, std::nullopt});
    return steps_.size();
  } catch (const std::bad_alloc &) {
    omit_step_metadata();
    return 0;
  }
}

bool Runtime::mark_step_body_start(StepId step) {
  if (!step) return false;
  if (step > steps_.size()) {
    step_warning("invalid step body start ignored");
    return false;
  }
  StepRecord &record = steps_[step - 1];
  if (record.state != StepState::Running) {
    step_warning("body start on terminal step ignored");
    return false;
  }
  if (record.body_start_at_ns.has_value()) return false;
  record.body_start_at_ns = now_ns();
  return true;
}

bool Runtime::valid_step_handle(const StepHandle &handle) const {
  return handle.owner == this && handle.step && handle.step <= steps_.size();
}

bool Runtime::step_is_running(StepId step) const {
  return step && step <= steps_.size() && steps_[step - 1].state == StepState::Running;
}

bool Runtime::finish_step(StepId step, StepState outcome) {
  if (!step) return false;
  if (step > steps_.size() || outcome == StepState::Running) {
    step_warning("invalid step completion ignored");
    return false;
  }
  StepRecord &record = steps_[step - 1];
  if (record.state == outcome) return true;
  if (record.state != StepState::Running) {
    step_warning("conflicting terminal outcome ignored");
    return false;
  }
  record.state = outcome;
  record.end_at_ns = now_ns();
  return true;
}

void Runtime::abort_open_steps() {
  std::optional<int64_t> aborted_at;
  for (auto &step : steps_) {
    if (step.state == StepState::Running) {
      if (!aborted_at) aborted_at = now_ns();
      step.state = StepState::Aborted;
      step.end_at_ns = *aborted_at;
    }
  }
}

JobOccurrenceId Runtime::record_job_occurrence(int64_t database_job_id, StepId initiating_step) {
  if (initiating_step > steps_.size()) initiating_step = 0;
  try {
    job_occurrences_.push_back(JobOccurrence{database_job_id, initiating_step});
    return job_occurrences_.size();
  } catch (const std::bad_alloc &) {
    omit_step_metadata();
    return 0;
  }
}

bool Runtime::attach_step_job(StepId step, JobOccurrenceId occurrence) {
  if (!step || !occurrence) return false;
  if (step > steps_.size() || occurrence > job_occurrences_.size()) {
    step_warning("invalid job association ignored");
    return false;
  }
  auto &jobs = steps_[step - 1].jobs;
  if (jobs.count(occurrence)) return true;
  try {
    jobs.insert(occurrence);
    return true;
  } catch (const std::bad_alloc &) {
    omit_step_metadata();
    return false;
  }
}

std::optional<StepRecord> Runtime::step_snapshot(StepId step) const {
  if (!step || step > steps_.size()) return std::nullopt;
  return steps_[step - 1];
}

std::optional<JobOccurrence> Runtime::occurrence_snapshot(JobOccurrenceId occurrence) const {
  if (!occurrence || occurrence > job_occurrences_.size()) return std::nullopt;
  return job_occurrences_[occurrence - 1];
}

void job_occurrence_type(TypeVar &type) {
  Data::typePair.clone(type);
  type[0].unify(Data::typeInteger);
  Data::typePair.clone(type[1]);
  type[1][0].unify(Data::typeInteger);
  type[1][1].unify(Data::typeInteger);
}

size_t reserve_job_occurrence() {
  return 3 * Integer::reserve(MPZ("0xffffffffffffffff")) + 2 * reserve_tuple2();
}

Value *claim_job_occurrence(Heap &heap, JobOccurrenceId id, const JobOccurrence &occurrence) {
  return claim_tuple2(
      heap, Integer::claim(heap, MPZ(std::to_string(id))),
      claim_tuple2(heap, Integer::claim(heap, MPZ(std::to_string(occurrence.database_job_id))),
                   Integer::claim(heap, MPZ(std::to_string(occurrence.initiating_step)))));
}

static size_t reserve_optional_time(const std::optional<int64_t> &timestamp) {
  return timestamp ? (Record::reserve(1) + Time::reserve()) : Record::reserve(0);
}

static Value *claim_optional_time(Heap &heap, const std::optional<int64_t> &timestamp) {
  if (!timestamp) return Record::claim(heap, &Option->members[1], 0);
  Record *some = Record::claim(heap, &Option->members[0], 1);
  some->at(0)->instant_fulfill(Time::claim(heap, *timestamp));
  return some;
}

static void step_info_type(TypeVar &info) {
  TypeVar occurrence, jobs, allocated_at, body_start_at, end_at;
  TypeVar body_and_end, times, jobs_and_times, state_and_rest, name_and_rest;
  job_occurrence_type(occurrence);
  Data::typeList.clone(jobs);
  jobs[0].unify(occurrence);
  Data::typeOption.clone(allocated_at);
  allocated_at[0].unify(Data::typeTime);
  Data::typeOption.clone(body_start_at);
  body_start_at[0].unify(Data::typeTime);
  Data::typeOption.clone(end_at);
  end_at[0].unify(Data::typeTime);
  Data::typePair.clone(body_and_end);
  body_and_end[0].unify(body_start_at);
  body_and_end[1].unify(end_at);
  Data::typePair.clone(times);
  times[0].unify(allocated_at);
  times[1].unify(body_and_end);
  Data::typePair.clone(jobs_and_times);
  jobs_and_times[0].unify(jobs);
  jobs_and_times[1].unify(times);
  Data::typePair.clone(state_and_rest);
  state_and_rest[0].unify(Data::typeInteger);
  state_and_rest[1].unify(jobs_and_times);
  Data::typePair.clone(name_and_rest);
  name_and_rest[0].unify(Data::typeString);
  name_and_rest[1].unify(state_and_rest);
  Data::typePair.clone(info);
  info[0].unify(Data::typeInteger);
  info[1].unify(name_and_rest);
}

static size_t reserve_step_info(const StepRecord &record, bool valid, bool include_end) {
  std::optional<int64_t> allocated_at =
      valid ? std::optional<int64_t>(record.allocated_at_ns) : std::nullopt;
  std::optional<int64_t> end_at =
      include_end && valid ? std::optional<int64_t>(0) : record.end_at_ns;
  return 6 * reserve_tuple2() + String::reserve(record.name.size()) +
         2 * Integer::reserve(MPZ("0xffffffffffffffff")) + reserve_list(record.jobs.size()) +
         record.jobs.size() * reserve_job_occurrence() + reserve_optional_time(allocated_at) +
         reserve_optional_time(record.body_start_at_ns) + reserve_optional_time(end_at);
}

static Value *claim_step_info(Runtime &runtime, StepId step, const StepRecord &record, bool valid) {
  std::optional<int64_t> allocated_at =
      valid ? std::optional<int64_t>(record.allocated_at_ns) : std::nullopt;
  std::vector<Value *> jobs(record.jobs.size());
  size_t i = 0;
  for (auto occurrence : record.jobs)
    jobs[i++] =
        claim_job_occurrence(runtime.heap, occurrence, *runtime.occurrence_snapshot(occurrence));
  Value *list = claim_list(runtime.heap, jobs.size(), jobs.data());
  Value *times = claim_tuple2(
      runtime.heap, claim_optional_time(runtime.heap, allocated_at),
      claim_tuple2(runtime.heap, claim_optional_time(runtime.heap, record.body_start_at_ns),
                   claim_optional_time(runtime.heap, record.end_at_ns)));
  return claim_tuple2(
      runtime.heap, Integer::claim(runtime.heap, MPZ(std::to_string(valid ? step : 0))),
      claim_tuple2(runtime.heap, String::claim(runtime.heap, record.name),
                   claim_tuple2(runtime.heap,
                                Integer::claim(runtime.heap, MPZ(static_cast<long>(record.state))),
                                claim_tuple2(runtime.heap, list, times))));
}

static PRIMTYPE(type_step_begin_with) {
  TypeVar fn(FN, 2);
  return args.size() == 2 && args[0]->unify(Data::typeString) &&
         fn[0].unify(Data::typeStepHandle) && fn[1].unify(*out) && args[1]->unify(fn);
}

static PRIMFN(prim_step_begin_with) {
  EXPECT(2);
  STRING(name, 0);
  CLOSURE(callback, 1);
  runtime.heap.reserve(StepHandle::reserve() + Tuple::fulfiller_pads +
                       Runtime::reserve_apply(callback->fun));
  StepId step =
      runtime.begin_step(std::string(name->c_str(), std::min(name->size(), max_step_name + 4)));
  StepHandle *handle = StepHandle::claim(runtime.heap, &runtime, step);
  runtime.claim_apply(callback, handle, scope->claim_fulfiller(runtime, output), scope);
}

static PRIMTYPE(type_step_body_start_with) {
  TypeVar fn(FN, 2);
  return args.size() == 2 && args[0]->unify(Data::typeStepHandle) && fn[0].unify(Data::typeUnit) &&
         fn[1].unify(*out) && args[1]->unify(fn);
}

static PRIMFN(prim_step_body_start_with) {
  EXPECT(2);
  REQUIRE(typeid(*args[0]) == typeid(StepHandle));
  auto *handle = static_cast<StepHandle *>(args[0]);
  CLOSURE(callback, 1);
  runtime.heap.reserve(Tuple::fulfiller_pads + reserve_unit() +
                       Runtime::reserve_apply(callback->fun));
  if (runtime.valid_step_handle(*handle)) {
    runtime.mark_step_body_start(handle->step);
  } else if (handle->step) {
    step_warning("foreign or invalid step handle ignored");
  }
  runtime.claim_apply(callback, claim_unit(runtime.heap), scope->claim_fulfiller(runtime, output),
                      scope);
}

static PRIMTYPE(type_step_finish_with) {
  TypeVar fn(FN, 2);
  return args.size() == 3 && args[0]->unify(Data::typeStepHandle) &&
         args[1]->unify(Data::typeInteger) && fn[0].unify(Data::typeUnit) && fn[1].unify(*out) &&
         args[2]->unify(fn);
}

static PRIMFN(prim_step_finish_with) {
  EXPECT(3);
  REQUIRE(typeid(*args[0]) == typeid(StepHandle));
  auto *handle = static_cast<StepHandle *>(args[0]);
  INTEGER_MPZ(outcome, 1);
  REQUIRE(mpz_cmp_si(outcome, 1) >= 0 && mpz_cmp_si(outcome, 3) <= 0);
  CLOSURE(callback, 2);
  runtime.heap.reserve(Tuple::fulfiller_pads + reserve_unit() +
                       Runtime::reserve_apply(callback->fun));
  if (runtime.valid_step_handle(*handle)) {
    runtime.finish_step(handle->step, static_cast<StepState>(mpz_get_ui(outcome)));
  } else if (handle->step) {
    step_warning("foreign or invalid step handle ignored");
  }
  runtime.claim_apply(callback, claim_unit(runtime.heap), scope->claim_fulfiller(runtime, output),
                      scope);
}

static PRIMTYPE(type_step_finish_result) {
  TypeVar result, info, pair;
  Data::typeResult.clone(result);
  step_info_type(info);
  Data::typePair.clone(pair);
  pair[0].unify(result);
  pair[1].unify(info);
  return args.size() == 2 && args[0]->unify(Data::typeStepHandle) && args[1]->unify(result) &&
         out->unify(pair);
}

static PRIMFN(prim_step_finish_result) {
  EXPECT(2);
  REQUIRE(typeid(*args[0]) == typeid(StepHandle));
  auto *handle = static_cast<StepHandle *>(args[0]);
  auto *result = dynamic_cast<Record *>(args[1]);
  REQUIRE(result != nullptr);
  REQUIRE(result->cons == &Result->members[0] || result->cons == &Result->members[1]);
  StepState outcome =
      result->cons == &Result->members[0] ? StepState::Succeeded : StepState::Failed;
  bool valid = runtime.valid_step_handle(*handle);
  auto snapshot = valid ? runtime.step_snapshot(handle->step) : std::nullopt;
  StepRecord before = snapshot.value_or(StepRecord{"<omitted>", StepState::Aborted, {}});
  runtime.heap.reserve(reserve_tuple2() + reserve_step_info(before, snapshot.has_value(), true));
  if (valid) {
    runtime.finish_step(handle->step, outcome);
  } else if (handle->step) {
    step_warning("foreign or invalid step handle ignored");
  }
  auto after = valid ? runtime.step_snapshot(handle->step) : std::nullopt;
  StepRecord record = after.value_or(StepRecord{"<omitted>", StepState::Aborted, {}});
  Value *info = claim_step_info(runtime, handle->step, record, after.has_value());
  RETURN(claim_tuple2(runtime.heap, result, info));
}

static void apply_job_request(Runtime &runtime, Scope *scope, size_t output, Closure *callback,
                              StepId step, bool pending) {
  runtime.heap.reserve(Tuple::fulfiller_pads + reserve_unit() +
                       Runtime::reserve_apply(callback->fun));
  runtime.claim_apply(callback, claim_unit(runtime.heap), scope->claim_fulfiller(runtime, output),
                      scope, step, pending);
}

static PRIMTYPE(type_with_job_request_step) {
  TypeVar fn(FN, 2);
  return args.size() == 2 && args[0]->unify(Data::typeStepHandle) && fn[0].unify(Data::typeUnit) &&
         fn[1].unify(*out) && args[1]->unify(fn);
}

static PRIMFN(prim_with_job_request_step) {
  EXPECT(2);
  REQUIRE(typeid(*args[0]) == typeid(StepHandle));
  auto *handle = static_cast<StepHandle *>(args[0]);
  CLOSURE(callback, 1);
  runtime.heap.reserve(Tuple::fulfiller_pads + reserve_unit() +
                       Runtime::reserve_apply(callback->fun));
  StepId step = 0;
  if (runtime.valid_step_handle(*handle)) {
    step = handle->step;
  } else if (handle->step) {
    step_warning("request using a foreign or invalid step proceeds unattributed");
  }
  apply_job_request(runtime, scope, output, callback, step, step != 0);
}

static PRIMTYPE(type_job_request_entry) {
  TypeVar fn(FN, 2);
  return args.size() == 2 && args[0]->unify(Data::typeUnit) && fn[0].unify(Data::typeUnit) &&
         fn[1].unify(*out) && args[1]->unify(fn);
}

static PRIMFN(prim_job_request_entry) {
  EXPECT(2);
  CLOSURE(callback, 1);
  StepId step = scope->job_request_pending ? scope->job_request_step : 0;
  apply_job_request(runtime, scope, output, callback, step, false);
}

static PRIMFN(prim_without_job_request) {
  EXPECT(2);
  CLOSURE(callback, 1);
  apply_job_request(runtime, scope, output, callback, 0, false);
}

static PRIMTYPE(type_job_request_step) {
  return args.size() == 1 && args[0]->unify(Data::typeUnit) && out->unify(Data::typeInteger);
}

static PRIMFN(prim_job_request_step) {
  EXPECT(1);
  MPZ id;
  mpz_import(id.value, 1, 1, sizeof(scope->job_request_step), 0, 0, &scope->job_request_step);
  RETURN(Integer::alloc(runtime.heap, id));
}

static PRIMTYPE(type_step_info) {
  TypeVar info;
  step_info_type(info);
  return args.size() == 1 && args[0]->unify(Data::typeStepHandle) && out->unify(info);
}

static PRIMFN(prim_step_info) {
  EXPECT(1);
  REQUIRE(typeid(*args[0]) == typeid(StepHandle));
  auto *handle = static_cast<StepHandle *>(args[0]);
  auto snapshot =
      runtime.valid_step_handle(*handle) ? runtime.step_snapshot(handle->step) : std::nullopt;
  StepRecord record = snapshot.value_or(StepRecord{"<omitted>", StepState::Aborted, {}});
  runtime.heap.reserve(reserve_step_info(record, snapshot.has_value(), false));
  RETURN(claim_step_info(runtime, handle->step, record, snapshot.has_value()));
}

void prim_register_step(PrimMap &pmap) {
  prim_register(pmap, "step_begin_with", prim_step_begin_with, type_step_begin_with,
                PRIM_IMPURE | PRIM_FNARG);
  prim_register(pmap, "step_body_start_with", prim_step_body_start_with, type_step_body_start_with,
                PRIM_IMPURE | PRIM_FNARG);
  prim_register(pmap, "step_finish_with", prim_step_finish_with, type_step_finish_with,
                PRIM_IMPURE);
  prim_register(pmap, "step_finish_result", prim_step_finish_result, type_step_finish_result,
                PRIM_IMPURE);
  prim_register(pmap, "step_info", prim_step_info, type_step_info, PRIM_ORDERED);
  prim_register(pmap, "with_job_request_step", prim_with_job_request_step,
                type_with_job_request_step, PRIM_IMPURE | PRIM_FNARG);
  prim_register(pmap, "job_request_entry", prim_job_request_entry, type_job_request_entry,
                PRIM_IMPURE | PRIM_FNARG);
  prim_register(pmap, "without_job_request", prim_without_job_request, type_job_request_entry,
                PRIM_IMPURE | PRIM_FNARG);
  prim_register(pmap, "job_request_step", prim_job_request_step, type_job_request_step,
                PRIM_ORDERED);
}
