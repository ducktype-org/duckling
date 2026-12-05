#!/usr/bin/env bash
# initializeCommand of both devcontainers: runs on the host before the container is created or
# started. Usage: devcontainer-init.sh <path of the devcontainer.json in use>

set -euo pipefail

config="$1"
home_dir="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)/home"

mkdir -p "$home_dir"

# VS Code applies devcontainer.json's "settings" (as machine settings) and installs its
# "extensions" only once per $HOME, guarded by these marker files. dockling-dev/home is the
# container's $HOME and survives rebuilds, so a changed devcontainer.json never reached a container
# that had been created before: no new settings, no new extensions. When the config is newer than
# the markers, drop them and the machine settings they guard, so the next start applies it again.
# (Settings changed by hand in "Remote [Dev Container]" settings are lost then; user settings stay.)
machine="$home_dir/.vscode-server/data/Machine"
marker="$machine/.writeMachineSettingsMarker"
if [[ -e "$marker" && "$config" -nt "$marker" ]]; then
	echo "devcontainer.json changed since VS Code last applied it: its settings and extensions will be applied again."
	rm -f -- "$marker" "$machine/.installExtensionsMarker" "$machine/settings.json"
fi
