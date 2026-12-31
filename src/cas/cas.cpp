/*
 * Copyright 2026 SiFive, Inc.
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

#define _XOPEN_SOURCE 700
#define _POSIX_C_SOURCE 200809L

#include "cas.h"

#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <sstream>

#include "wcl/materialize.h"
#include "wcl/random.h"

namespace fs = std::filesystem;

namespace cas {

static constexpr unsigned SHARD_LEN = 2U;
static_assert(SHARD_LEN < HASH_HEX_LEN, "hash length must be longer than shard length");

// Global counter for unique temp file names when ingesting files.
static std::atomic<uint64_t> g_store_counter{0};

static std::string sanitize_staging_prefix(const std::string& prefix) {
  static constexpr size_t kMaxPrefixLen = 64;
  std::string out;
  out.reserve(prefix.size());
  for (char c : prefix) {
    if (c == '/' || c == '\\' || c == '\0' || c == '.') {
      out.push_back('_');
    } else if (c >= 0x20 && c < 0x7f) {
      out.push_back(c);
    } else {
      out.push_back('_');
    }
    if (out.size() >= kMaxPrefixLen) break;
  }
  if (out.empty()) out = "job";
  return out;
}
// Helper functions for hash-based directory sharding
static std::string hash_prefix(const ContentHash& hash) {
  std::string hex = hash.to_hex();
  return hex.substr(0, SHARD_LEN);
}

static std::string hash_suffix(const ContentHash& hash) {
  std::string hex = hash.to_hex();
  return hex.substr(SHARD_LEN);
}

std::string cas_error_to_string(CASError error) {
  switch (error) {
    case CASError::NotFound:
      return "Not found";
    case CASError::IOError:
      return "I/O error";
    case CASError::CorruptedData:
      return "Corrupted data";
    case CASError::AlreadyExists:
      return "Already exists";
    case CASError::InvalidHash:
      return "Invalid hash";
    case CASError::IdGenerationFailed:
      return "Failed to generate execution UUID";
    default:
      return "Unknown error";
  }
}

Cas::Cas(const std::string& root, const std::string& blobs_dir, const std::string& staging_dir)
    : root_(root), blobs_dir_(blobs_dir), staging_dir_(staging_dir) {}

wcl::result<Cas, CASError> Cas::open(const std::string& root, const std::string& blobs_subdir,
                                     const std::string& staging_subdir) {
  std::string blobs_dir = (fs::path(root) / blobs_subdir).string();
  std::string staging_dir = (fs::path(root) / staging_subdir).string();
  Cas store(root, blobs_dir, staging_dir);

  std::error_code ec;
  fs::create_directories(store.blobs_dir_, ec);
  if (ec) {
    return wcl::make_error<Cas, CASError>(CASError::IOError);
  }
  fs::create_directories(store.staging_dir_, ec);
  if (ec) {
    return wcl::make_error<Cas, CASError>(CASError::IOError);
  }

  return wcl::make_result<Cas, CASError>(std::move(store));
}

wcl::result<bool, CASError> Cas::ensure_shard_dir(const ContentHash& hash) const {
  std::error_code ec;
  fs::create_directories(fs::path(blobs_dir_) / hash_prefix(hash), ec);
  if (ec) {
    return wcl::make_error<bool, CASError>(CASError::IOError);
  }
  return wcl::make_result<bool, CASError>(true);
}

std::string Cas::blob_path(const ContentHash& hash) const {
  return (fs::path(blobs_dir_) / hash_prefix(hash) / hash_suffix(hash)).string();
}

bool Cas::has_blob(const ContentHash& hash) const { return fs::exists(blob_path(hash)); }

wcl::result<ContentHash, CASError> Cas::store_blob_from_file_impl(
    const std::string& path, const std::optional<ContentHash>& known_hash) {
  std::error_code ec;

  // Get source file mode
  auto perms = fs::status(path, ec).permissions();
  if (ec) {
    return wcl::make_error<ContentHash, CASError>(CASError::IOError);
  }

  // Extract permission bits from fs::perms enum
  mode_t mode = static_cast<mode_t>(perms) & 07777;

  // Copy to staging area first.
  std::string temp = (fs::path(staging_dir_) /
                      (fs::path(path).filename().string() + "." + std::to_string(getpid()) + "." +
                       std::to_string(g_store_counter.fetch_add(1))))
                         .string();
  auto copy_result = wcl::reflink_or_copy_file(path, temp, mode, reflink_supported_);
  if (!copy_result) {
    fs::remove(temp, ec);
    return wcl::make_error<ContentHash, CASError>(CASError::IOError);
  }
  if (copy_result->strategy_used == wcl::CopyStrategy::Copy) {
    reflink_supported_ = false;
  }

  ContentHash hash;
  if (known_hash) {
    hash = *known_hash;
  } else {
    // Hash what we actually staged, not the live source path.
    auto hash_result = ContentHash::from_file(temp);
    if (!hash_result) {
      fs::remove(temp, ec);
      return wcl::make_error<ContentHash, CASError>(CASError::IOError);
    }
    hash = *hash_result;
  }

  // Check if blob already exists
  std::string dest = blob_path(hash);
  if (fs::exists(dest)) {
    fs::remove(temp, ec);
    return wcl::make_result<ContentHash, CASError>(hash);
  }

  // Ensure shard directory exists
  auto shard_result = ensure_shard_dir(hash);
  if (!shard_result) {
    fs::remove(temp, ec);
    return wcl::make_error<ContentHash, CASError>(shard_result.error());
  }

  // Atomic rename into place
  fs::rename(temp, dest, ec);
  if (ec) {
    fs::remove(temp, ec);
    return wcl::make_error<ContentHash, CASError>(CASError::IOError);
  }

  return wcl::make_result<ContentHash, CASError>(hash);
}

wcl::result<ContentHash, CASError> Cas::store_blob_from_file(const std::string& path) {
  return store_blob_from_file_impl(path, std::nullopt);
}

wcl::result<ContentHash, CASError> Cas::store_blob_impl(
    const std::string& data, const std::optional<ContentHash>& known_hash) {
  ContentHash hash = known_hash.value_or(ContentHash::from_string(data));

  // Check if blob already exists
  std::string dest = blob_path(hash);
  if (fs::exists(dest)) {
    return wcl::make_result<ContentHash, CASError>(hash);
  }

  // Ensure shard directory exists
  auto shard_result = ensure_shard_dir(hash);
  if (!shard_result) {
    return wcl::make_error<ContentHash, CASError>(shard_result.error());
  }

  // Write data to file
  std::string temp =
      (fs::path(staging_dir_) / (hash.to_hex() + "-" + std::to_string(getpid()))).string();
  std::error_code ec;
  {
    std::ofstream ofs(temp, std::ios::binary);
    if (!ofs) {
      return wcl::make_error<ContentHash, CASError>(CASError::IOError);
    }
    ofs.write(data.data(), data.size());
    if (!ofs) {
      fs::remove(temp, ec);  // cleanup on failure (ignore error)
      return wcl::make_error<ContentHash, CASError>(CASError::IOError);
    }
  }

  // Atomically insert into the CAS via rename
  fs::rename(temp, dest, ec);
  if (ec) {
    fs::remove(temp, ec);  // cleanup on failure (ignore error)
    return wcl::make_error<ContentHash, CASError>(CASError::IOError);
  }

  return wcl::make_result<ContentHash, CASError>(hash);
}

wcl::result<ContentHash, CASError> Cas::store_blob(const std::string& data) {
  return store_blob_impl(data, std::nullopt);
}

wcl::result<bool, CASError> Cas::store_blob_from_file_with_hash(const std::string& path,
                                                                const ContentHash& hash) {
  auto result = store_blob_from_file_impl(path, hash);
  if (!result) {
    return wcl::make_error<bool, CASError>(result.error());
  }
  return wcl::make_result<bool, CASError>(true);
}

wcl::result<bool, CASError> Cas::store_blob_with_hash(const std::string& data,
                                                      const ContentHash& hash) {
  auto result = store_blob_impl(data, hash);
  if (!result) {
    return wcl::make_error<bool, CASError>(result.error());
  }
  return wcl::make_result<bool, CASError>(true);
}

wcl::result<std::string, CASError> Cas::read_blob(const ContentHash& hash) const {
  std::string path = blob_path(hash);

  std::ifstream ifs(path, std::ios::binary);
  if (!ifs) {
    return wcl::make_error<std::string, CASError>(CASError::NotFound);
  }

  std::ostringstream oss;
  oss << ifs.rdbuf();
  if (!ifs && !ifs.eof()) {
    return wcl::make_error<std::string, CASError>(CASError::IOError);
  }

  return wcl::make_result<std::string, CASError>(oss.str());
}

wcl::result<bool, CASError> Cas::materialize_blob(const ContentHash& hash,
                                                  const std::string& dest_path, mode_t mode,
                                                  time_t mtime_sec, long mtime_nsec) const {
  std::string src_path = blob_path(hash);

  struct stat src_stat;
  if (stat(src_path.c_str(), &src_stat) != 0) {
    return wcl::make_error<bool, CASError>(CASError::NotFound);
  }

  // On a cache hit the output is normally still in the workspace, exactly as it was left. Rewriting
  // it would be wasted IO, so leave it alone if its metadata matches. This is the same mtime-based
  // check used to decide whether a file needs to be rehashed.
  struct stat dest_stat;
  if ((mtime_sec != 0 || mtime_nsec != 0) && lstat(dest_path.c_str(), &dest_stat) == 0 &&
      S_ISREG(dest_stat.st_mode) && dest_stat.st_size == src_stat.st_size &&
      (dest_stat.st_mode & 07777) == (mode & 07777) && dest_stat.st_mtim.tv_sec == mtime_sec &&
      dest_stat.st_mtim.tv_nsec == mtime_nsec) {
    return wcl::make_result<bool, CASError>(true);
  }

  // Create parent directories if needed
  fs::path dest_fs_path(dest_path);
  std::error_code ec;
  if (dest_fs_path.has_parent_path()) {
    fs::create_directories(dest_fs_path.parent_path(), ec);
    if (ec) {
      return wcl::make_error<bool, CASError>(CASError::IOError);
    }
  }

  auto copy_result = wcl::materialize_regular_file(src_path, dest_path, mode, mtime_sec, mtime_nsec,
                                                   reflink_supported_);
  if (!copy_result) {
    return wcl::make_error<bool, CASError>(CASError::IOError);
  }
  if (copy_result->strategy_used == wcl::CopyStrategy::Copy) {
    reflink_supported_ = false;
  }

  return wcl::make_result<bool, CASError>(true);
}

std::vector<std::string> Cas::enumerate_blobs_strings() const {
  std::vector<std::string> result;
  std::error_code ec;

  if (fs::is_directory(blobs_dir_, ec)) {
    for (const auto& prefix_entry : fs::directory_iterator(blobs_dir_, ec)) {
      if (ec || !prefix_entry.is_directory()) continue;
      std::string prefix = prefix_entry.path().filename().string();
      if (prefix.size() != SHARD_LEN) continue;

      for (const auto& blob_entry : fs::directory_iterator(prefix_entry.path(), ec)) {
        if (ec || !blob_entry.is_regular_file()) continue;
        std::string suffix = blob_entry.path().filename().string();
        if (suffix.size() != (HASH_HEX_LEN - SHARD_LEN)) continue;

        result.push_back(prefix + suffix);
      }
    }
  }
  return result;
}

std::optional<CASError> Cas::remove_blob(const ContentHash& hash) {
  std::string blob = blob_path(hash);
  std::error_code ec;
  if (!fs::remove(blob, ec)) return CASError::NotFound;
  if (ec) return CASError::IOError;
  return std::nullopt;
}

wcl::result<std::string, CASError> Cas::alloc_staging_dir(const std::string& prefix) const {
  // The private tree lives at <staging>/<prefix>-exec-<UUID>/workspace. The outer directory
  // is named like a FUSE execution's output directory; the hierarchical tree stays below it.
  // A name collision means somebody else owns that directory, so draw a new UUID instead of
  // attaching to it.
  std::error_code ec;
  for (int attempt = 0; attempt < 16; ++attempt) {
    auto uuid = wcl::uuidv4();
    if (!uuid) return wcl::make_error<std::string, CASError>(CASError::IdGenerationFailed);
    // Staging paths and recovery manifests use the compact, unhyphenated representation.
    uuid->erase(std::remove(uuid->begin(), uuid->end(), '-'), uuid->end());
    const fs::path outer =
        fs::path(staging_dir_) / (sanitize_staging_prefix(prefix) + "-exec-" + *uuid);
    if (mkdir(outer.c_str(), 0755) != 0) {
      if (errno == EEXIST) continue;
      return wcl::make_error<std::string, CASError>(CASError::IOError);
    }
    const fs::path workspace = outer / "workspace";
    if (mkdir(workspace.c_str(), 0755) != 0 || chmod(workspace.c_str(), 0755) != 0 ||
        chmod(outer.c_str(), 0755) != 0) {
      fs::remove_all(outer, ec);
      return wcl::make_error<std::string, CASError>(CASError::IOError);
    }
    return wcl::make_result<std::string, CASError>(workspace.string());
  }
  return wcl::make_error<std::string, CASError>(CASError::AlreadyExists);
}

wcl::result<bool, CASError> Cas::remove_staging_dir(const std::string& path) const {
  std::error_code ec;
  fs::path target = fs::weakly_canonical(fs::path(path), ec);
  if (ec) return wcl::make_error<bool, CASError>(CASError::IOError);
  fs::path root = fs::weakly_canonical(fs::path(staging_dir_), ec);
  if (ec) return wcl::make_error<bool, CASError>(CASError::IOError);

  auto relative = fs::relative(target, root, ec);
  if (ec || relative.empty() || relative == fs::path(".") ||
      relative.native().rfind("..", 0) == 0) {
    return wcl::make_error<bool, CASError>(CASError::InvalidHash);
  }

  fs::remove_all(target, ec);
  if (ec) return wcl::make_error<bool, CASError>(CASError::IOError);

  // A tree allocated by alloc_staging_dir is <outer>/workspace. Having removed exactly that
  // owned tree, remove only its now-empty outer directory (never recursively).
  auto component = relative.begin();
  if (std::distance(relative.begin(), relative.end()) == 2 &&
      *std::next(component) == "workspace") {
    if (rmdir((root / *component).c_str()) != 0 && errno != ENOENT && errno != ENOTEMPTY) {
      return wcl::make_error<bool, CASError>(CASError::IOError);
    }
  }
  return wcl::make_result<bool, CASError>(true);
}

}  // namespace cas
