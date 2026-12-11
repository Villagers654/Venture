#include "common/android/apk_salvage.h"

#include "common/android/archive.h"
#include <miniz.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <fstream>
#include <regex>
#include <stdexcept>

namespace venture::android {
namespace {
constexpr std::uint32_t local_signature = 0x04034b50, central_signature = 0x02014b50,
                        end_signature = 0x06054b50;
// Members after the one a transfer stopped in can only be small: the space left must not hold
// more than signature files (MANIFEST.MF, CERT.SF, CERT.RSA and Oculus's OSIG of a 2016 build
// take 10 to 30 KiB).
constexpr std::uint64_t unseen_limit = 256 * 1024;

std::uint16_t u16(const std::uint8_t *p) { return std::uint16_t(p[0] | p[1] << 8); }
std::uint32_t u32(const std::uint8_t *p) { return u16(p) | std::uint32_t(u16(p + 2)) << 16; }
void put16(std::string &out, std::uint32_t v) {
  out += char(v & 0xff);
  out += char(v >> 8 & 0xff);
}
void put32(std::string &out, std::uint32_t v) {
  put16(out, v & 0xffff);
  put16(out, v >> 16);
}
bool certificate(std::string_view name) {
  static const std::regex pattern("META-INF/[^/]+\\.(RSA|DSA|EC)", std::regex::icase);
  return std::regex_match(name.begin(), name.end(), pattern);
}
// Libraries Venture never loads: it runs the ARM builds of a game.
bool foreign_library(std::string_view name) {
  if (!name.starts_with("lib/")) return false;
  const auto abi = name.substr(4, name.find('/', 4) - 4);
  return abi != "armeabi-v7a" && abi != "arm64-v8a" && abi != "armeabi" && name.find('/', 4) != name.npos;
}
bool runnable_library(std::string_view name) {
  return name.starts_with("lib/") && !foreign_library(name) && name.find('/', 4) != name.npos;
}
struct Local {
  std::string name;
  std::uint16_t version, flags, method, time, date;
  std::uint32_t crc, compressed, uncompressed;
  std::uint64_t offset;
};
}  // namespace

Salvage salvage_truncated_apk(const fs::path &part, std::uint64_t declared, const fs::path &out,
                              const std::vector<Member> &extra) {
  Salvage result;
  std::ifstream in(part, std::ios::binary);
  if (!in) return result.reason = "the partial file cannot be read", result;
  in.seekg(0, std::ios::end);
  const std::uint64_t have = std::uint64_t(in.tellg());
  if (!have || have >= declared) return result.reason = "the file is not partial", result;
  std::vector<Local> members;
  std::uint64_t at = 0, end = 0;
  for (;;) {
    std::array<std::uint8_t, 30> header{};
    if (at + header.size() > have) break;
    in.seekg(std::streamoff(at));
    in.read(reinterpret_cast<char *>(header.data()), header.size());
    if (!in || u32(header.data()) != local_signature) {
      if (u32(header.data()) == central_signature)
        return result.reason = "the central directory arrived; the file is not cut short", result;
      return result.reason = "the file is not a ZIP archive", result;
    }
    Local m{{}, u16(&header[4]), u16(&header[6]), u16(&header[8]), u16(&header[10]),
            u16(&header[12]), u32(&header[14]), u32(&header[18]), u32(&header[22]), at};
    const auto name_size = u16(&header[26]), extra_size = u16(&header[28]);
    if (at + 30 + name_size > have) break;
    m.name.resize(name_size);
    in.read(m.name.data(), name_size);
    if (m.flags & 8) return result.reason = "members carry data descriptors", result;
    if (m.compressed == 0xffffffffu || m.uncompressed == 0xffffffffu)
      return result.reason = "the archive is ZIP64", result;
    const auto data_end = at + 30 + name_size + extra_size + std::uint64_t(m.compressed);
    if (data_end > have) {
      result.lost = m.name;
      // What the rest of the file holds besides this member: its central directory record and
      // the records of the members that arrived, the end record, and unseen members.
      std::uint64_t directory = 22 + 46 + m.name.size();
      for (const auto &kept : members) directory += 46 + kept.name.size();
      if (data_end + directory > declared)
        return result.reason = "the stopped member's size does not fit the file", result;
      if (declared - data_end - directory > unseen_limit)
        return result.reason = "more than signature files may follow " + m.name, result;
      break;
    }
    members.push_back(std::move(m));
    at = end = data_end;
  }
  if (result.lost.empty()) return result.reason = "the transfer did not stop inside a member", result;
  if (!foreign_library(result.lost) && !result.lost.starts_with("META-INF/"))
    return result.reason = "the transfer stopped in " + result.lost + ", which the game needs", result;
  const auto has = [&](std::string_view name) {
    return std::ranges::any_of(members, [&](const Local &m) { return m.name == name; });
  };
  if (!has("AndroidManifest.xml") || !has("classes.dex"))
    return result.reason = "the manifest or code did not arrive", result;
  const bool libraries = std::ranges::any_of(members, [](const Local &m) { return m.name.starts_with("lib/"); });
  if (libraries && !std::ranges::any_of(members, [](const Local &m) { return runnable_library(m.name); }))
    return result.reason = "no ARM library arrived", result;

  std::ofstream o(out, std::ios::binary | std::ios::trunc);
  if (!o) return result.reason = "the rebuilt file cannot be written", result;
  in.seekg(0);
  std::vector<char> buffer(1 << 20);
  for (std::uint64_t left = end; left;) {
    const auto n = std::size_t(std::min<std::uint64_t>(left, buffer.size()));
    in.read(buffer.data(), std::streamsize(n));
    if (!in) return result.reason = "the partial file cannot be read", result;
    o.write(buffer.data(), std::streamsize(n));
    left -= n;
  }
  std::uint64_t offset = end;
  for (const auto &x : extra) {
    if (has(x.name) || x.data.size() > 0xffffffffu) continue;
    Local m{x.name, 20, 0, 0, 0, 0x21, std::uint32_t(mz_crc32(MZ_CRC32_INIT, x.data.data(), x.data.size())),
            std::uint32_t(x.data.size()), std::uint32_t(x.data.size()), offset};
    std::string header;
    put32(header, local_signature);
    put16(header, m.version);
    put16(header, m.flags);
    put16(header, m.method);
    put16(header, m.time);
    put16(header, m.date);
    put32(header, m.crc);
    put32(header, m.compressed);
    put32(header, m.uncompressed);
    put16(header, std::uint32_t(m.name.size()));
    put16(header, 0);
    header += m.name;
    o.write(header.data(), std::streamsize(header.size()));
    o.write(reinterpret_cast<const char *>(x.data.data()), std::streamsize(x.data.size()));
    offset += header.size() + x.data.size();
    members.push_back(std::move(m));
  }
  if (members.size() > 0xffff || offset > 0xffffffffu)
    return result.reason = "the archive is too large for a plain ZIP", result;
  std::string directory;
  for (const auto &m : members) {
    put32(directory, central_signature);
    put16(directory, m.version);
    put16(directory, m.version);
    put16(directory, m.flags);
    put16(directory, m.method);
    put16(directory, m.time);
    put16(directory, m.date);
    put32(directory, m.crc);
    put32(directory, m.compressed);
    put32(directory, m.uncompressed);
    put16(directory, std::uint32_t(m.name.size()));
    put16(directory, 0);  // extra
    put16(directory, 0);  // comment
    put16(directory, 0);  // disk
    put16(directory, 0);  // internal attributes
    put32(directory, 0);  // external attributes
    put32(directory, std::uint32_t(m.offset));
    directory += m.name;
  }
  const auto directory_size = std::uint32_t(directory.size());
  put32(directory, end_signature);
  put16(directory, 0);
  put16(directory, 0);
  put16(directory, std::uint32_t(members.size()));
  put16(directory, std::uint32_t(members.size()));
  put32(directory, directory_size);
  put32(directory, std::uint32_t(offset));
  put16(directory, 0);
  o.write(directory.data(), std::streamsize(directory.size()));
  o.close();
  if (!o) return result.reason = "the rebuilt file cannot be written", result;
  result.ok = true;
  result.size = offset + directory.size();
  result.members = members.size();
  return result;
}

std::vector<Member> signing_members(const fs::path &apk) {
  std::vector<Member> out;
  Archive archive(apk);
  for (const auto &e : archive.entries())
    if (certificate(e.name)) out.push_back({e.name, archive.read(e, 1 << 20)});
  return out;
}

std::vector<Member> signing_members(
    std::uint64_t size, const std::function<std::string(std::uint64_t, std::uint64_t)> &fetch) {
  std::vector<Member> out;
  const auto tail_size = std::min<std::uint64_t>(size, 22 + 0xffff);
  const auto tail = fetch(size - tail_size, tail_size);
  const auto *t = reinterpret_cast<const std::uint8_t *>(tail.data());
  std::size_t eocd = tail.npos;
  for (std::size_t i = tail.size() >= 22 ? tail.size() - 22 + 1 : 0; i-- > 0;)
    if (u32(t + i) == end_signature) {
      eocd = i;
      break;
    }
  if (eocd == tail.npos) throw std::runtime_error("APK end record not found");
  const std::uint64_t directory_size = u32(t + eocd + 12), directory_offset = u32(t + eocd + 16);
  if (directory_offset + directory_size > size || directory_size > 16 * 1024 * 1024)
    throw std::runtime_error("APK central directory out of range");
  const auto directory = fetch(directory_offset, directory_size);
  const auto *d = reinterpret_cast<const std::uint8_t *>(directory.data());
  for (std::size_t at = 0; at + 46 <= directory.size() && u32(d + at) == central_signature;) {
    const auto method = u16(d + at + 10);
    const std::uint32_t crc = u32(d + at + 16), compressed = u32(d + at + 20), uncompressed = u32(d + at + 24);
    const auto name_size = u16(d + at + 28), extra_size = u16(d + at + 30), comment_size = u16(d + at + 32);
    const std::uint64_t local = u32(d + at + 42);
    if (at + 46 + name_size > directory.size()) break;
    std::string name(directory.data() + at + 46, name_size);
    at += 46 + name_size + extra_size + comment_size;
    if (!certificate(name) || !uncompressed || compressed > (1 << 20) || uncompressed > (1 << 20)) continue;
    const auto header = fetch(local, 30);
    const auto *h = reinterpret_cast<const std::uint8_t *>(header.data());
    if (u32(h) != local_signature) throw std::runtime_error("APK member header not found");
    const auto data = fetch(local + 30 + u16(h + 26) + u16(h + 28), std::max<std::uint32_t>(compressed, 1));
    std::vector<std::uint8_t> bytes(uncompressed);
    if (method == 0 && compressed == uncompressed) {
      std::copy_n(data.begin(), uncompressed, bytes.begin());
    } else if (method == 8) {
      if (tinfl_decompress_mem_to_mem(bytes.data(), bytes.size(), data.data(), compressed, 0) != uncompressed)
        throw std::runtime_error("APK certificate member does not inflate");
    } else {
      continue;
    }
    if (mz_crc32(MZ_CRC32_INIT, bytes.data(), bytes.size()) != crc)
      throw std::runtime_error("APK certificate member fails its CRC");
    out.push_back({std::move(name), std::move(bytes)});
  }
  return out;
}
}  // namespace venture::android
