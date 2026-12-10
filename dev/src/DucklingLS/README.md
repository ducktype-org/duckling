# Duckling Language Server

The language support for Duckling programming language.
This is the official extension provided by the Duckling team.

The extension starts the `duck_ls` binary and talks to it over stdio. Syntax highlighting,
bracket matching and the rest of the editor configuration are contributed by the extension
itself, so they keep working with the server turned off or missing.

The extension also provides Duckling bytecode (`.dbc`) syntax highlighting.

It runs and debugs `.dk` and `.dbc` files too: see [Run and debug](#run-and-debug).

## Configuration

The extension looks for the `duck_ls` binary at `~/.local/share/duckling/bin/duck_ls` by default,
where the `install.py` of the Duckling release package installs it.

Open VS Code Settings (`Ctrl+,`) and search for **Duckling**, or edit `settings.json`:

| Setting | Description | Default |
|---|---|---|
| `DucklingLanguageSupport.enable` | Run the language server. Turn off to keep only syntax highlighting. | `true` |
| `DucklingLanguageSupport.executablePath` | Path to the `duck_ls` binary. Supports `~`. | `~/.local/share/duckling/bin/duck_ls` |
| `DucklingLanguageSupport.trace.server` | Traces the communication with the server. | `messages` |
| `DucklingLanguageSupport.vmExecutablePath` | Path to the `VM` binary that runs and debugs programs. | `VM` |
| `DucklingLanguageSupport.compilerExecutablePath` | Path to the `duckc` binary that compiles a `.dk` file before a run. | `duckc` |
| `DucklingLanguageSupport.trace.debugAdapter` | Logs every debug adapter message to the `DuckVM Debug Protocol` output channel. | `false` |

Every path supports `~`. A bare name, like the default `VM` and `duckc`, is looked up on the `PATH`.

```json
{
    "DucklingLanguageSupport.executablePath": "/custom/path/to/duck_ls"
}
```

The `enable` and `executablePath` settings take effect immediately: changing either one restarts
the server, and no window reload is needed. The debugger settings apply to the next run. **Duckling: Restart language server** in the command palette restarts it by
hand.

## No server

With `DucklingLanguageSupport.enable` set to `false` the extension never starts `duck_ls`.
The same happens, with a warning, when no binary is found at the configured path.

## Run and debug

A `.dk` or `.dbc` file gets **Run** and **Debug** buttons in the editor title bar. F5 without a
`launch.json` also launches the current file. A launch configuration looks like this:

```json
{
    "type": "ducklingdebug",
    "request": "launch",
    "name": "Duckling: Launch Current File",
    "program": "${file}"
}
```

A `.dk` file is first compiled with `duckc compile_package -n main <file> --dvm-backend` in its own
directory. The program then runs under `VM debug_adapter`, which speaks the Debug Adapter Protocol.

Both binaries come from the settings above. In a repository checkout, point them at the build:

```json
{
    "DucklingLanguageSupport.vmExecutablePath": "/path/to/duckling/dev/build/bin/VM",
    "DucklingLanguageSupport.compilerExecutablePath": "/path/to/duckling/dev/build/bin/duckc"
}
```
