import { ExtensionContext, commands, window, workspace } from "vscode";

import {
	LanguageClient,
	LanguageClientOptions,
	ServerOptions,
	TransportKind
} from "vscode-languageclient/node";

import { registerDebugger } from "./debugger";
import { isMissingPath, resolveExecutablePath } from "./executables";
import { SECTION } from "./settings";

const DEFAULT_EXECUTABLE_PATH = "~/.local/share/duckling/bin/duck_ls";

let client: LanguageClient | undefined;

/**
 * Starts duck_ls and connects to it over stdio, doing nothing when the server is turned off.
 *
 * Everything the extension contributes declaratively, syntax highlighting above all, is
 * independent of this, so a missing or disabled server leaves the editor usable.
 */
async function startClient(): Promise<void> {
	if (client) return;

	const configuration = workspace.getConfiguration(SECTION);
	if (!configuration.get<boolean>("enable", true)) return;

	const executable = resolveExecutablePath(
		configuration.get<string>("executablePath", DEFAULT_EXECUTABLE_PATH)
	);

	if (isMissingPath(executable)) {
		window.showErrorMessage(
			`Duckling: no duck_ls binary at ${executable}. Point ${SECTION}.executablePath at it, ` +
			`or set ${SECTION}.enable to false to use the extension without a language server.`
		);
		return;
	}

	const serverOptions: ServerOptions = {
		command: executable,
		transport: TransportKind.stdio
	};

	const clientOptions: LanguageClientOptions = {
		documentSelector: [{ scheme: "file", language: "duckling" }],
		synchronize: {
			// duck_ls rebuilds the package a file belongs to when one appears or disappears, so
			// it has to hear about the sources themselves.
			fileEvents: workspace.createFileSystemWatcher("**/*.{dk,dks,dl,duck}")
		}
	};

	client = new LanguageClient(SECTION, "Duckling Language Server", serverOptions, clientOptions);

	await client.start();
}

async function stopClient(): Promise<void> {
	const running = client;
	client = undefined;
	if (running) await running.stop();
}

async function restartClient(): Promise<void> {
	await stopClient();
	await startClient();
}

export async function activate(context: ExtensionContext): Promise<void> {
	// Before the server: Run/Debug does not need duck_ls, so a server that fails to start must
	// not take it down.
	registerDebugger(context);

	context.subscriptions.push(
		commands.registerCommand("duckling.restartServer", restartClient)
	);

	// Turning the server off, or pointing it at another binary, takes effect without a reload.
	context.subscriptions.push(
		workspace.onDidChangeConfiguration(async event => {
			if (
				event.affectsConfiguration(`${SECTION}.enable`) ||
				event.affectsConfiguration(`${SECTION}.executablePath`)
			)
				await restartClient();
		})
	);

	await startClient();
}

export async function deactivate(): Promise<void> {
	await stopClient();
}
