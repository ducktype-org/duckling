#!/usr/bin/env bash
# initializeCommand of both devcontainers: runs on the host before the container is created or
# started. Usage: devcontainer-init.sh <path of the devcontainer.json in use>

set -euo pipefail

config="$1"
home_dir="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)/home"

mkdir -p "$home_dir"

# VS Code applies devcontainer.json's "settings" (as machine settings) and installs its
# "extensions" only once per $HOME, guarded by these marker files. dockling-dev/home is the
# container's $HOME and survives rebuilds, so without this a rebuilt container would keep the
# settings and extensions of the first one.
#
# VS Code takes them from the container, which keeps the devcontainer.json it was created with, so
# only a container created after the change has the new ones. postCreateCommand copies the config
# of every new container to `.devcontainer-created.json`: while the config differs from that copy,
# the markers are removed on every start, until the container is rebuilt.
#
# The machine settings the markers guard are moved aside, not deleted: anything set by hand in
# "Remote [Dev Container]" settings stays in the backup. User settings and extensions installed by
# hand are not touched.
machine="$home_dir/.vscode-server/data/Machine"
marker="$machine/.writeMachineSettingsMarker"
created="$home_dir/.devcontainer-created.json"
if [[ -e "$marker" ]] && ! cmp -s "$config" "$created"; then
	echo "$config changed since the container was created: VS Code applies its settings and extensions again (the new ones only in a rebuilt container)."
	if [[ -e "$machine/settings.json" ]]; then
		# Unchanged since the last backup (a start that is not a rebuild): no second copy.
		# Not `${backups[-1]}`: macOS hosts run this with bash 3.2, which has no negative subscripts.
		shopt -s nullglob
		backups=("$machine"/settings.json.bak-*)
		if (( ${#backups[@]} )) && cmp -s "$machine/settings.json" "${backups[${#backups[@]}-1]}"; then
			rm -- "$machine/settings.json"
		else
			backup="$machine/settings.json.bak-$(date +%Y%m%d-%H%M%S)"
			mv -- "$machine/settings.json" "$backup"
			echo "Previous container machine settings saved as $backup"
		fi
	fi
	rm -f -- "$marker" "$machine/.installExtensionsMarker"
fi
