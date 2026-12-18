#!/usr/bin/env bash

set -euo pipefail

SCRIPT_DIR=$(dirname -- "${BASH_SOURCE[0]}")

# Rootless docker maps container root to the host user, so there the container runs as root
# (files it creates in mounted directories stay owned by you); see run.sh.
DEFAULT_USER=ubuntu
if [[ "$(docker info --format '{{.SecurityOptions}}' 2>/dev/null)" == *rootless* ]]; then
	echo "Detected rootless docker, changing default container user to root."
	DEFAULT_USER=root
fi

set -x

docker build \
	--build-arg UID="$(id -u)" \
	--build-arg GID="$(id -g)" \
	--build-arg DEFAULT_USER="$DEFAULT_USER" \
	-t dockling-dev \
	"$SCRIPT_DIR/image"
