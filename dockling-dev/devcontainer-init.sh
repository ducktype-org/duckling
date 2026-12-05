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
# the markers, so the next start applies it again. The machine settings they guard are moved aside,
# not deleted: anything set by hand in "Remote [Dev Container]" settings stays in the backup. User
# settings and extensions installed by hand are not touched.
machine="$home_dir/.vscode-server/data/Machine"
marker="$machine/.writeMachineSettingsMarker"
if [[ -e "$marker" && "$config" -nt "$marker" ]]; then
	echo "devcontainer.json changed since VS Code last applied it: its settings and extensions will be applied again."
	if [[ -e "$machine/settings.json" ]]; then
		backup="$machine/settings.json.bak-$(date +%Y%m%d-%H%M%S)"
		mv -- "$machine/settings.json" "$backup"
		echo "Previous container machine settings saved as $backup"
	fi
	rm -f -- "$marker" "$machine/.installExtensionsMarker"
fi
