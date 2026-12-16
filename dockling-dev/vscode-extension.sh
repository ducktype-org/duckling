#!/usr/bin/env bash
# Builds the Duckling VS Code extension (dev/src/DucklingLS) from this checkout and installs it into
# the container's VS Code server, so the extension always matches the checkout.
#
# postAttachCommand of both devcontainers, so it runs whenever VS Code opens or reloads a window. It
# rebuilds only when the extension's files changed since the last install, or when the installed
# version is not the one in package.json. After a rebuild, "Developer: Reload Window" loads it.
#
# Usage: vscode-extension.sh [--force]    (--force: rebuild and reinstall anyway)

set -euo pipefail

repo="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd -P)"
ext_rel="dev/src/DucklingLS"
ext_dir="$repo/$ext_rel"
state_dir="${XDG_CACHE_HOME:-$HOME/.cache}/duckling-extension"
stamp="$state_dir/sources.sha256"

force=false
if [[ "${1:-}" == "--force" ]]; then
	force=true
fi

mkdir -p "$state_dir"
# Two windows attaching at once: the second waits, then finds the extension up to date.
exec 9>"$state_dir/lock"
flock 9

# The CLI of the VS Code server that is running in this container (several versions can be installed).
server_dir="$(ps -eo args | sed -n 's|^\(/[^ ]*\)/node [^ ]*/out/server-main\.js.*|\1|p' | head -n 1)"
cli="$server_dir/bin/code-server"
if [[ -z "$server_dir" || ! -x "$cli" ]]; then
	echo "vscode-extension: no running VS Code server found, nothing installed." >&2
	exit 1
fi

# The same vsce as the duckling_ls_publish workflow, which packages the published extension.
vsce_version="$(sed -n 's/^ *VSCE_VERSION: *\([^ ]*\).*/\1/p' "$repo/.github/workflows/duckling_ls_publish.yml")"
if [[ -z "$vsce_version" ]]; then
	echo "vscode-extension: VSCE_VERSION not found in .github/workflows/duckling_ls_publish.yml." >&2
	exit 1
fi

name="$(node -p "require('$ext_dir/package.json').name")"
version="$(node -p "require('$ext_dir/package.json').version")"
id="$(node -p "require('$ext_dir/package.json').publisher").$name"

# The extension's files as they are in the working tree (tracked and new, not ignored; tracked files
# deleted in the working tree are skipped), plus vsce.
sources="$(
	{
		git -C "$repo" ls-files -co --exclude-standard -z -- "$ext_rel" |
			while IFS= read -r -d '' file; do
				if [[ -e "$repo/$file" ]]; then
					(cd "$repo" && sha256sum -- "$file")
				fi
			done
		echo "vsce $vsce_version"
	} | sha256sum | cut -d ' ' -f 1
)"

if ! $force && [[ "$(cat "$stamp" 2>/dev/null)" == "$sources" ]] &&
	"$cli" --list-extensions --show-versions 2>/dev/null | grep -qixF "$id@$version"; then
	echo "vscode-extension: $id $version is up to date."
	exit 0
fi

echo "vscode-extension: building $id $version from $ext_rel..."
vsix="$state_dir/$name-$version.vsix"
(
	cd "$ext_dir"
	npm install --no-audit --no-fund
	# Runs the vscode:prepublish script, which compiles the client.
	npx --yes "@vscode/vsce@$vsce_version" package --out "$vsix"
) </dev/null
"$cli" --install-extension "$vsix" --force
echo "$sources" >"$stamp"
echo "vscode-extension: installed $id $version. Run \"Developer: Reload Window\" to load it."
