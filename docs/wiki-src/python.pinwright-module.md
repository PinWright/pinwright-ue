# The pinwright Python module

Inside the editor, `import pinwright` exposes every registered RPC method as a Python call, so a `python.execute` script (or any editor Python) can use typed verbs without a round trip through MCP.

## Calling methods

```python
import pinwright

actors = pinwright.actor.list(limit=5)            # the method's result, a dict
same = pinwright.call("actor.list", {"limit": 5})  # by name, params as a dict
pinwright.methods("actor")                         # registry entries for actor.*
help(pinwright.actor.spawn)                        # summary, parameters, mutating and read-only flags
```

- `pinwright.<namespace>.<method>(**params)` is built from the live registry the first time a namespace is touched, so every method this editor registered is there, including ones added after this page was written. Nested namespaces nest: `pinwright.niagara.graph.create_node(...)`.
- A name segment or a parameter that is a Python keyword takes a trailing underscore: `pinwright.<ns>.import_(...)`, `class_="..."`. A params dict passed positionally is sent unchanged, which is the way to send a key that is not a Python identifier.
- A failed call raises `pinwright.Error` with `code`, `message` and `result` (the same code an MCP caller would get).
- `pinwright.methods(prefix)` returns `{name, category, summary, mutating, readOnly, params}` entries; `help()` on a method shows the same registry text.

## What runs where

The call runs in this editor through the dispatcher MCP callers use, via `unreal.PinWrightRpcLibrary.call(method, params_json, client_id="")` (returns JSON text `{success, result}` or `{success: false, error, code}`) and `unreal.PinWrightRpcLibrary.list_methods()`. Parameter validation, the safe-point deferral of tick-unsafe verbs and the Saving/GC deferral all apply. The HTTP layer's bearer token, readiness and modal gates do not, because no HTTP request is made.

`client_id` is what an HTTP caller sends as `X-PinWright-Client`: `editor.quit` refuses with `EDITOR_IN_USE`, naming it as `lastClient`, while a different client drove the editor in the last 5 minutes. `pinwright` calls send `pinwright-python`, the `pinwright.PinWright` toolset's calls send `unreal-mcp`, and an empty id is the anonymous caller. A nested call counts as the request it runs inside.

A call made from a script running inside `python.execute` runs at once, nested inside that request, rather than queueing behind it (it would wait for itself). The result is the editor this Python runs in: with two editors open, each one's `pinwright` drives its own.

## Methods that answer later

A method that has not answered when the call returns comes back as a `pinwright.Pending` instead of a dict: a job verb, a verb deferred to the next safe point, or any call made while the editor is inside a slow task (`unreal.ScopedSlowTask`), which the dispatcher defers. Its `ticket` is a `system.job_status` ticket.

**Never wait for it inside the same script.** The work needs the game thread, and the script is holding it; a `while not done` loop never finishes. Instead:

```python
# call 1 (python.execute): start it and keep the ticket (a level dump is a job verb)
p = pinwright.asset.dump(assetPath="/Game/Maps/MyLevel")
print(getattr(p, "ticket", None))

# call 2, a later python.execute: poll once; None while it is still running
print(pinwright.Pending("<ticket>").poll())
```

`poll()` returns the result dict once the call has answered, `None` while it runs, and raises `pinwright.Error` when it failed. From a coroutine on an asyncio loop the editor ticks (for example Epic's toolset registry loop), `await pending` polls between `asyncio.sleep` steps and returns the result.

## Not available in-process

The stdio proxy's own tools run outside the editor process and cannot be reached from its Python: `editor_build` / `editor_build_status`, `editor_run_tests` / `editor_test_status`, `editor_start`, `editor_restart`, `editor_list`, and the instance tools (`editor_instance_start` / `_stop` / `_list`). Use `pinwright_cli.py tool <name>` (see [`cli`](cli.md)) or the MCP client for those.
