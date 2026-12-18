# Installing PinWright (for AI assistants)

Steps for an AI coding assistant installing PinWright into an Unreal project and connecting itself to it. `<project>` is the folder holding the `.uproject`. `<engine>` is the engine root, the folder that contains `Engine/`.

## 1. Install

The plugin goes in `<project>/Plugins/PinWright` and the folder must be named exactly that. Replace an existing copy only while the editor is closed.

Install from source: clone the latest release tag, never `master`. There is no prebuilt download.

Find the latest release tag:

```sh
gh release view -R PinWright/pinwright-ue --json tagName -q .tagName
# or: curl -s https://api.github.com/repos/PinWright/pinwright-ue/releases/latest | grep '"tag_name"'
# or: git ls-remote --tags --sort=-v:refname https://github.com/PinWright/pinwright-ue.git
```

Clone that tag:

```sh
git clone --depth 1 --branch <tag> https://github.com/PinWright/pinwright-ue.git <project>/Plugins/PinWright
```

The editor compiles the plugin the first time it opens the project (step 3), so the machine needs a C++ compiler. A Blueprint-only project needs nothing more: no `Source/` folder, no C++ class and no IDE project files. On Windows the compiler is Visual Studio 2022 or 2026, or the Build Tools for Visual Studio, with the **Desktop development with C++** workload (MSVC plus a Windows SDK); the IDE itself is never opened. Check for it with `"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`; if that prints nothing, ask the user to install it before step 3. Linux engines bundle their own clang toolchain.

## 2. Connect

Write the entry that the **Install** button in the editor's Setup window writes. The entry starts the bundled stdio proxy, which reads the port and token files before every call. That is why the config works before the editor has ever been launched. Always pass `--token-file` and `--port-file` explicitly. Use absolute paths with forward slashes.

- **Server name:** `pinwright`
- **Command:** the engine's bundled Python. On Windows that is `<engine>/Engine/Binaries/ThirdParty/Python3/3.13/Win64/python.exe` on UE 5.9 and `<engine>/Engine/Binaries/ThirdParty/Python3/Win64/python.exe` on UE 5.5–5.8, on Linux `<engine>/Engine/Binaries/ThirdParty/Python3/Linux/bin/python3`. Any Python 3 also works, because the proxy uses only the standard library.
- **Args:** `<project>/Plugins/PinWright/Content/Python/mcp_proxy.py --token-file <project>/Saved/PinWright/gateway-token --port-file <project>/Saved/PinWright/gateway-port`

Claude Code uses `<project>/.mcp.json`. If the file exists, merge this entry into it:

```json
{
  "mcpServers": {
    "pinwright": {
      "type": "stdio",
      "command": "<engine>/Engine/Binaries/ThirdParty/Python3/Linux/bin/python3",
      "args": [
        "<project>/Plugins/PinWright/Content/Python/mcp_proxy.py",
        "--token-file", "<project>/Saved/PinWright/gateway-token",
        "--port-file", "<project>/Saved/PinWright/gateway-port"
      ]
    }
  }
}
```

Codex CLI uses `<project>/.codex/config.toml`:

```toml
[mcp_servers.pinwright]
command = "<engine>/Engine/Binaries/ThirdParty/Python3/3.13/Win64/python.exe"  # UE 5.5-5.8: Python3/Win64/python.exe
args = ["<project>/Plugins/PinWright/Content/Python/mcp_proxy.py", "--token-file", "<project>/Saved/PinWright/gateway-token", "--port-file", "<project>/Saved/PinWright/gateway-port"]
startup_timeout_sec = 5.0
tool_timeout_sec = 300.0
```

| Client | File | Format |
|---|---|---|
| Claude Code | `<project>/.mcp.json` | JSON above |
| Codex CLI | `<project>/.codex/config.toml` | TOML above. It loads only after the user trusts the project. |
| Cursor | `<project>/.cursor/mcp.json` | Same JSON as Claude Code. Cursor may add it disabled, so the user enables it in Cursor's MCP settings. |
| Gemini CLI | `<project>/.gemini/settings.json` | Same JSON. It loads only in trusted folders. |
| VS Code (GitHub Copilot) | `<project>/.vscode/mcp.json` | Same entry under the top-level key `servers` instead of `mcpServers` |
| Windsurf | `~/.codeium/windsurf/mcp_config.json` (user-level) | `mcpServers.pinwright` with the same `command` and `args` |
| Cline | `cline_mcp_settings.json` (in VS Code globalStorage) | `mcpServers.pinwright` with the same `command` and `args` |
| Anything else | Its own MCP config | The same command and args in that client's format |

## 3. Finish

Tell the user to restart you, the assistant, so it loads the new MCP server, and then to open the project in the Unreal Editor. The first time, the editor lists the PinWright modules as missing and asks whether to rebuild them; the user answers yes and the editor compiles the plugin, Blueprint-only projects included. If it then says the project could not be compiled, the compiler is missing or too old (see step 1). A C++ project can build its editor target from the IDE instead. Once the editor is running, the `call` tool works. Call `call()` to get the namespace index.

## 4. Update

Repeat step 1 with the latest release tag, replacing the old `Plugins/PinWright` copy while the editor is closed. If the paths have not changed, the step 2 config stays valid.
