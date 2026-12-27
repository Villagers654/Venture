#pragma once
#include "common/paths.h"
#include <functional>
#include <map>
#include <stop_token>
#include <stdexcept>
#include <vector>

namespace venture::http {
struct NetworkInterrupted : std::runtime_error {
  using std::runtime_error::runtime_error;
};
// The file server refuses the transfer itself, whatever part of the file it asks for: too many requests
// (HTTP 429), an expired session (401), or a page instead of the file. HTTP 403 is not among them,
// because it can also be the answer to a part the server doesn't have.
struct Refused : std::runtime_error {
  using std::runtime_error::runtime_error;
};
using Fields = std::vector<std::pair<std::string, std::string>>;
struct Response {
  long status = 0;
  std::string body;
  std::map<std::string, std::string> headers;
};
struct Url {
  std::string scheme, host, port, path, query, user, password;
};
// Points a libcurl handle at the system CA bundle. TLS is linked statically on
// Linux, so its compiled-in paths cannot match every distribution; this picks
// the first existing bundle ($SSL_CERT_FILE first). No-op on Windows.
void use_system_ca(void *curl);
Url parse_url(std::string_view url);
std::string encode(std::string_view text);
std::string decode(std::string_view text);
Fields query(std::string_view text);
std::string form(const Fields &fields);
bool domain(std::string_view host, std::string_view parent);
bool allowed_delivery(std::string_view url);
bool secure_binary(std::string_view url);
std::string with_delivery_token(std::string_view url, std::string_view token);
Response post(std::string_view url, const Fields &fields,
              std::stop_token stop = {}, const Fields &headers = {});
// Already encoded POST body, with its Content-Type in headers.
Response post_body(std::string_view url, std::string body, std::stop_token stop, const Fields &headers);
Response get_meta(std::string_view url, const Fields &headers,
                  std::stop_token stop = {});
// Explicit test transport; only the numeric loopback address can receive
// headers.
Response get_loopback(uint16_t port, std::string_view path,
                      const Fields &headers, std::stop_token stop = {});
Response post_loopback(uint16_t port, std::string_view path,
                       const Fields &fields, std::stop_token stop = {});
std::string get_public(std::string url, std::stop_token stop = {});
// A game's own ovr_HTTP_Get / ovr_HTTP_Post: any https URL without
// credentials in it, as the game could fetch itself. No account data, cookie
// or token is sent; redirects stay on https.
bool allowed_guest(std::string_view url);
Response get_guest(std::string url, std::stop_token stop = {});
Response post_guest(std::string url, std::stop_token stop = {});
// Venture's latest published release from GitHub's API; no account data is sent.
Response get_latest_release(std::stop_token stop = {});
// One page (1-based, newest first) of Venture's published releases, pre-releases
// included, for the experimental update channel; no account data is sent.
inline constexpr int kReleasesPerPage = 30;
Response get_releases(int page, std::stop_token stop = {});
// Maven Central's listing of Meta's VR OS Java SDK (com.meta.metavr:metavr-os-jsdk):
// each Horizon OS SDK release publishes it, so its newest version is the newest OS
// SDK. No account data is sent.
Response get_metavr_os_sdk(std::stop_token stop = {});
// A controller model of WebXR Input Profiles (npm @webxr-input-profiles/assets
// 1.0.20, pinned) from jsDelivr, for the Controls page: `path` names it within
// the package's dist/profiles ("valve-index/left.glb"). No account data is sent.
Response get_controller_model(std::string_view path, std::stop_token stop = {});
// OculusDB's public package lookup (oculusdb.rui2015.me): only the package
// name is sent, with no account data.
Response get_oculusdb_package(std::string_view package, std::stop_token stop = {});
std::string get_image(std::string url, std::stop_token stop = {});
// The file name a Meta delivery URL serves (its Content-Disposition), read
// with a one-byte range request; empty when the server names none.
std::string delivery_file_name(std::string url, std::stop_token stop = {});
// Bytes [offset, offset + length) of a Meta delivery file (at most 16 MiB), by a range request.
std::string delivery_range(std::string url, uint64_t offset, uint64_t length, std::stop_token stop = {});
struct RangeDecision {
  uint64_t offset, total;
};
// The message for a delivery or transfer the file server refused.
std::string refusal(long status, bool meta = true);
RangeDecision check_range(long status, uint64_t offset, uint64_t expected,
                          std::string_view content_range, uint64_t length);
// Whether curl's error `code` says that the connection could not be made or broke off; it may be back in
// a moment. A TLS handshake broke off if `os_error` (CURLINFO_OS_ERRNO) is a reset or an abort; another
// number there can be left over from an address of the host that was tried before. Anything else is not
// the user's network: a server that ends its answer too early but in good order (CURLE_PARTIAL_FILE,
// CURLE_GOT_NOTHING), a handshake the two sides can't agree on, a refused write.
bool connection_lost(int code, long os_error);
// Whether a server asked for the rest of a file sends none of it: no byte follows its 206, or it stays
// silent although the connection is up. A connection that breaks before any answer doesn't tell.
bool rest_withheld(int code, long status, bool connected);
using Progress = std::function<void(uint64_t done, uint64_t total)>;
void download(std::string url, const fs::path &destination, uint64_t expected,
              std::stop_token stop, const Progress &progress);
// Venture's own release files: https on github.com or githubusercontent.com only.
bool allowed_release(std::string_view url);
void download_release(std::string url, const fs::path &destination, uint64_t expected,
                      std::stop_token stop, const Progress &progress);
std::string get_release_text(std::string url, std::stop_token stop = {});
// Mod packages and mod loaders from where a mod's manifest says to get them
// (its dependencies' downloadIfMissing): https on the default port, with no
// credentials in the URL. No account data is sent.
bool allowed_mod_download(std::string_view url);
void download_mod(std::string url, const fs::path &destination, std::stop_token stop);
// download() from a server on the loopback address, for tests.
void download_loopback(uint16_t port, std::string_view path, const fs::path &destination, uint64_t expected,
                       std::stop_token stop, const Progress &progress);
} // namespace venture::http
