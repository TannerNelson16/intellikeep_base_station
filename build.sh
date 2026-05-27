#!/usr/bin/env bash
set -euo pipefail

PROJECT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "${PROJECT_DIR}"

if [[ $# -eq 0 ]]; then
  set -- build
fi

export PATH="${HOME}/.local/bin:${PATH}"
unset IDF_PYTHON_ENV_PATH

LOCAL_TOOLS_DIR="$(cd "${PROJECT_DIR}/../../../cache/espressif" 2>/dev/null && pwd || true)"
WORKSPACE_INIT="${PROJECT_DIR}/../../../init-idf.sh"

IDF_CANDIDATES=(
  "${PROJECT_DIR}/esp-idf-v5.5.1/esp-idf-v5.5.1"
  "${IDF_PATH:-}"
  "${PROJECT_DIR}/esp-idf"
  "/opt/esp-idf"
  "/home/abc/esp/esp-idf"
)

for candidate in "${IDF_CANDIDATES[@]}"; do
  if [[ -n "${candidate}" && -f "${candidate}/export.sh" ]]; then
    export IDF_PATH="${candidate}"
    break
  fi
done

if [[ -f "${WORKSPACE_INIT}" ]]; then
  . "${WORKSPACE_INIT}" >/dev/null
else
  if [[ -z "${IDF_PATH:-}" || ! -f "${IDF_PATH}/export.sh" ]]; then
    printf 'Unable to find ESP-IDF export.sh for %s\n' "${PROJECT_DIR}" >&2
    exit 1
  fi

  TOOLS_CANDIDATES=(
    "${IDF_TOOLS_PATH:-}"
    "${HOME}/.espressif"
    "${LOCAL_TOOLS_DIR}"
  )

  for candidate in "${TOOLS_CANDIDATES[@]}"; do
    if [[ -n "${candidate}" && -d "${candidate}" ]]; then
      export IDF_TOOLS_PATH="${candidate}"
      if [[ -d "${IDF_TOOLS_PATH}/python_env" ]]; then
        export IDF_PYTHON_ENV_PATH="${IDF_TOOLS_PATH}/python_env"
      fi
      break
    fi
  done

  . "${IDF_PATH}/export.sh"
fi

cache_file="${PROJECT_DIR}/build/CMakeCache.txt"
if [[ -f "${cache_file}" ]]; then
  cached_project_dir="$(
    awk -F= '/^CMAKE_HOME_DIRECTORY:INTERNAL=/{print $2; exit}' "${cache_file}"
  )"
  if [[ -n "${cached_project_dir}" && "${cached_project_dir}" != "${PROJECT_DIR}" ]]; then
    printf 'Build directory was configured for %s; running fullclean for %s\n' \
      "${cached_project_dir}" "${PROJECT_DIR}"
    idf.py fullclean
  fi
fi

idf.py "$@"
