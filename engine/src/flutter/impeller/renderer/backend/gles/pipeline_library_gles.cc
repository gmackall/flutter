// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "impeller/renderer/backend/gles/pipeline_library_gles.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <sstream>
#include <string>
#include <vector>

#include "flutter/fml/build_config.h"
#include "flutter/fml/file.h"
#include "flutter/fml/mapping.h"
#include "flutter/fml/paths.h"
#include "flutter/fml/trace_event.h"
#include "impeller/base/promise.h"
#include "impeller/renderer/backend/gles/pipeline_gles.h"
#include "impeller/renderer/backend/gles/shader_function_gles.h"
#include "impeller/renderer/pipeline_descriptor.h"
#include "third_party/abseil-cpp/absl/strings/str_cat.h"

#if defined(FML_OS_ANDROID)
#include <sys/system_properties.h>
#endif

namespace impeller {

namespace {

thread_local bool g_async_compile_low_priority = false;

constexpr uint32_t kProgramBinaryCacheMagic = 0x494D474Cu;  // "IMGL"
constexpr uint32_t kProgramBinaryCacheVersion = 1u;
constexpr const char* kProgramBinaryCacheFileName = "flutter.impeller.glcache";
constexpr const char* kStartupManifestFileName = "flutter.impeller.glmanifest";
constexpr size_t kMaxStartupManifestBytes = 64u * 1024u;
constexpr size_t kMaxCachedProgramBinaryBytes = 2u * 1024u * 1024u;
constexpr size_t kMaxTotalCacheBytes = 16u * 1024u * 1024u;

struct BinaryCacheKey {
  uint64_t h1 = 0;
  uint64_t h2 = 0;

  bool operator==(const BinaryCacheKey& other) const {
    return h1 == other.h1 && h2 == other.h2;
  }

  struct Hash {
    size_t operator()(const BinaryCacheKey& k) const {
      return static_cast<size_t>(k.h1 ^ (k.h2 * 0x9E3779B97F4A7C15ULL));
    }
  };
};

void Fnv1aUpdate(uint64_t& h1, uint64_t& h2, const void* data, size_t len) {
  const auto* bytes = static_cast<const uint8_t*>(data);
  for (size_t i = 0; i < len; ++i) {
    h1 ^= bytes[i];
    h1 *= 1099511628211ULL;
    h2 ^= static_cast<uint64_t>(bytes[i]) + 0x9E3779B97F4A7C15ULL + (h2 << 6) +
          (h2 >> 2);
  }
}

void Fnv1aUpdateString(uint64_t& h1, uint64_t& h2, std::string_view str) {
  uint64_t len = str.size();
  Fnv1aUpdate(h1, h2, &len, sizeof(len));
  if (!str.empty()) {
    Fnv1aUpdate(h1, h2, str.data(), str.size());
  }
}

uint64_t ComputeDriverFingerprint(const ProcTableGLES& gl) {
  uint64_t h1 = 14695981039346656037ULL;
  uint64_t h2 = 0x6A09E667F3BCC908ULL;
  if (const DescriptionGLES* desc = gl.GetDescription()) {
    Fnv1aUpdateString(h1, h2, desc->GetRenderer());
    Fnv1aUpdateString(h1, h2, desc->GetGlVersionString());
    Fnv1aUpdateString(h1, h2, desc->GetString());
  }
#if defined(FML_OS_ANDROID)
  char prop[PROP_VALUE_MAX] = {};
  if (__system_property_get("ro.build.fingerprint", prop) > 0) {
    Fnv1aUpdateString(h1, h2, prop);
  }
  if (__system_property_get("ro.vendor.build.fingerprint", prop) > 0) {
    Fnv1aUpdateString(h1, h2, prop);
  }
#endif
  return h1 ^ h2;
}

BinaryCacheKey ComputeProgramBinaryKey(
    const PipelineDescriptor& desc,
    const std::shared_ptr<const ShaderFunction>& vert_function,
    const std::shared_ptr<const ShaderFunction>& frag_function) {
  uint64_t h1 = 14695981039346656037ULL;
  uint64_t h2 = 0xBB67AE8584CAA73BULL;

  const auto& vert_mapping =
      ShaderFunctionGLES::Cast(*vert_function).GetSourceMapping();
  const auto& frag_mapping =
      ShaderFunctionGLES::Cast(*frag_function).GetSourceMapping();
  if (vert_mapping) {
    uint64_t sz = vert_mapping->GetSize();
    Fnv1aUpdate(h1, h2, &sz, sizeof(sz));
    Fnv1aUpdate(h1, h2, vert_mapping->GetMapping(), vert_mapping->GetSize());
  }
  if (frag_mapping) {
    uint64_t sz = frag_mapping->GetSize();
    Fnv1aUpdate(h1, h2, &sz, sizeof(sz));
    Fnv1aUpdate(h1, h2, frag_mapping->GetMapping(), frag_mapping->GetSize());
  }
  const auto& specs = desc.GetSpecializationConstants();
  uint64_t spec_count = specs.size();
  Fnv1aUpdate(h1, h2, &spec_count, sizeof(spec_count));
  for (Scalar c : specs) {
    uint32_t bits = 0;
    std::memcpy(&bits, &c, sizeof(bits));
    Fnv1aUpdate(h1, h2, &bits, sizeof(bits));
  }
  if (const auto& vdesc = desc.GetVertexDescriptor()) {
    const auto& inputs = vdesc->GetStageInputs();
    uint64_t input_count = inputs.size();
    Fnv1aUpdate(h1, h2, &input_count, sizeof(input_count));
    for (const ShaderStageIOSlot& slot : inputs) {
      uint32_t loc = static_cast<uint32_t>(slot.location);
      Fnv1aUpdate(h1, h2, &loc, sizeof(loc));
      Fnv1aUpdateString(h1, h2, slot.name ? slot.name : "");
    }
  }
  return BinaryCacheKey{h1, h2};
}

}  // namespace

class PipelineLibraryGLES::ProgramBinaryCache {
 public:
  struct Entry {
    GLenum format = 0;
    std::vector<uint8_t> bytes;
  };

