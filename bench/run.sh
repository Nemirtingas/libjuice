#!/bin/bash
# Usage: bench/run.sh <libjuice master source dir>
# Prints a Markdown table comparing master and this branch, juice_send() and juice_send_batch()
set -e

native_path() {
	if command -v cygpath >/dev/null; then cygpath -m "$1"; else echo "$1"; fi
}

ROOT=$(native_path "$(cd "$(dirname "$0")/.." && pwd)")
MASTER=$(native_path "$(cd "$1" && pwd)")

GENERATOR=()
if [ "$RUNNER_OS" = Windows ]; then
	GENERATOR=(-G "NMake Makefiles")
fi

build() {
	local dir=$1 source=$2
	shift 2
	cmake -S "$ROOT/bench" -B "$dir" -DCMAKE_BUILD_TYPE=Release -DJUICE_SOURCE_DIR="$source" \
		"${GENERATOR[@]}" "$@" >&2
	cmake --build "$dir" >&2
}

build build-master "$MASTER" -DJUICE_NO_BATCH_API=ON
build build-branch "$ROOT"
labels=("master" "branch")
dirs=("build-master" "build-branch")
if [ "$RUNNER_OS" = Windows ]; then
	build build-branch-no-uso "$ROOT" -DDISABLE_UDP_SEND_OFFLOAD=ON
	labels+=("branch without USO")
	dirs+=("build-branch-no-uso")
fi

echo "| Build | API | Size (bytes) | kdatagrams/s | Mbit/s | Sender CPU ns/datagram | Delivered |"
echo "|---|---|---|---|---|---|---|"
for i in "${!labels[@]}"; do
	"${dirs[$i]}/bench" "${labels[$i]}"
done
