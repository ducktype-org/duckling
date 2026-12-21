#!/usr/bin/env bash

set -euo pipefail

SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)"
PROJECT_DIR="$(cd "$SCRIPT_DIR/.." && pwd -P)"
HOME_DIR="$SCRIPT_DIR/home"

TTY_FLAGS=()
if [ -t 0 ]; then
	TTY_FLAGS=(-it)
fi

# Rootless docker maps container root to the host user, so run as root there -- like the
# rootless devcontainer -- whatever default user the image was built with. PERFMON only with
# rootful docker: under rootless docker it holds only in the container's user namespace, which
# perf cannot use.
CONTAINER_USER=ubuntu
CAPS=(--cap-add=SYS_PTRACE --cap-add=PERFMON)
if [[ "$(docker info --format '{{.SecurityOptions}}' 2>/dev/null)" == *rootless* ]]; then
	CONTAINER_USER=root
	CAPS=(--cap-add=SYS_PTRACE)
fi

set -x

mkdir -p "$HOME_DIR"

exec docker run "${TTY_FLAGS[@]}" --rm \
	--name dockling \
	--hostname dockling \
	--user "$CONTAINER_USER" \
	"${CAPS[@]}" \
	-v "$PROJECT_DIR:/duckling/" \
	-v "$HOME_DIR:/home/ubuntu/" \
	-v "$HOME/.ssh/:/home/ubuntu/.ssh/" dockling-dev "$@"
