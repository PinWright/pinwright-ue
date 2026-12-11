# Copyright (c) 2026 Alexander Penkin. MIT License.

"""Every PinWright RPC method as a Python call, from the editor's own Python.

    import pinwright
    actors = pinwright.actor.list(limit=5)          # the method's result, a dict
    pinwright.call("actor.list", {"limit": 5})      # the same call by name
    pinwright.methods("actor")                      # registry entries (summary, params, mutating)
    help(pinwright.actor.spawn)                     # one method's summary and parameters

`pinwright.<namespace>.<method>(**params)` is built at first use from the live registry
(unreal.PinWrightRpcLibrary.list_methods), so a method added to the plugin needs no edit here.
A name segment or parameter that is a Python keyword takes a trailing underscore:
`pinwright.<ns>.import_(...)`, `class_="..."`; a params dict passed positionally is sent as-is.

The call runs in this editor, through the dispatcher MCP callers use (no HTTP, so no token):
the same validation, the same tick-safety and Saving/GC deferral. A failed call raises
pinwright.Error (code, message, result). A call made inside python.execute runs at once inside
that request.

A method that has not answered when the call returns (deferred to a safe point, finishing in a
later tick, or a job) returns a pinwright.Pending instead of a dict. Never wait for it in the same
script: the work needs the game thread this script is holding. Either keep `pending.ticket` and
call `pending.poll()` (or pinwright.Pending(ticket).poll()) in a later python.execute, or
`await pending` from a coroutine on an asyncio loop the editor ticks.

Not available here: the stdio proxy's own tools (editor_build, editor_run_tests, editor_start,
editor_restart, editor_list, and the instance start/stop tools) run outside the editor process,
so they cannot be called from inside it. Use pinwright_cli.py for those.
"""

import asyncio
import inspect
import json
import keyword
import types

import unreal


class Error(Exception):
    """A PinWright method answered with an error."""

    def __init__(self, code, message, result=None):
        super().__init__("[%s] %s" % (code, message))
        self.code = code
        self.message = message
        self.result = result


class Pending:
    """A call whose answer is not in yet, polled through system.job_status by its ticket."""

    def __init__(self, ticket, method="", interval=0.1):
        self.ticket = ticket
        self.method = method
        self.interval = interval
        self._result = None

    def __repr__(self):
        return "<pinwright.Pending %s ticket=%s>" % (self.method, self.ticket)

    def poll(self):
        """The result dict once the call has answered, None while it is still running.
        Raises pinwright.Error when it failed. Returns at once; never waits."""
        if self._result is not None:
            return self._result
        status = call("system.job_status", {"ticket_id": self.ticket})
        state = status.get("status")
        if state == "running":
            return None
        result = status.get("result") or {}
        if state != "completed":
            raise Error(status.get("error") or
                        ("JOB_CANCELLED" if state == "cancelled" else "JOB_FAILED"),
                        result.get("message") or "%s %s" % (self.method or "job", state), result)
        # A deferred call answered with a job's own running ticket: follow that job.
        if result.get("status") == "running" and result.get("ticket_id") not in (None, self.ticket):
            self.ticket = result["ticket_id"]
            return None
        self._result = result
        return result

    def __await__(self):
        while True:
            result = self.poll()
            if result is not None:
                return result
            yield from asyncio.sleep(self.interval).__await__()


def _python_name(name):
    return name + "_" if keyword.iskeyword(name) else name


def call(method, params=None, **kwargs):
    """Run one RPC method: the result dict, a Pending, or raise pinwright.Error."""
    sent = dict(params or {})
    for key, value in kwargs.items():
        if key.endswith("_") and keyword.iskeyword(key[:-1]):
            key = key[:-1]
        sent[key] = value
    return _call(method, sent, "pinwright-python")


def _call(method, params, client):
    """call() with the caller id editor.quit's in-use guard reports (an HTTP caller's
    X-PinWright-Client header)."""
    answer = json.loads(unreal.PinWrightRpcLibrary.call(method, json.dumps(params), client))
    if not answer.get("success"):
        raise Error(answer.get("code") or "ERROR", answer.get("error") or "", answer.get("result"))
    if answer.get("pending"):
        return Pending(answer["ticket"], answer.get("method", method))
    return answer.get("result") or {}


_REGISTRY = None


def _registry():
    global _REGISTRY
    if _REGISTRY is None:
        _REGISTRY = json.loads(unreal.PinWrightRpcLibrary.list_methods())["methods"]
    return _REGISTRY


def methods(prefix=""):
    """Registry entries (name, category, summary, mutating, readOnly, params) whose name is
    `prefix` or starts with `prefix.`; every method when prefix is empty."""
    return [entry for entry in _registry()
            if not prefix or entry["name"] == prefix or entry["name"].startswith(prefix + ".")]


def _describe(entry):
    lines = [entry["name"], "", entry["summary"]]
    if entry.get("mutating"):
        lines += ["", "Mutating."]
    if entry.get("readOnly"):
        lines += ["", "Read-only: pinwright.PinWright.query may run it."]
    if entry["params"]:
        lines += ["", "Parameters:"]
        for param in entry["params"]:
            flags = [param["type"], "required" if param["required"] else "optional"]
            if "default" in param:
                flags.append("default " + param["default"])
            lines.append("  %s (%s): %s" % (_python_name(param["name"]), ", ".join(flags),
                                             param["description"]))
    return "\n".join(lines)