  explicit ProgramBinaryCache(uint64_t driver_fingerprint)
      : driver_fingerprint_(driver_fingerprint) {
    LoadFromDisk();
  }

  ~ProgramBinaryCache() { PersistToDisk(); }

  std::optional<Entry> Find(const BinaryCacheKey& key) {
    Lock lock(mutex_);
    auto it = entries_.find(key);
    if (it == entries_.end()) {
      return std::nullopt;
    }
    return it->second;
  }

  void Erase(const BinaryCacheKey& key) {
    Lock lock(mutex_);
    if (entries_.erase(key) > 0) {
      dirty_ = true;
    }
  }

  void Insert(const BinaryCacheKey& key,
              GLenum format,
              std::vector<uint8_t> bytes) {
    if (bytes.empty() || bytes.size() > kMaxCachedProgramBinaryBytes) {
      return;
    }
    Lock lock(mutex_);
    if (total_bytes_ + bytes.size() > kMaxTotalCacheBytes) {
      return;
    }
    auto it = entries_.find(key);
    if (it != entries_.end()) {
      total_bytes_ -= it->second.bytes.size();
    }
    total_bytes_ += bytes.size();
    entries_[key] = Entry{format, std::move(bytes)};
    dirty_ = true;
  }

  void PersistToDisk() {
    std::vector<uint8_t> serialized;
    {
      Lock lock(mutex_);
      if (!dirty_ || entries_.empty()) {
        return;
      }
      auto cache_dir = fml::paths::GetCachesDirectory();
      if (!cache_dir.is_valid()) {
        return;
      }
      size_t estimated = 16u + entries_.size() * 24u + total_bytes_;
      serialized.reserve(estimated);
      auto append = [&serialized](const void* src, size_t n) {
        const auto* p = static_cast<const uint8_t*>(src);
        serialized.insert(serialized.end(), p, p + n);
      };
      append(&kProgramBinaryCacheMagic, sizeof(kProgramBinaryCacheMagic));
      append(&kProgramBinaryCacheVersion, sizeof(kProgramBinaryCacheVersion));
      append(&driver_fingerprint_, sizeof(driver_fingerprint_));
      for (const auto& [key, entry] : entries_) {
        uint32_t fmt = static_cast<uint32_t>(entry.format);
        uint32_t len = static_cast<uint32_t>(entry.bytes.size());
        append(&key.h1, sizeof(key.h1));
        append(&key.h2, sizeof(key.h2));
        append(&fmt, sizeof(fmt));
        append(&len, sizeof(len));
        append(entry.bytes.data(), entry.bytes.size());
      }
      dirty_ = false;
    }
    TRACE_EVENT0("impeller", "ProgramBinaryCache::PersistToDisk");
    auto cache_dir = fml::paths::GetCachesDirectory();
    if (!cache_dir.is_valid()) {
      return;
    }
    fml::DataMapping mapping(std::move(serialized));
    fml::WriteAtomically(cache_dir, kProgramBinaryCacheFileName, mapping);
  }

