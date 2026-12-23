#include "common/environment.h"
#include <algorithm>
#include <cstdlib>
#include <format>
#include <iterator>
#include <map>
#include <mutex>
#include <optional>
#include <unordered_map>
#include <unordered_set>

#include "internal.h"
#include "common/log.h"
#include "core/pipeline_stats.h"
#include "core/wait.h"

namespace venture::vulkan {
// Choose zero for undefined numeric reads. An uninitialized loop counter can
// otherwise turn a small loop into billions of iterations on a different GPU.
// Optimizers can replace the original load with OpUndef. Keep explicit
// initializers, other storage classes and opaque types untouched.
std::vector<std::uint32_t> initialize_shader_locals(
    std::span<const std::uint32_t> code) {
  constexpr std::uint32_t max_bound = 0x3fffff;  // SPIR-V universal limits
  if (code.size() < 5 || code[0] != 0x07230203 || !code[3] || code[3] > max_bound) return {};
  struct Edit {
    std::size_t at;
    std::uint32_t initializer = 0;
  };
  std::vector<Edit> edits;
  std::size_t first_function = code.size();
  bool function = false;
  for (std::size_t i = 5; i < code.size();) {
    auto count = code[i] >> 16, op = code[i] & 0xffff;
    if (!count || count > code.size() - i) return {};
    if (op == 54) {
      function = true;
      first_function = std::min(first_function, i);
    }
    if (op == 56) function = false;
    if ((op == 1 && count == 3) ||  // OpUndef
        (op == 59 && count == 4 &&  // OpVariable without an initializer
         ((i < first_function && code[i + 3] == 6) || (function && code[i + 3] == 7))))
      edits.push_back({i});
    i += count;
  }
  if (edits.empty()) return {};

  // Walk the declarations in order. A Private global can precede an existing
  // OpConstantNull, in which case it must get a new constant before its use.
  std::unordered_set<std::uint32_t> numeric;
  std::unordered_map<std::uint32_t, std::uint32_t> pointers, nulls;
  std::size_t declaration = 5;
  auto read_types = [&](std::size_t end) {
    while (declaration < end) {
      auto count = code[declaration] >> 16, op = code[declaration] & 0xffff;
      auto w = code.subspan(declaration, count);
      if ((op == 20 && count == 2) || (op == 21 && count == 4) ||
          (op == 22 && count == 3))
        numeric.insert(w[1]);  // Bool, Int, Float
      else if ((op == 23 || op == 24 || op == 28) && count == 4 &&
               numeric.contains(w[2]))
        numeric.insert(w[1]);  // Vector, Matrix, fixed Array
      else if (op == 30 && count >= 2 &&
               std::all_of(w.begin() + 2, w.end(),
                           [&](auto id) { return numeric.contains(id); }))
        numeric.insert(w[1]);  // Struct containing only numeric members
      else if (op == 32 && count == 4 && (w[2] == 6 || w[2] == 7))
        pointers[w[1]] = w[3];  // Pointer in Private or Function storage
      else if (op == 46 && count == 3)
        nulls[w[1]] = w[2];
      declaration += count;
    }
  };

  // Emit new constants at module scope, then splice in the function edits.
  // Copy ranges between edits verbatim instead of decoding every instruction again.
  auto bound = code[3];
  std::vector<std::uint32_t> out;
  out.reserve(code.size() + 4 * edits.size());
  std::size_t cursor = 0;
  auto copy_to = [&](std::size_t end) {
    out.insert(out.end(), code.begin() + cursor, code.begin() + end);
    cursor = end;
  };
  auto apply = [&](Edit edit) {
    copy_to(edit.at);
    auto count = code[edit.at] >> 16;
    if (count == 4)  // Append an initializer to OpVariable. Omit relocated OpUndef.
      out.insert(out.end(), {0x0005003b, code[edit.at + 1], code[edit.at + 2],
                             code[edit.at + 3], edit.initializer});
    cursor += count;
  };
  for (auto& edit : edits) {
    auto insertion = std::min(edit.at, first_function);
    read_types(insertion);
    auto type = code[edit.at + 1];
    bool undef = (code[edit.at] & 0xffff) == 1;
    if (!undef) {
      auto p = pointers.find(type);
      if (p == pointers.end()) continue;
      type = p->second;
    }
    if (!numeric.contains(type)) continue;
    auto& zero = nulls[type];
    if (undef || !zero) {
      if (!undef && bound == max_bound) return {};
      // Preserve every use of OpUndef by defining its original result id.
      zero = undef ? code[edit.at + 2] : bound++;
      copy_to(insertion);
      out.insert(out.end(), {0x0003002e, type, zero});
    }
    edit.initializer = zero;
    if (edit.at < first_function) apply(edit);
  }
  for (auto edit : edits)
    if (edit.at >= first_function && edit.initializer) apply(edit);
  if (out.empty()) return {};
  copy_to(code.size());
  out[3] = bound;
  return out;
}
VkFormat storage_image_format(std::uint32_t spirv_format) {
  // SPIR-V Image Format operand values (SPIR-V 1.6 section 3.11).
  static constexpr VkFormat formats[] = {
      VK_FORMAT_UNDEFINED, VK_FORMAT_R32G32B32A32_SFLOAT, VK_FORMAT_R16G16B16A16_SFLOAT, VK_FORMAT_R32_SFLOAT,
      VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_SNORM, VK_FORMAT_R32G32_SFLOAT, VK_FORMAT_R16G16_SFLOAT,
      VK_FORMAT_B10G11R11_UFLOAT_PACK32, VK_FORMAT_R16_SFLOAT, VK_FORMAT_R16G16B16A16_UNORM,
      VK_FORMAT_A2B10G10R10_UNORM_PACK32, VK_FORMAT_R16G16_UNORM, VK_FORMAT_R8G8_UNORM, VK_FORMAT_R16_UNORM,
      VK_FORMAT_R8_UNORM, VK_FORMAT_R16G16B16A16_SNORM, VK_FORMAT_R16G16_SNORM, VK_FORMAT_R8G8_SNORM,
      VK_FORMAT_R16_SNORM, VK_FORMAT_R8_SNORM, VK_FORMAT_R32G32B32A32_SINT, VK_FORMAT_R16G16B16A16_SINT,
      VK_FORMAT_R8G8B8A8_SINT, VK_FORMAT_R32_SINT, VK_FORMAT_R32G32_SINT, VK_FORMAT_R16G16_SINT,
      VK_FORMAT_R8G8_SINT, VK_FORMAT_R16_SINT, VK_FORMAT_R8_SINT, VK_FORMAT_R32G32B32A32_UINT,
      VK_FORMAT_R16G16B16A16_UINT, VK_FORMAT_R8G8B8A8_UINT, VK_FORMAT_R32_UINT, VK_FORMAT_A2B10G10R10_UINT_PACK32,
      VK_FORMAT_R32G32_UINT, VK_FORMAT_R16G16_UINT, VK_FORMAT_R8G8_UINT, VK_FORMAT_R16_UINT, VK_FORMAT_R8_UINT,
      VK_FORMAT_R64_UINT, VK_FORMAT_R64_SINT};
  return spirv_format < std::size(formats) ? formats[spirv_format] : VK_FORMAT_UNDEFINED;
}
// Quest games mark shader math RelaxedPrecision (HLSL min16float, GLSL
// mediump). The decoration only permits lower precision, so full precision is
// always conformant, and the host GPU's fp16 differs from the Quest's:
// - Vertex pipeline: the Quest 3's Adreno 740 evaluates it at full precision,
//   NVIDIA 617.42 in fp16. The Climb 2's min16float dual-quaternion skinning
//   lands vertices up to ~3 mm off, differently each frame, and the hands' skin
//   twitches while rigid attachments hold still.
// - Fragment: both GPUs use fp16, but not identically. On NVIDIA 621 Iron Man
//   VR's distant ocean (Camouflaj water shader, Malibu evening overlook)
//   renders black, which a Quest does not; at full precision it renders as on
//   the Quest (issue 88).
// Every stage therefore runs at full precision. Ampere and later NVIDIA GPUs
// execute fp16 shader math at the fp32 rate, so little speed is given up.
std::vector<std::uint32_t> full_precision_shaders(std::span<const std::uint32_t> code) {
  if (code.size() < 5 || code[0] != 0x07230203) return {};
  // Copy the ranges between decorations. A module without RelaxedPrecision
  // needs no allocation, and a malformed tail still cancels the whole rewrite.
  std::vector<std::uint32_t> out;
  std::size_t start = 0;
  for (std::size_t i = 5; i < code.size();) {
    const auto instruction = code[i], count = instruction >> 16;
    if (!count || count > code.size() - i) return {};
    // All annotations precede the first OpFunction in a SPIR-V module.
    if (instruction == 0x00050036 && !start) return {};
    if ((instruction == 0x00030047 && code[i + 2] == 0) ||  // OpDecorate %id RelaxedPrecision
        (instruction == 0x00040048 && code[i + 3] == 0)) {  // OpMemberDecorate %type member RelaxedPrecision
      if (!start) out.reserve(code.size());
      if (start != i) out.insert(out.end(), code.begin() + start, code.begin() + i);
      start = i + count;
    }
    i += count;
  }
  if (start) out.insert(out.end(), code.begin() + start, code.end());
  return out;
}
std::vector<std::uint32_t> formatless_storage_images(std::span<const std::uint32_t> code,
                                                     std::span<const std::uint32_t> keep) {
  if (code.size() < 5 || code[0] != 0x07230203) return {};
  // OpTypeImage operands after the result id, with Format (index 6 here) cleared.
  using Key = std::vector<std::uint32_t>;
  std::map<Key, unsigned> declarations;
  std::vector<std::size_t> candidates;
  std::size_t capabilities_end = 5;
  bool read = false, write = false;
  for (std::size_t i = 5; i < code.size();) {
    auto count = code[i] >> 16, op = code[i] & 0xffff;
    if (!count || count > code.size() - i) return {};
    // All image types precede the first OpFunction. If a rewrite is pending,
    // still check the remaining instruction lengths before publishing it.
    if (op == 54 && count == 5 && candidates.empty()) return {};
    if (op == 17 && count == 2) {  // OpCapability
      capabilities_end = i + count;
      read |= code[i + 1] == 55;   // StorageImageReadWithoutFormat
      write |= code[i + 1] == 56;  // StorageImageWriteWithoutFormat
    }
    if (op == 25 && count >= 9) {  // OpTypeImage
      Key key(code.begin() + i + 2, code.begin() + i + count);
      const auto format = key[6];
      key[6] = 0;
      ++declarations[key];
      // Sampled == 2: storage image or texel buffer. Vulkan requires a declared
      // format for image atomics (R32f/R32i/R32ui/R64ui/R64i), so keep those.
      if (key[5] == 2 && format != 0 && format != 3 && format != 24 && format != 33 && format != 40 && format != 41 &&
          std::find(keep.begin(), keep.end(), format) == keep.end())
        candidates.push_back(i);
    }
    i += count;
  }
  std::vector<std::size_t> rewrite;
  for (auto i : candidates) {
    Key key(code.begin() + i + 2, code.begin() + i + (code[i] >> 16));
    key[6] = 0;
    if (declarations[key] == 1) rewrite.push_back(i);  // a duplicate declaration would be invalid
  }
  if (rewrite.empty()) return {};
  std::vector<std::uint32_t> out;
  out.reserve(code.size() + 4);
  out.insert(out.end(), code.begin(), code.begin() + capabilities_end);
  if (!read) out.insert(out.end(), {0x00020011, 55});
  if (!write) out.insert(out.end(), {0x00020011, 56});
  const auto shift = out.size() - capabilities_end;
  out.insert(out.end(), code.begin() + capabilities_end, code.end());
  for (auto i : rewrite) out[i + shift + 8] = 0;  // Image Format = Unknown
  return out;
}
namespace {
std::mutex formatless_lock;
// Devices with formatless storage enabled, and the declared formats each keeps.
std::unordered_map<VkDevice, std::vector<std::uint32_t>> formatless_devices;
std::unordered_set<VkDevice> reported_devices;  // without the features; reported once
std::optional<std::vector<std::uint32_t>> formatless_keep(VkDevice device) {
  std::lock_guard lock(formatless_lock);
  auto it = formatless_devices.find(device);
  return it == formatless_devices.end() ? std::nullopt : std::optional(it->second);
}
bool first_report(VkDevice device) {
  std::lock_guard lock(formatless_lock);
  return reported_devices.insert(device).second;
}
}  // namespace
bool storage_format_rewrite_enabled() {
  const auto* setting = venture::environment::getenv("VENTURE_VULKAN_FORMATLESS_STORAGE");
  return !setting || std::string_view(setting) != "0";
}
void set_storage_without_format(VkDevice device, bool enabled, std::vector<std::uint32_t> keep) {
  std::lock_guard lock(formatless_lock);
  reported_devices.erase(device);
  if (enabled) formatless_devices[device] = std::move(keep);
  else formatless_devices.erase(device);
}
namespace {
VkResult VKAPI_CALL create_shader(VkDevice d,
                                  const VkShaderModuleCreateInfo* info,
                                  const VkAllocationCallbacks* allocator,
                                  VkShaderModule* out) {
  auto next = reinterpret_cast<PFN_vkCreateShaderModule>(
      cached_layer_proc<Layer::shader, "vkCreateShaderModule">());
  if (!next)
    next = reinterpret_cast<PFN_vkCreateShaderModule>(
        raw_device_proc(d, "vkCreateShaderModule"));
  if (!info->pCode || info->codeSize % 4) return next(d, info, allocator, out);
  // The module's handle and a hash of the guest's code let a trace count
  // the distinct shaders behind the pipelines that use them.
  struct Traced {
    const VkShaderModuleCreateInfo* info;
    VkShaderModule* out;
    std::int64_t start = venture::profile::compile_trace_enabled() ? venture::monotonic_ns() : 0;
    ~Traced() {
      if (!start) return;
      const auto wall = static_cast<std::uint64_t>(venture::monotonic_ns() - start);
      std::uint64_t hash = 14695981039346656037ull;
      const auto* bytes = reinterpret_cast<const unsigned char*>(info->pCode);
      for (std::size_t i = 0; i < info->codeSize; ++i) hash = (hash ^ bytes[i]) * 1099511628211ull;
      try {
        venture::profile::trace_compile("vk_shader_module", start, wall, 1, 0,
            std::format("\"module\":{},\"hash\":{}", out ? reinterpret_cast<std::uint64_t>(*out) : 0, hash));
      } catch (...) {}
    }
  } traced{info, out};
  auto disabled = venture::environment::getenv("VENTURE_VULKAN_ZERO_INIT_LOCALS");
  const bool zero_init = !disabled || std::string_view(disabled) != "0";
  try {
    std::vector<std::uint32_t> code;
    std::span<const std::uint32_t> input{info->pCode, info->codeSize / 4};
    if (zero_init) {
      code = initialize_shader_locals(input);
      if (!code.empty()) input = code;
    }
    if (auto full = full_precision_shaders(input); !full.empty()) {
      code = std::move(full);
      input = code;
    }
    if (const auto keep = formatless_keep(d)) {
      if (auto formatless = formatless_storage_images(input, *keep); !formatless.empty()) {
        code = std::move(formatless);
        input = code;
      }
    } else if (storage_format_rewrite_enabled() && !formatless_storage_images(input).empty() && first_report(d)) {
      // Nothing can repair a mismatch here: say so once instead of failing silently.
      log::warn("vulkan", "Guest shaders declare storage-image formats that the host would follow from the bound "
                "view, but this device lacks shaderStorageImageRead/WriteWithoutFormat: they stay as declared, and "
                "views of another format give undefined results");
    }
    if (code.empty()) return next(d, info, allocator, out);
    auto copy = *info;
    copy.pCode = code.data();
    copy.codeSize = code.size() * 4;
    return next(d, &copy, allocator, out);
  } catch (const std::bad_alloc&) {
    return VK_ERROR_OUT_OF_HOST_MEMORY;
  }
}
}  // namespace
PFN_vkVoidFunction shader_proc(std::string_view name) {
  return name == "vkCreateShaderModule"
             ? reinterpret_cast<PFN_vkVoidFunction>(create_shader)
             : nullptr;
}
}  // namespace venture::vulkan
