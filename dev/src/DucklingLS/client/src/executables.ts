import * as fs from "fs";
import * as os from "os";
import * as path from "path";

/**
 * Expands a leading `~`, which VS Code does not do for configuration values.
 */
export function resolveExecutablePath(configured: string): string {
	const trimmed = configured.trim();
	if (trimmed === "~") return os.homedir();
	if (trimmed.startsWith("~/")) return path.join(os.homedir(), trimmed.slice(2));
	return trimmed;
}

/**
 * Whether the executable is a path rather than a bare name.
 *
 * A bare name is looked up on the PATH when it is spawned, so `fs.existsSync` cannot tell
 * whether it exists; only a path can be checked up front.
 */
export function isPath(executable: string): boolean {
	return executable.includes(path.sep) || executable.includes("/");
}

/**
 * Whether the executable is a path that points at nothing.
 *
 * Always false for a bare name: the spawn reports a missing one.
 */
export function isMissingPath(executable: string): boolean {
	return isPath(executable) && !fs.existsSync(executable);
}