 private:
  void LoadFromDisk() {
    TRACE_EVENT0("impeller", "ProgramBinaryCache::LoadFromDisk");
    auto cache_dir = fml::paths::GetCachesDirectory();
    if (!cache_dir.is_valid()) {
      return;
    }
    auto mapping = fml::FileMapping::CreateReadOnly(
        cache_dir, kProgramBinaryCacheFileName);
    if (!mapping || !mapping->IsValid()) {
      return;
    }
    const uint8_t* ptr = mapping->GetMapping();
    const uint8_t* end = ptr + mapping->GetSize();
    if (static_cast<size_t>(end - ptr) < 16u) {
      return;
    }
    uint32_t magic = 0;
    uint32_t version = 0;
    uint64_t fp = 0;
    std::memcpy(&magic, ptr, sizeof(magic));
    ptr += sizeof(magic);
    std::memcpy(&version, ptr, sizeof(version));
    ptr += sizeof(version);
    std::memcpy(&fp, ptr, sizeof(fp));
    ptr += sizeof(fp);
    if (magic != kProgramBinaryCacheMagic ||
        version != kProgramBinaryCacheVersion || fp != driver_fingerprint_) {
      return;
    }
    Lock lock(mutex_);
    while (static_cast<size_t>(end - ptr) >= 24u) {
      BinaryCacheKey key;
      uint32_t fmt = 0;
      uint32_t len = 0;
      std::memcpy(&key.h1, ptr, sizeof(key.h1));
      ptr += sizeof(key.h1);
      std::memcpy(&key.h2, ptr, sizeof(key.h2));
      ptr += sizeof(key.h2);
      std::memcpy(&fmt, ptr, sizeof(fmt));
      ptr += sizeof(fmt);
      std::memcpy(&len, ptr, sizeof(len));
      ptr += sizeof(len);
      if (len == 0 || len > kMaxCachedProgramBinaryBytes ||
          static_cast<size_t>(end - ptr) < len ||
          total_bytes_ + len > kMaxTotalCacheBytes) {
        break;
      }
      std::vector<uint8_t> bytes(ptr, ptr + len);
      ptr += len;
      total_bytes_ += bytes.size();
      entries_[key] = Entry{static_cast<GLenum>(fmt), std::move(bytes)};
    }
  }

