import * as cp from "child_process";
import * as path from "path";
import { promisify } from "util";

import * as vscode from "vscode";

import { isMissingPath, resolveExecutablePath } from "./executables";
import { SECTION } from "./settings";

/** The `type` of a Duckling launch configuration, kept as is so existing `launch.json` files work. */
const DEBUG_TYPE = "ducklingdebug";

const DEFAULT_VM_PATH = "VM";
const DEFAULT_COMPILER_PATH = "duckc";

const execFile = promisify(cp.execFile);

/**
 * The `VM` binary, resolved from `vmExecutablePath`. It runs the program and is the debug adapter.
 */
function vmExecutable(): string {
	return resolveExecutablePath(
		vscode.workspace.getConfiguration(SECTION).get<string>("vmExecutablePath", DEFAULT_VM_PATH)
	);
}

/**
 * The `duckc` binary, resolved from `compilerExecutablePath`. It compiles a `.dk` file before launch.
 */
function compilerExecutable(): string {
	return resolveExecutablePath(
		vscode.workspace
			.getConfiguration(SECTION)
			.get<string>("compilerExecutablePath", DEFAULT_COMPILER_PATH)
	);
}

/**
 * Shows an error and returns false when the configured binary is a path that does not exist.
 */
function checkExecutable(executable: string, name: string, setting: string): boolean {
	if (!isMissingPath(executable)) return true;
	vscode.window.showErrorMessage(
		`Duckling: no ${name} binary at ${executable}. Point ${SECTION}.${setting} at it.`
	);
	return false;
}

/**
 * Compiles a single `.dk` file into a DVM package next to it, the input the debug adapter loads.
 *
 * Shows the compiler output and returns false on failure.
 */
async function compileFile(compiler: string, file: string): Promise<boolean> {
	const parsed = path.parse(file);
	try {
		await execFile(
			compiler,
			["compile_package", "-n", "main", parsed.base, "--dvm-backend"],
			{ cwd: parsed.dir, maxBuffer: 64 * 1024 * 1024 }
		);
		return true;
	} catch (error: any) {
		if (error.code === "ENOENT") {
			vscode.window.showErrorMessage(
				`Duckling: cannot run ${compiler}. Put duckc on the PATH, or point ` +
				`${SECTION}.compilerExecutablePath at it.`
			);
			return false;
		}
		const log = error.stderr ? error.stderr.toString() : error.message;
		vscode.window.showErrorMessage(`Duckling compilation failed:\n${log}`);
		return false;
	}
}

class DucklingConfigurationProvider implements vscode.DebugConfigurationProvider {
	provideDebugConfigurations(): vscode.ProviderResult<vscode.DebugConfiguration[]> {
		return [
			{
				type: DEBUG_TYPE,
				request: "launch",
				name: "Duckling: Launch Current File",
				program: "${file}"
			}
		];
	}

	/** Fills in a launch of the current file when there is no `launch.json`. */
	resolveDebugConfiguration(
		_folder: vscode.WorkspaceFolder | undefined,
		config: vscode.DebugConfiguration
	): vscode.ProviderResult<vscode.DebugConfiguration> {
		if (!config.type && !config.request && !config.name && vscode.window.activeTextEditor) {
			config.type = DEBUG_TYPE;
			config.name = "Launch DuckVM";
			config.request = "launch";
			config.program = "${file}";
		}
		return config;
	}

	/**
	 * Checks the binaries and compiles a `.dk` program; returns undefined, which cancels the
	 * launch, when either fails. A `.dbc` program is passed to the VM as is.
	 */
	async resolveDebugConfigurationWithSubstitutedVariables(
		_folder: vscode.WorkspaceFolder | undefined,
		config: vscode.DebugConfiguration
	): Promise<vscode.DebugConfiguration | undefined> {
		if (!config.program) {
			vscode.window.showErrorMessage("Duckling: no program specified to debug.");
			return undefined;
		}

		if (!checkExecutable(vmExecutable(), "VM", "vmExecutablePath")) return undefined;

		if (path.extname(config.program) === ".dk") {
			const compiler = compilerExecutable();
			if (!checkExecutable(compiler, "duckc", "compilerExecutablePath")) return undefined;
			if (!(await compileFile(compiler, config.program))) return undefined;
		}

		return config;
	}
}

class DucklingAdapterFactory implements vscode.DebugAdapterDescriptorFactory {
	/** Runs `VM debug_adapter`, which speaks DAP over stdio and runs the program in-process. */
	createDebugAdapterDescriptor(): vscode.ProviderResult<vscode.DebugAdapterDescriptor> {
		return new vscode.DebugAdapterExecutable(vmExecutable(), ["debug_adapter"]);
	}
}

/**
 * Logs every DAP message to an output channel while `trace.debugAdapter` is on.
 *
 * The setting is read when a session starts, so turning it on applies to the next session.
 */
class DucklingTrackerFactory implements vscode.DebugAdapterTrackerFactory {
	private channel: vscode.OutputChannel | undefined;

	constructor(private readonly context: vscode.ExtensionContext) {}

	createDebugAdapterTracker(): vscode.ProviderResult<vscode.DebugAdapterTracker> {
		const enabled = vscode.workspace
			.getConfiguration(SECTION)
			.get<boolean>("trace.debugAdapter", false);
		if (!enabled) return undefined;

		if (!this.channel) {
			this.channel = vscode.window.createOutputChannel("DuckVM Debug Protocol");
			this.context.subscriptions.push(this.channel);
		}
		const channel = this.channel;

		return {
			onWillReceiveMessage: message =>
				channel.appendLine(`\n---> VS Code to DA:\n${JSON.stringify(message, null, 2)}`),
			onDidSendMessage: message =>
				channel.appendLine(`\n<--- DA to VS Code:\n${JSON.stringify(message, null, 2)}`),
			onError: error => channel.appendLine(`\n!!! DA Error: ${error.message}`),
			onExit: (code, signal) =>
				channel.appendLine(`\n=== DA exited with code: ${code}, signal: ${signal} ===`)
		};
	}
}

/**
 * Starts a launch of the file the command was invoked on, or of the active editor's file.
 */
function launchFile(uri: vscode.Uri | undefined, noDebug: boolean): void {
	const target = uri || vscode.window.activeTextEditor?.document.uri;
	if (!target) return;

	vscode.debug.startDebugging(undefined, {
		type: DEBUG_TYPE,
		name: noDebug ? "Duckling: Run Active File" : "Duckling: Debug Active File",
		request: "launch",
		program: target.fsPath,
		noDebug
	});
}

/**
 * Registers the `ducklingdebug` debugger and the Run/Debug file commands.
 *
 * Independent of the language server: it works with `duck_ls` turned off or missing.
 */
export function registerDebugger(context: vscode.ExtensionContext): void {
	context.subscriptions.push(
		vscode.debug.registerDebugConfigurationProvider(
			DEBUG_TYPE,
			new DucklingConfigurationProvider(),
			vscode.DebugConfigurationProviderTriggerKind.Dynamic
		),
		vscode.debug.registerDebugAdapterDescriptorFactory(DEBUG_TYPE, new DucklingAdapterFactory()),
		vscode.debug.registerDebugAdapterTrackerFactory(
			DEBUG_TYPE,
			new DucklingTrackerFactory(context)
		),
		vscode.commands.registerCommand("ducklingdebug.runFile", (uri?: vscode.Uri) =>
			launchFile(uri, true)
		),
		vscode.commands.registerCommand("ducklingdebug.debugFile", (uri?: vscode.Uri) =>
			launchFile(uri, false)
		)
	);
}
