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

#ifndef STEP_H
#define STEP_H

#include <cstdint>
#include <optional>
#include <set>
#include <string>

#include "gc.h"

struct Runtime;
struct TypeVar;

using StepId = uint64_t;
using JobOccurrenceId = uint64_t;

enum class StepState { Running, Succeeded, Failed, Aborted };

struct StepRecord {
  std::string name;
  StepState state = StepState::Running;
  std::set<JobOccurrenceId> jobs;
  int64_t allocated_at_ns = 0;
  std::optional<int64_t> body_start_at_ns;
  std::optional<int64_t> end_at_ns;
};

struct JobOccurrence {
  int64_t database_job_id;
  StepId initiating_step;
};

struct StepHandle final : public GCObject<StepHandle, Value> {
  const Runtime *owner;
  StepId step;

  StepHandle(const Runtime *owner_, StepId step_) : owner(owner_), step(step_) {}
  void format(std::ostream &os, FormatState &state) const override;
  Hash shallow_hash() const override;
};

void job_occurrence_type(TypeVar &type);
size_t reserve_job_occurrence();
Value *claim_job_occurrence(Heap &heap, JobOccurrenceId id, const JobOccurrence &occurrence);

#endif