  const uint64_t driver_fingerprint_;
  Mutex mutex_;
  std::unordered_map<BinaryCacheKey, Entry, BinaryCacheKey::Hash> entries_
      IPLR_GUARDED_BY(mutex_);
  size_t total_bytes_ IPLR_GUARDED_BY(mutex_) = 0;
  bool dirty_ IPLR_GUARDED_BY(mutex_) = false;
};

static size_t GetMaxActiveCompileJobsForReactor(
    const std::shared_ptr<ReactorGLES>& reactor) {
  if (!reactor || !reactor->GetProcTable().GetCapabilities()) {
    return 1;
  }
  return PipelineLibraryGLES::GetMaxActiveCompileJobs(
      *reactor->GetProcTable().GetCapabilities());
}

PipelineLibraryGLES::PipelineLibraryGLES(
    std::shared_ptr<ReactorGLES> reactor,
    std::shared_ptr<fml::BasicTaskRunner> io_task_runner)
    : reactor_(std::move(reactor)), io_task_runner_(io_task_runner) {
  if (reactor_) {
    const ProcTableGLES& gl = reactor_->GetProcTable();
    if (gl.GetProgramBinary.IsAvailable() && gl.ProgramBinary.IsAvailable() &&
        gl.ProgramParameteri.IsAvailable()) {
      GLint num_formats = 0;
      gl.GetIntegerv(GL_NUM_PROGRAM_BINARY_FORMATS, &num_formats);
      if (num_formats > 0) {
        binary_cache_ =
            std::make_shared<ProgramBinaryCache>(ComputeDriverFingerprint(gl));
      }
    }
  }
  std::function<void()> on_idle;
  if (binary_cache_) {
    on_idle = [cache = binary_cache_]() { cache->PersistToDisk(); };
  }
  compile_queue_ = PipelineCompileQueueGLES::Create(
      std::move(io_task_runner), GetMaxActiveCompileJobsForReactor(reactor_),
      std::move(on_idle));
}

size_t PipelineLibraryGLES::GetMaxActiveCompileJobs(
    const CapabilitiesGLES& capabilities) {
  int32_t threads = capabilities.GetMaxShaderCompilerThreads();
  if (threads < 0) {
    // -1 means the implementation-dependent maximum.
    return PipelineCompileQueueGLES::kDefaultMaxActiveJobs;
  }
  return std::max<size_t>(static_cast<size_t>(threads), 1);
}

static std::string GetShaderInfoLog(const ProcTableGLES& gl, GLuint shader) {
  GLint log_length = 0;
  gl.GetShaderiv(shader, GL_INFO_LOG_LENGTH, &log_length);
  if (log_length == 0) {
    return "";
  }
  auto log_buffer =
      reinterpret_cast<char*>(std::calloc(log_length, sizeof(char)));
  gl.GetShaderInfoLog(shader, log_length, &log_length, log_buffer);
  auto log_string = std::string(log_buffer, log_length);
  std::free(log_buffer);
  return log_string;
}

static std::string GetShaderSource(const ProcTableGLES& gl, GLuint shader) {
  // Arbitrarily chosen size that should be larger than most shaders.
  // Since this only fires on compilation errors the performance shouldn't
  // matter.
  auto data = static_cast<char*>(malloc(10240));
  GLsizei length;
  gl.GetShaderSource(shader, 10240, &length, data);

  auto result = std::string{data, static_cast<size_t>(length)};
  free(data);
  return result;
}

static std::string GetShaderCompilationFailureMessage(const ProcTableGLES& gl,
                                                      GLuint shader,
                                                      std::string_view name,
                                                      ShaderStage stage) {
  std::stringstream stream;
  stream << "Failed to compile ";
  switch (stage) {
    case ShaderStage::kUnknown:
      stream << "unknown";
      break;
    case ShaderStage::kVertex:
      stream << "vertex";
      break;
    case ShaderStage::kFragment:
      stream << "fragment";
      break;
    case ShaderStage::kCompute:
      stream << "compute";
      break;
  }
  stream << " shader for '" << name << "' with error:" << std::endl;
  stream << GetShaderInfoLog(gl, shader) << std::endl;
  stream << "Shader source was: " << std::endl;
  stream << GetShaderSource(gl, shader) << std::endl;
  return stream.str();
}

PipelineLibraryGLES::PendingProgram::PendingProgram(
    std::shared_ptr<ReactorGLES> reactor,
    const PipelineDescriptor& desc,
    std::shared_ptr<const ShaderFunction> vert_function,
    std::shared_ptr<const ShaderFunction> frag_function,
    bool threadsafe,
    std::shared_ptr<ProgramBinaryCache> binary_cache)
    : reactor_(std::move(reactor)),
      desc_(desc),
      vert_function_(std::move(vert_function)),
      frag_function_(std::move(frag_function)),
      threadsafe_(threadsafe),
      binary_cache_(std::move(binary_cache)) {}

PipelineLibraryGLES::PendingProgram::~PendingProgram() {
  ReleaseShaders();
}

absl::Status PipelineLibraryGLES::PendingProgram::Compile() {
  TRACE_EVENT0("impeller", "PendingProgram::Compile");

  handle_ =
      threadsafe_
          ? std::make_shared<UniqueHandleGLES>(reactor_, HandleType::kProgram)
          : std::make_shared<UniqueHandleGLES>(UniqueHandleGLES::MakeUntracked(
                reactor_, HandleType::kProgram));

  std::optional<GLuint> program = reactor_->GetGLHandle(handle_->Get());
  if (!program.has_value()) {
    return absl::InternalError("Could not obtain program handle.");
  }
  program_ = *program;

  const ProcTableGLES& gl = reactor_->GetProcTable();
  if (binary_cache_) {
    BinaryCacheKey key =
        ComputeProgramBinaryKey(desc_, vert_function_, frag_function_);
    binary_key_h1_ = key.h1;
    binary_key_h2_ = key.h2;
    if (auto cached = binary_cache_->Find(key)) {
      TRACE_EVENT0("impeller", "PendingProgram::LoadBinary");
      gl.ProgramBinary.function(program_, cached->format, cached->bytes.data(),
                                static_cast<GLsizei>(cached->bytes.size()));
      GLint link_status = GL_FALSE;
      gl.GetProgramiv(program_, GL_LINK_STATUS, &link_status);
      if (link_status == GL_TRUE) {
        binary_loaded_ = true;
        link_pending_ = false;
        return absl::OkStatus();
      }
      // Driver rejected the cached binary; drain any GL error and recompile.
      while (gl.ProgramBinary.error_fn &&
             gl.ProgramBinary.error_fn() != GL_NO_ERROR) {
      }
      binary_cache_->Erase(key);
    }
  }

  if (absl::Status status = CompileShaders(); !status.ok()) {
    ReleaseShaders();
    return status;
  }

  gl.AttachShader(program_, vert_shader_);
  gl.AttachShader(program_, frag_shader_);
  shaders_attached_ = true;

  for (const ShaderStageIOSlot& stage_input :
       desc_.GetVertexDescriptor()->GetStageInputs()) {
    gl.BindAttribLocation(program_,                                   //
                          static_cast<GLuint>(stage_input.location),  //
                          stage_input.name                            //
    );
  }

  if (binary_cache_) {
    gl.ProgramParameteri.function(program_, GL_PROGRAM_BINARY_RETRIEVABLE_HINT,
                                  GL_TRUE);
  }

  gl.LinkProgram(program_);
  link_pending_ = true;
  return absl::OkStatus();
}

absl::StatusOr<std::shared_ptr<UniqueHandleGLES>>
PipelineLibraryGLES::PendingProgram::Wait() {
  TRACE_EVENT0("impeller", "PendingProgram::Wait");
  if (binary_loaded_) {
    binary_loaded_ = false;
    return handle_;
  }
  if (!link_pending_) {
    return absl::FailedPreconditionError(
        "Compile must succeed before calling Wait.");
  }
  link_pending_ = false;
  absl::Status status = CheckLinkStatus();
  ReleaseShaders();
  if (!status.ok()) {
    return status;
  }
  if (binary_cache_) {
    const ProcTableGLES& gl = reactor_->GetProcTable();
    GLint binary_length = 0;
    gl.GetProgramiv(program_, GL_PROGRAM_BINARY_LENGTH, &binary_length);
    if (binary_length > 0 &&
        static_cast<size_t>(binary_length) <= kMaxCachedProgramBinaryBytes) {
      std::vector<uint8_t> bytes(static_cast<size_t>(binary_length));
      GLsizei actual_length = 0;
      GLenum binary_format = 0;
      gl.GetProgramBinary.function(program_, binary_length, &actual_length,
                                   &binary_format, bytes.data());
      if (actual_length > 0 && actual_length <= binary_length) {
        bytes.resize(static_cast<size_t>(actual_length));
        binary_cache_->Insert(BinaryCacheKey{binary_key_h1_, binary_key_h2_},
                              binary_format, std::move(bytes));
      } else {
        while (gl.GetProgramBinary.error_fn &&
               gl.GetProgramBinary.error_fn() != GL_NO_ERROR) {
        }
      }
    }
  }
  return handle_;
}

absl::Status PipelineLibraryGLES::PendingProgram::CompileShaders() {
  const ProcTableGLES& gl = reactor_->GetProcTable();
  const std::shared_ptr<const fml::Mapping>& vert_mapping =
      ShaderFunctionGLES::Cast(*vert_function_).GetSourceMapping();
  const std::shared_ptr<const fml::Mapping>& frag_mapping =
      ShaderFunctionGLES::Cast(*frag_function_).GetSourceMapping();

  vert_shader_ = gl.CreateShader(GL_VERTEX_SHADER);
  frag_shader_ = gl.CreateShader(GL_FRAGMENT_SHADER);
  if (vert_shader_ == 0 || frag_shader_ == 0) {
    return absl::InternalError("Could not create shader handles.");
  }

  gl.SetDebugLabel(DebugResourceType::kShader, vert_shader_,
                   absl::StrCat(desc_.GetLabel(), " Vertex Shader"));
  gl.SetDebugLabel(DebugResourceType::kShader, frag_shader_,
                   absl::StrCat(desc_.GetLabel(), " Fragment Shader"));

  gl.ShaderSourceMapping(vert_shader_, *vert_mapping,
                         desc_.GetSpecializationConstants());
  gl.ShaderSourceMapping(frag_shader_, *frag_mapping,
                         desc_.GetSpecializationConstants());

  gl.CompileShader(vert_shader_);
  gl.CompileShader(frag_shader_);

  // Do NOT query GL_COMPILE_STATUS synchronously here: querying it immediately
  // stalls the driver until compilation completes, defeating
  // GL_KHR_parallel_shader_compile and PipelineCompileQueueGLES's
  // max_active_jobs overlap. Per the OpenGL ES 3.0 spec, glAttachShader and
  // glLinkProgram accept compiling shaders and set GL_LINK_STATUS=GL_FALSE if
  // either shader failed to compile; CheckLinkStatus() reports the exact
  // per-shader compile log on failure.
  return absl::OkStatus();
}

absl::Status PipelineLibraryGLES::PendingProgram::CheckLinkStatus() const {
  const ProcTableGLES& gl = reactor_->GetProcTable();
  GLint link_status = GL_FALSE;
  gl.GetProgramiv(program_, GL_LINK_STATUS, &link_status);
  if (link_status == GL_TRUE) {
    return absl::OkStatus();
  }
  GLint vert_status = GL_FALSE;
  gl.GetShaderiv(vert_shader_, GL_COMPILE_STATUS, &vert_status);
  if (vert_status != GL_TRUE) {
    return absl::InternalError(GetShaderCompilationFailureMessage(
        gl, vert_shader_, desc_.GetLabel(), ShaderStage::kVertex));
  }
  GLint frag_status = GL_FALSE;
  gl.GetShaderiv(frag_shader_, GL_COMPILE_STATUS, &frag_status);
  if (frag_status != GL_TRUE) {
    return absl::InternalError(GetShaderCompilationFailureMessage(
        gl, frag_shader_, desc_.GetLabel(), ShaderStage::kFragment));
  }
  std::stringstream stream;
  stream << "Could not link shader program: "
         << gl.GetProgramInfoLogString(program_) << "\nVertex Shader:\n"
         << GetShaderSource(gl, vert_shader_) << "\nFragment Shader:\n"
         << GetShaderSource(gl, frag_shader_);
  return absl::InternalError(stream.str());
}

void PipelineLibraryGLES::PendingProgram::ReleaseShaders() {
  if (vert_shader_ == 0 && frag_shader_ == 0) {
    return;
  }
  const ProcTableGLES& gl = reactor_->GetProcTable();
  if (shaders_attached_) {
    gl.DetachShader(program_, vert_shader_);
    gl.DetachShader(program_, frag_shader_);
    shaders_attached_ = false;
  }
  gl.DeleteShader(vert_shader_);
  gl.DeleteShader(frag_shader_);
  vert_shader_ = 0;
  frag_shader_ = 0;
}

// |PipelineLibrary|
bool PipelineLibraryGLES::IsValid() const {
  return reactor_ != nullptr;
}

std::shared_ptr<PipelineGLES> PipelineLibraryGLES::CreatePipeline(
    const std::weak_ptr<PipelineLibrary>& weak_library,
    const std::shared_ptr<ReactorGLES>& reactor,
    const PipelineDescriptor& desc,
    std::shared_ptr<UniqueHandleGLES> program_handle) {
  auto pipeline = std::shared_ptr<PipelineGLES>(
      new PipelineGLES(reactor,       //
                       weak_library,  //
                       desc,          //
                       std::move(program_handle)));

  std::optional<GLuint> program =
      reactor->GetGLHandle(pipeline->GetProgramHandle());
  if (!program.has_value()) {
    VALIDATION_LOG << "Could not obtain program handle.";
    return nullptr;
  }

  if (!pipeline->BuildVertexDescriptor(reactor->GetProcTable(),
                                       program.value())) {
    VALIDATION_LOG << "Could not build pipeline vertex descriptors.";
    return nullptr;
  }

  if (!pipeline->IsValid()) {
    VALIDATION_LOG << "Pipeline validation checks failed.";
    return nullptr;
  }

  return pipeline;
}

void PipelineLibraryGLES::StartPipelineCreation(PipelineCreation& creation) {
  std::shared_ptr<PipelineLibrary> strong_library =
      creation.weak_library.lock();
  if (!strong_library) {
    VALIDATION_LOG << "Library was collected before a pending pipeline "
                      "creation could finish.";
    creation.promise->set_value(nullptr);
    return;
  }
  PipelineLibraryGLES& library = PipelineLibraryGLES::Cast(*strong_library);
  const std::shared_ptr<ReactorGLES>& reactor = library.GetReactor();
  if (!reactor) {
    creation.promise->set_value(nullptr);
    return;
  }

  ProgramKey program_key{creation.vert_function, creation.frag_function,
                         creation.descriptor.GetSpecializationConstants()};
  if (std::shared_ptr<UniqueHandleGLES> program =
          library.GetCachedProgram(program_key)) {
    creation.promise->set_value(CreatePipeline(creation.weak_library, reactor,
                                               creation.descriptor,
                                               std::move(program)));
    return;
  }

  std::unique_ptr<PendingProgram> pending_program =
      std::make_unique<PendingProgram>(
          reactor, creation.descriptor, creation.vert_function,
          creation.frag_function, creation.threadsafe, library.binary_cache_);
  if (absl::Status status = pending_program->Compile(); !status.ok()) {
    VALIDATION_LOG << "Could not link pipeline program: " << status.message();
    creation.promise->set_value(nullptr);
    return;
  }
  creation.pending_program = std::move(pending_program);
}

void PipelineLibraryGLES::FinishPipelineCreation(PipelineCreation& creation) {
  // Taking the program ensures it is destroyed here, on the reactor.
  std::unique_ptr<PendingProgram> pending_program =
      std::move(creation.pending_program);
  if (!pending_program) {
    // The promise was already fulfilled by `StartPipelineCreation`.
    return;
  }
  std::shared_ptr<PipelineLibrary> strong_library =
      creation.weak_library.lock();
  if (!strong_library) {
    VALIDATION_LOG << "Library was collected before a pending pipeline "
                      "creation could finish.";
    creation.promise->set_value(nullptr);
    return;
  }
  PipelineLibraryGLES& library = PipelineLibraryGLES::Cast(*strong_library);

  absl::StatusOr<std::shared_ptr<UniqueHandleGLES>> program =
      pending_program->Wait();
  if (!program.ok()) {
    VALIDATION_LOG << "Could not link pipeline program: "
                   << program.status().message();
    creation.promise->set_value(nullptr);
    return;
  }
  ProgramKey program_key{creation.vert_function, creation.frag_function,
                         creation.descriptor.GetSpecializationConstants()};
  library.CacheProgram(program_key, *program);
  creation.promise->set_value(
      CreatePipeline(creation.weak_library, library.GetReactor(),
                     creation.descriptor, *std::move(program)));
}

class PipelineLibraryGLES::PipelineCompileJob final
    : public PipelineCompileQueueGLES::CompileJob {
 public:
  PipelineCompileJob(std::shared_ptr<PipelineCreation> creation,
                     std::shared_ptr<ReactorGLES> reactor)
      : creation_(std::move(creation)), reactor_(std::move(reactor)) {}

  // |CompileJob|
  absl::Status Start() override {
    if (creation_->weak_library.expired()) {
      creation_->promise->set_value(nullptr);
      return absl::CancelledError("The pipeline library was collected.");
    }
    AddReactorOperation(&StartPipelineCreation);
    return absl::OkStatus();
  }

  // |CompileJob|
  void Finish() override { AddReactorOperation(&FinishPipelineCreation); }

 private:
  /// Runs the step on the reactor. Reactor operations added on the same thread
  /// run in order, so the finish step always runs after the start step.
  void AddReactorOperation(void (*step)(PipelineCreation&)) {
    const bool result = reactor_->AddOperation(
        [creation = creation_, step](const ReactorGLES&) { step(*creation); });
    FML_CHECK(result);
  }

  std::shared_ptr<PipelineCreation> creation_;
  std::shared_ptr<ReactorGLES> reactor_;
};

// |PipelineLibrary|
PipelineFuture<PipelineDescriptor> PipelineLibraryGLES::GetPipeline(
    PipelineDescriptor descriptor,
    bool async,
    bool threadsafe) {
  {
    Lock lock(pipelines_mutex_);
    if (auto found = pipelines_.find(descriptor); found != pipelines_.end()) {
      return found->second;
    }
  }

  if (!reactor_) {
    return {
        descriptor,
        RealizedFuture<std::shared_ptr<Pipeline<PipelineDescriptor>>>(nullptr)};
  }

  std::shared_ptr<const ShaderFunction> vert_function =
      descriptor.GetEntrypointForStage(ShaderStage::kVertex);
  std::shared_ptr<const ShaderFunction> frag_function =
      descriptor.GetEntrypointForStage(ShaderStage::kFragment);

  if (!vert_function || !frag_function) {
    VALIDATION_LOG
        << "Could not find stage entrypoint functions in pipeline descriptor.";
    return {
        descriptor,
        RealizedFuture<std::shared_ptr<Pipeline<PipelineDescriptor>>>(nullptr)};
  }

  auto promise = std::make_shared<PipelinePromise>();
  auto pipeline_future = PipelineFuture<PipelineDescriptor>{
      descriptor, promise->get_future(), weak_from_this()};
  {
    Lock lock(pipelines_mutex_);
    if (auto found = pipelines_.find(descriptor); found != pipelines_.end()) {
      return found->second;
    }
    pipelines_[descriptor] = pipeline_future;
  }

  std::shared_ptr<PipelineCreation> creation =
      std::make_shared<PipelineCreation>(PipelineCreation{
          .promise = promise,
          .weak_library = weak_from_this(),
          .descriptor = descriptor,
          .vert_function = vert_function,
          .frag_function = frag_function,
          .threadsafe = threadsafe,
      });
  std::unique_ptr<PipelineCompileJob> job =
      std::make_unique<PipelineCompileJob>(std::move(creation), reactor_);

  if (async && compile_queue_) {
    compile_queue_->PostJobForDescriptor(
        descriptor, std::move(job),
        /*low_priority=*/g_async_compile_low_priority);
  } else if (job->Start().ok()) {
    job->Finish();
  }

  return pipeline_future;
}

// |PipelineLibrary|
PipelineFuture<ComputePipelineDescriptor> PipelineLibraryGLES::GetPipeline(
    ComputePipelineDescriptor descriptor,
    bool async) {
  auto promise = std::make_shared<
      std::promise<std::shared_ptr<Pipeline<ComputePipelineDescriptor>>>>();
  promise->set_value(nullptr);
  return {descriptor, promise->get_future()};
}

// |PipelineLibrary|
bool PipelineLibraryGLES::HasPipeline(const PipelineDescriptor& descriptor) {
  Lock lock(pipelines_mutex_);
  return pipelines_.find(descriptor) != pipelines_.end();
}

// |PipelineLibrary|
void PipelineLibraryGLES::RemovePipelinesWithEntryPoint(
    std::shared_ptr<const ShaderFunction> function) {
  Lock pipelines_lock(pipelines_mutex_);
  Lock lock(programs_mutex_);

  PipelineMap::iterator it = pipelines_.begin();
  while (it != pipelines_.end()) {
    const PipelineDescriptor& desc = it->first;
    // Pipelines without an entry point for the function's stage, such as every
    // render pipeline when a compute function is removed, never use it.
    const std::shared_ptr<const ShaderFunction> entrypoint =
        desc.GetEntrypointForStage(function->GetStage());
    if (entrypoint && entrypoint->IsEqual(*function)) {
      const std::shared_ptr<const ShaderFunction>& vert_function =
          desc.GetEntrypointForStage(ShaderStage::kVertex);
      const std::shared_ptr<const ShaderFunction>& frag_function =
          desc.GetEntrypointForStage(ShaderStage::kFragment);
      ProgramKey program_key{vert_function, frag_function,
                             desc.GetSpecializationConstants()};
      programs_.erase(program_key);
      it = pipelines_.erase(it);
    } else {
      it++;
    }
  }
}

// |PipelineLibrary|
PipelineLibraryGLES::~PipelineLibraryGLES() = default;

const std::shared_ptr<ReactorGLES>& PipelineLibraryGLES::GetReactor() const {
  return reactor_;
}

std::shared_ptr<UniqueHandleGLES> PipelineLibraryGLES::GetCachedProgram(
    const ProgramKey& key) {
  Lock lock(programs_mutex_);
  auto found = programs_.find(key);
  if (found != programs_.end()) {
    return found->second;
  }
  return nullptr;
}

void PipelineLibraryGLES::CacheProgram(
    const ProgramKey& key,
    std::shared_ptr<UniqueHandleGLES> program) {
  Lock lock(programs_mutex_);
  programs_[key] = std::move(program);
}

// |PipelineLibrary|
void PipelineLibraryGLES::PerformEagerly(const PipelineDescriptor& descriptor) {
  // The compile queue is only present if an IO task runner was provided.
  if (compile_queue_) {
    compile_queue_->PerformJobEagerly(descriptor);
  }
}

// |PipelineLibrary|
std::vector<uint8_t> PipelineLibraryGLES::LoadStartupManifest() const {
  auto cache_dir = fml::paths::GetCachesDirectory();
  if (!cache_dir.is_valid()) {
    return {};
  }
  auto mapping =
      fml::FileMapping::CreateReadOnly(cache_dir, kStartupManifestFileName);
  if (!mapping || !mapping->IsValid() || mapping->GetSize() == 0u ||
      mapping->GetSize() > kMaxStartupManifestBytes) {
    return {};
  }
  const uint8_t* ptr = mapping->GetMapping();
  return std::vector<uint8_t>(ptr, ptr + mapping->GetSize());
}

// |PipelineLibrary|
void PipelineLibraryGLES::PersistStartupManifest(std::vector<uint8_t> data) {
  if (data.empty() || data.size() > kMaxStartupManifestBytes) {
    return;
  }
  auto write_fn = [data = std::move(data)]() mutable {
    auto cache_dir = fml::paths::GetCachesDirectory();
    if (!cache_dir.is_valid()) {
      return;
    }
    fml::DataMapping mapping(std::move(data));
    fml::WriteAtomically(cache_dir, kStartupManifestFileName, mapping);
  };
  if (io_task_runner_) {
    io_task_runner_->PostTask(std::move(write_fn));
  } else {
    write_fn();
  }
}

// |PipelineLibrary|
void PipelineLibraryGLES::SetAsyncCompileLowPriority(bool low_priority) {
  g_async_compile_low_priority = low_priority;
}

// |PipelineLibrary|
void PipelineLibraryGLES::SetLowPriorityCompilesPaused(bool paused) {
  if (compile_queue_) {
    compile_queue_->SetLowPriorityPaused(paused);
  }
}

// |PipelineLibrary|
void PipelineLibraryGLES::ReleaseLowPriorityCompiles() {
  if (compile_queue_) {
    compile_queue_->ReleaseLowPriorityJobs();
  }
}

}  // namespace impeller
