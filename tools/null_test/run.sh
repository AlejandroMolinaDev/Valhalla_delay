#!/usr/bin/env bash
# Null test (and optional CPU benchmark) of source/dsp against a git reference.
#
#   run.sh [--bench] <reference-git-ref> [new-source-dir]
#
# <new-source-dir> is a tree containing source/dsp (default: the repository root).
# Environment: CXX (default g++), THRESHOLD_DB (default -120), TMPDIR (the
# renders need about 1.5 GB there).
set -euo pipefail

script_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
repo_root="$(cd "$script_dir/../.." && pwd)"
export CXX="${CXX:-g++}"

usage() { echo "usage: run.sh [--bench] <reference-git-ref> [new-source-dir]" >&2; exit 2; }

bench=0
args=()
for a in "$@"; do
    case "$a" in
        --bench) bench=1 ;;
        -*) usage ;;
        *) args+=("$a") ;;
    esac
done
[[ ${#args[@]} -ge 1 && ${#args[@]} -le 2 ]] || usage
ref="${args[0]}"
new_root="$(cd "${args[1]:-$repo_root}" && pwd)"
[[ -d "$new_root/source/dsp" ]] || { echo "no source/dsp in $new_root" >&2; exit 2; }

tmp="$(mktemp -d)"
cleanup() {
    git -C "$repo_root" worktree remove --force "$tmp/ref" >/dev/null 2>&1 || true
    rm -rf "$tmp"
}
trap cleanup EXIT
trap 'exit 130' INT TERM

git -C "$repo_root" worktree add --detach "$tmp/ref" "$ref" >/dev/null

flags=(-O3 -DNDEBUG -std=c++20 -ffp-contract=off -pthread)

# build_lib <source-root> <object-dir>: compiles source/dsp, at most 4 jobs.
build_lib() {
    local root="$1" obj="$2"
    mkdir -p "$obj"
    (cd "$root" && find source/dsp -name '*.cpp' -print0) \
        | xargs -0 -P 4 -I{} bash -c 'o="${2//\//_}"; "$CXX" -O3 -DNDEBUG -std=c++20 -ffp-contract=off -pthread -I"$1/source" -c "$1/$2" -o "$3/${o%.cpp}.o"' _ "$root" {} "$obj"
}

# link <source-root> <object-dir> <program.cpp> <output>
link() {
    "$CXX" "${flags[@]}" -I"$1/source" "$3" "$2"/*.o -o "$4"
}

echo "building reference ($ref) and new ($new_root)..."
build_lib "$tmp/ref" "$tmp/obj_ref"
build_lib "$new_root" "$tmp/obj_new"
for v in ref new; do
    root="$tmp/ref"
    [[ $v == new ]] && root="$new_root"
    link "$root" "$tmp/obj_$v" "$script_dir/NullRender.cpp" "$tmp/null_render_$v"
    if ((bench)); then
        link "$root" "$tmp/obj_$v" "$script_dir/CpuBench.cpp" "$tmp/cpu_bench_$v"
    fi
done
"$CXX" "${flags[@]}" "$script_dir/NullCompare.cpp" -o "$tmp/null_compare"

"$tmp/null_render_ref" "$tmp/render_ref"
"$tmp/null_render_new" "$tmp/render_new"
status=0
"$tmp/null_compare" "$tmp/render_ref" "$tmp/render_new" --threshold-db "${THRESHOLD_DB:--120}" || status=$?

if ((bench)); then
    echo
    echo "=== CPU: reference ($ref) ==="
    "$tmp/cpu_bench_ref"
    echo
    echo "=== CPU: new ==="
    "$tmp/cpu_bench_new"
fi
exit "$status"
