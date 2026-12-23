#pragma once
// The classes a Dalvik executable (classes.dex) defines, read from its header
// tables (dex format, "class_defs"), without loading it.
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace venture::android::dex {
// The root-level classes.dex and classesN.dex files loaded by ART, excluding assets.
inline bool is_entry(std::string_view name) {
  return name.starts_with("classes") && name.ends_with(".dex") &&
         name.substr(7, name.size() - 11).find_first_not_of("0123456789") == std::string_view::npos;
}

// Type descriptors of the defined classes ("Lcom/example/Main;"). Throws for
// bytes that are not a dex file.
std::vector<std::string> classes(std::span<const std::uint8_t> dex);
// Each defined class with its superclass's descriptor (empty for none).
std::vector<std::pair<std::string, std::string>> class_parents(std::span<const std::uint8_t> dex);
}  // namespace venture::android::dex
