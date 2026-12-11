# Data tables kept in Venture's own satellite repositories, compiled into the
# build. Each is pinned to a commit and the SHA-256 of its file; configure
# downloads it once per machine into the shared fetch cache (or this tree).
# tools/pin_satellite.py moves a pin to the repository's newest commit.
# VENTURE_<NAME>_FILE builds against a local file instead (an edited checkout).

set(VENTURE_EYE_SCALE_REPO "Villagers654/venture-eye-scale")
set(VENTURE_EYE_SCALE_COMMIT "c735e858e00217e25814b830e85687cd31653bde")
set(VENTURE_EYE_SCALE_SHA256 "b7eced89c7468d14b9dc72864bc6fe8ba4f668be207c075dc0fe00f3713bc0e5")

set(VENTURE_STEAM_ART_REPO "Villagers654/venture-steam-art")
set(VENTURE_STEAM_ART_COMMIT "fa8f622fa388b25b9df77e388b1169b762b839ba")
set(VENTURE_STEAM_ART_SHA256 "2ff8d37cd44d9c9557781688b28e46620995fe6c970d3324958cd2fe3facbab3")

# Sets `out` to the path of `name`'s titles.json at its pinned commit.
function(venture_satellite_file out name)
  set(VENTURE_${name}_FILE "" CACHE FILEPATH "Local ${name} titles.json to build against (empty: the pinned commit)")
  if(VENTURE_${name}_FILE)
    set(${out} "${VENTURE_${name}_FILE}" PARENT_SCOPE)
    return()
  endif()
  set(repo "${VENTURE_${name}_REPO}")
  set(commit "${VENTURE_${name}_COMMIT}")
  set(sha "${VENTURE_${name}_SHA256}")
  string(REGEX REPLACE ".*/" "" short "${repo}")
  if(VENTURE_FETCH_CACHE_DIR)
    set(dir "${VENTURE_FETCH_CACHE_DIR}/${short}-${commit}")
  else()
    set(dir "${CMAKE_BINARY_DIR}/_satellite/${short}-${commit}")
  endif()
  file(TO_CMAKE_PATH "${dir}" dir)
  set(file "${dir}/titles.json")
  if(EXISTS "${file}")
    file(SHA256 "${file}" have)
    if(have STREQUAL sha)
      set(${out} "${file}" PARENT_SCOPE)
      return()
    endif()
  endif()
  string(RANDOM LENGTH 8 tag)
  file(DOWNLOAD "https://raw.githubusercontent.com/${repo}/${commit}/titles.json" "${file}.${tag}.part"
    EXPECTED_HASH SHA256=${sha} STATUS status TLS_VERIFY ON)
  list(GET status 0 code)
  if(NOT code EQUAL 0)
    file(REMOVE "${file}.${tag}.part")
    list(GET status 1 why)
    message(FATAL_ERROR "${repo}@${commit} titles.json could not be downloaded (${why}). "
      "Set VENTURE_${name}_FILE to a local copy to build offline.")
  endif()
  file(RENAME "${file}.${tag}.part" "${file}")
  set(${out} "${file}" PARENT_SCOPE)
endfunction()
