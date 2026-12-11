# toolset

List, describe and call Epic's Unreal MCP toolsets (the experimental ToolsetRegistry plugin) through PinWright's own transport, with their schemas written to the `unreal/` wiki folder. These verbs work only when the registry is enabled in the editor, and PinWright enables none of its plugins.

## Enabling Epic's toolsets

Epic ships the registry and its toolsets as experimental plugins under `Engine/Plugins/Experimental/` (`ToolsetRegistry`, `Toolsets/*`, `ModelContextProtocol`). All are off by default in UE 5.8. PinWright does not name them in `PinWright.uplugin`, not even as optional, because an optional plugin that is listed as enabled is switched on whenever it is present. It finds the registry by reflection when a verb runs, so the plugin compiles and loads the same on engines without it.

When the registry is missing, every `toolset.*` verb fails with `PLUGIN_DISABLED` and a message naming what to enable: the **Unreal MCP** plugin (`ModelContextProtocol`), or **Toolset Registry** (`ToolsetRegistry`) plus a toolset plugin such as **EditorToolset** (or **All Toolsets**). Turn them on in Edit > Plugins, or add them to the `.uproject`'s `Plugins` list with `"Enabled": true`, then restart the editor. Unreal MCP alone brings the registry but no toolsets except PinWright's own.

Nothing here starts Epic's MCP server or touches its port (8000 by default). Calls arrive on PinWright's per-instance port, so with several editors open each call reaches the instance it targets.

## Wiki pages

When the registry is available at editor startup, PinWright writes one page per toolset to `Saved/PinWright/wiki/unreal/<toolset>.md` (each tool's name, description, access mode and parameters) plus `unreal/index.md`, after Python's start-up scripts have registered the Python toolsets. When it is not available, the `unreal/` folder is removed, so no stale page outlives the plugin. The access mode is `read`, `write` or `execute` on engines whose registry declares one (5.9) and `not declared` on 5.8.

## PinWright in Epic's registry

When the registry is available, PinWright's Python start-up script (`Content/Python/init_unreal.py`) registers the toolset `pinwright.PinWright`, so Epic's MCP server and other registry clients can reach every PinWright method:

| tool | access mode (5.9+) | does |
| --- | --- | --- |
| `pinwright.PinWright.query` | read | `{method, params}`: runs a method marked read-only; any other method is refused with `NOT_READ_ONLY` |
| `pinwright.PinWright.call` | write | `{method, params}`: runs any method |
| `pinwright.PinWright.methods` | read | `{prefix}`: the method registry as JSON (`""` for all) |

`params` is the method's parameters as a JSON object string (`""` or `"{}"` for none). The result is the method's JSON result. A method that answers later (a job, or a verb deferred to a safe point) returns `{pending: true, ticket}` instead of blocking; poll `system.job_status` with the ticket. These calls reach the editor as client `unreal-mcp`, so for 5 minutes after one, `editor.quit` from another client refuses with `EDITOR_IN_USE` naming `unreal-mcp` (`force: true` overrides). Epic names a Python toolset after its module and class, hence `pinwright.PinWright`. `query` runs only an allowlist: the methods marked read-only, whose page reads `Read-only: true` and whose names `registry.json` lists under `readOnlyMethods` (`pinwright.PinWright.methods` gives each method's `readOnly`). They change no asset, actor, setting or config; the list also admits captures and screenshots, selection and viewport camera or view-mode changes, file exports confined to `Saved/`, jobs that only read, and profiling or stat overlays. A method not on it, each new one included, needs `call`. See [`python.pinwright-module`](python.pinwright-module.md) for the in-editor Python calls these tools use.

### toolset.list

`call("toolset.list", {})` returns `{count, toolsets: [{name, description, tools: [{name, summary}]}]}`. CLI: `pinwright_cli.py unreal tools`.

### toolset.describe

`call("toolset.describe", {"names": ["<toolset or tool>"]})` returns Epic's JSON schemas: `{toolsets: {name: schema}, tools: {name: schema}, errors: {name: message}}`, the same split as Epic's MCP `describe_toolsets` / `describe_tools`. CLI: `pinwright_cli.py unreal tools <name> ...`.

### toolset.call

`call("toolset.call", {"toolName": "<toolset>.<tool>", "arguments": {...}})` returns `{tool, result}`. As in Epic's MCP `call_tool`, `toolName` may be the bare tool name when `toolsetName` is given; `tool_name` and `toolset_name` are accepted too. It runs at a safe point (a tool may run Python). A tool that completes later returns a `system.job_status` ticket. CLI: `pinwright_cli.py unreal call <tool> '<args>' [--toolset T]`.
