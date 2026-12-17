#!/usr/bin/env bash
# Runs a command in a CI container with a persistent compiler cache, and
# reports the host's peak memory use when it ends.
#
#   scripts/ci_docker_run.sh <ccache dir> docker compose run --rm ci ...
#   scripts/ci_docker_run.sh <ccache dir> docker run --rm IMAGE ...
#
# The ccache directory (restored and saved by actions/cache) is mounted at
# /ccache. CMAKE_<LANG>_COMPILER_LAUNCHER puts ccache in front of every
# compiler a fresh CMake tree uses (CI_COMPILER_LAUNCHER=0 leaves it out),
# and `le` uses ccache whenever it's on PATH (or in `le toolchain`'s
# environment). BUILD_JOBS (default 3) caps the build's jobs. CCACHE_BASEDIR=/ with
# CCACHE_NOHASHDIR hashes paths relative to the build directory, so a tree
# under a fresh temporary directory (le's integration test) still hits.
set -euo pipefail

ccache_dir=$1
shift
mkdir -p "${ccache_dir}"
cache_env=(-v "${ccache_dir}:/ccache"
           -e CCACHE_DIR=/ccache -e CCACHE_MAXSIZE="${CCACHE_MAXSIZE:-2G}"
           -e CCACHE_BASEDIR=/ -e CCACHE_NOHASHDIR=1
           -e BUILD_JOBS="${BUILD_JOBS:-3}" -e LE_BUILD_JOBS="${BUILD_JOBS:-3}")
# Only where ccache is on the image's PATH: on a bare image `le toolchain`
# brings its own, which `le` passes to CMake itself.
if [[ ${CI_COMPILER_LAUNCHER:-1} == 1 ]]; then
    cache_env+=(-e CMAKE_C_COMPILER_LAUNCHER=ccache -e CMAKE_CXX_COMPILER_LAUNCHER=ccache)
fi

# Splice the cache options in after `docker compose run` / `docker run`.
command=()
spliced=0
for arg in "$@"; do
    command+=("${arg}")
    if [[ ${spliced} == 0 && ${arg} == run ]]; then
        command+=("${cache_env[@]}")
        spliced=1
    fi
done
[[ ${spliced} == 1 ]] || { echo "ci_docker_run.sh: no 'run' in the command" >&2; exit 2; }

peak_file=$(mktemp)
echo 0 > "${peak_file}"
( while true; do
      used=$(free -m | awk '/^Mem:/ {print $3}')
      if (( used > $(cat "${peak_file}") )); then echo "${used}" > "${peak_file}"; fi
      sleep 5
  done ) &
sampler=$!

status=0
"${command[@]}" || status=$?
kill "${sampler}" 2>/dev/null || true
echo "Peak memory used on the runner: $(cat "${peak_file}") MiB of $(free -m | awk '/^Mem:/ {print $2}') MiB"
rm -f "${peak_file}"
exit "${status}"