def _make_function(entry):
    name = entry["name"]

    def method(_params=None, /, **kwargs):
        return call(name, _params, **kwargs)

    method.__name__ = method.__qualname__ = _python_name(name.rsplit(".", 1)[-1])
    method.__doc__ = _describe(entry)
    keyword_params = []
    for param in entry["params"]:
        python_name = _python_name(param["name"])
        if python_name.isidentifier():
            keyword_params.append(inspect.Parameter(
                python_name, inspect.Parameter.KEYWORD_ONLY,
                default=inspect.Parameter.empty if param["required"] else None))
    method.__signature__ = inspect.Signature(
        [inspect.Parameter("_params", inspect.Parameter.POSITIONAL_ONLY, default=None)]
        + keyword_params)
    return method


_ROOT = None


def _root():
    """Namespace tree: a module per namespace, a function per method. A name that is both a
    method and a namespace is the function, carrying its children as attributes."""
    global _ROOT
    if _ROOT is None:
        entries = {entry["name"]: entry for entry in _registry()}
        paths = set(entries)
        for name in entries:
            parts = name.split(".")
            paths.update(".".join(parts[:depth]) for depth in range(1, len(parts)))
        root = {}
        nodes = {}
        for path in sorted(paths, key=lambda path: path.count(".")):
            if path in entries:
                node = _make_function(entries[path])
            else:
                node = types.ModuleType("pinwright." + path, "PinWright %s.* methods; "
                                        "pinwright.methods(%r) lists them." % (path, path))
            parent, _, leaf = path.rpartition(".")
            (nodes[parent].__dict__ if parent else root)[_python_name(leaf)] = node
            nodes[path] = node
        _ROOT = root
    return _ROOT


def __getattr__(name):
    if name.startswith("__"):
        raise AttributeError(name)
    try:
        return _root()[name]
    except KeyError:
        raise AttributeError("module 'pinwright' has no attribute %r; pinwright.methods() lists "
                             "every method" % name) from None


def __dir__():
    return sorted(set(globals()) | set(_root()))


_TOOLSET = None


def _answer(method, params, read_only):
    """A pinwright.PinWright tool's answer as JSON text: the method's result, or its ticket when
    it answers later. read_only (the query tool) refuses a method not marked read-only."""
    if read_only and not any(entry["name"] == method and entry["readOnly"] for entry in _registry()):
        raise Error("NOT_READ_ONLY", "pinwright.PinWright.query runs only methods marked read-only; "
                    "%s is not, use pinwright.PinWright.call" % method)
    result = _call(method, json.loads(params) if params.strip() else {}, "unreal-mcp")
    if isinstance(result, Pending):
        result = {"pending": True, "ticket": result.ticket, "method": result.method,
                  "hint": "poll system.job_status with this ticket"}
    return json.dumps(result)


def register_toolset():
    """Offer PinWright to Epic's ToolsetRegistry as toolset pinwright.PinWright with three tools:
    query (methods marked read-only), call (any method) and methods (the registry). This
    plugin's init_unreal.py calls it only when an enabled plugin provides the registry; PinWright
    enables none. A method that answers later returns its ticket instead of blocking."""
    global _TOOLSET
    if _TOOLSET is not None:
        return
    import toolset_registry
    from toolset_registry.registration import Registration

    modes = getattr(unreal, "ToolAccessMode", None)  # access modes are 5.9+

    def tool(mode):
        if modes is None:
            return toolset_registry.tool_call
        return lambda func: toolset_registry.tool_call(func, mode=getattr(modes, mode))

    @unreal.uclass()
    class PinWright(unreal.ToolsetDefinition):
        """PinWright: every registered PinWright editor method (actors, assets, levels,
        Blueprints, materials, tests and more). pinwright.PinWright.methods lists them."""

        @tool("READ")
        @staticmethod
        def query(method: str, params: str) -> str:
            """Run one PinWright method marked read-only and return its JSON result. Refuses
            every other method; use call for those.

            Args:
                method: Dotted method name, e.g. actor.list.
                params: The method's parameters as a JSON object string; "" or "{}" for none.
            """
            return _answer(method, params, True)

        @tool("WRITE")
        @staticmethod
        def call(method: str, params: str) -> str:
            """Run any PinWright method, mutating ones included, and return its JSON result.

            Args:
                method: Dotted method name, e.g. actor.spawn.
                params: The method's parameters as a JSON object string; "" or "{}" for none.
            """
            return _answer(method, params, False)

        @tool("READ")
        @staticmethod
        def methods(prefix: str) -> str:
            """List PinWright methods (name, summary, mutating, readOnly, params) as JSON.

            Args:
                prefix: A namespace such as actor or actor.list; "" for every method.
            """
            return json.dumps(globals()["methods"](prefix))

    Registration([PinWright]).register()
    _TOOLSET = PinWright
