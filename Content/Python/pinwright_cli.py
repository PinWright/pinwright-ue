#!/usr/bin/env python3
# Copyright (c) 2026 Alexander Penkin. MIT License.

"""
pinwright_cli.py - command-line front end for PinWright, no MCP client needed.

Every subcommand dispatches through mcp_proxy.Proxy.handle, the code path the MCP proxy serves its
tools from, on a Proxy bound to <Project>/Saved/PinWright/gateway-port and gateway-token exactly as
mcp_proxy.main() builds one. So the CLI and MCP have the same tools, guards, error codes and
editor launch (pinwright_supervisor: memory cap, priority, detach).

    pinwright_cli.py tools
    pinwright_cli.py tool <name> [<args json> | @file | -]     any MCP tool, e.g. editor_start
    pinwright_cli.py list                                       = tool editor_instance_list
    pinwright_cli.py call [--pid P | --name N | --port N] <method> [<args json> | @file | -]
                                                                = tool call {method, args, instance}
    pinwright_cli.py start --name N --mode visible|offscreen|headless --reason "<why>"
                           [--game] [--port N] [--map M] [--timeout S] [--extra-arg=<switch> ...]
                                                                = tool editor_instance_start
    pinwright_cli.py stop (--pid P | --name N | --port N) [--save | --discard] [--force]
                                                                = tool editor_instance_stop
    pinwright_cli.py unreal tools [<toolset|tool> ...]          = call toolset.list / toolset.describe
    pinwright_cli.py unreal call <tool> [<args json>] [--toolset T]
                                                                = call toolset.call

No selector on `call` means the primary editor through gateway-port, exactly as MCP's `call`. Exit
codes: 0 success, 1 the server or launch refused (a JSON-RPC error, a tool result with isError),
2 bad usage: an unknown tool, bad JSON, and for list/call/start/stop also no instance matching a
selector, or invalid arguments. Instance discovery, names and the token rules are mcp_proxy's (its module
docstring).

Client id: requests carry X-PinWright-Client = $PINWRIGHT_CLIENT_ID, else "pinwright-cli". One id
across invocations is what lets `stop` quit an editor this agent drove a minute ago; agents
sharing one editor should each set their own id so editor.quit's EDITOR_IN_USE guard can tell
them apart.

Runs on Unreal's bundled Python, standard library only, like mcp_proxy.py.
"""

import argparse
import json
import os
import sys

import mcp_proxy

CLIENT_ID_ENV = "PINWRIGHT_CLIENT_ID"
DEFAULT_CLIENT_ID = "pinwright-cli"
LAUNCHED_BY = "pinwright_cli"
TOOL_NAMES = ("call",) + mcp_proxy._LOCAL_TOOL_NAMES
# Tool-result errors that the list/call/start/stop subcommands report as usage (exit 2).
_USAGE_ERRORS = ("INVALID_ARGUMENTS", "INSTANCE_NOT_FOUND", "INSTANCE_AMBIGUOUS")


class UsageError(Exception):
    """Bad arguments: exit code 2."""


def resolve_project(explicit):
    """Absolute .uproject: --project (a .uproject or the folder holding one), else the project
    this plugin is installed in."""
    if explicit:
        path = os.path.abspath(explicit)
        found = path if path.lower().endswith(".uproject") else \
            mcp_proxy._find_uproject_in_root(path, os.path.exists)
        if not found or not os.path.isfile(found):
            raise UsageError("no .uproject at %s" % explicit)
        return os.path.normpath(found)
    found = mcp_proxy.resolve_uproject(None, None, __file__, os.path.exists)
    if not found:
        raise UsageError("no .uproject found near %s; pass --project" % os.path.abspath(__file__))
    return found


def _tool_call(proxy, name, arguments):
    return proxy.handle({"jsonrpc": "2.0", "id": 1, "method": "tools/call",
                         "params": {"name": name, "arguments": arguments}})


def _emit(obj):
    sys.stdout.write(json.dumps(obj, indent=2, ensure_ascii=False) + "\n")


def _emit_tool_result(response, raw=False):
    """Print a tools/call response; return the exit code."""
    if not isinstance(response, dict):
        _emit({"error": "NO_RESPONSE"})
        return 1
    if "error" in response:
        _emit(response["error"])
        return 1
    result = response.get("result") or {}
    if raw:
        _emit(result)
    else:
        structured = result.get("structuredContent")
        text = "\n".join(block.get("text", "") for block in result.get("content") or []
                         if isinstance(block, dict))
        if structured is not None:
            _emit(structured)
            if result.get("isError") and text:
                sys.stderr.write(text + "\n")
        else:
            sys.stdout.write(text + "\n")
    return 1 if result.get("isError") else 0


def _parse_args_value(value):
    if value is None:
        return None
    if value == "-":
        value = sys.stdin.read()
    elif value.startswith("@"):
        with open(value[1:], encoding="utf-8-sig") as fh:
            value = fh.read()
    try:
        parsed = json.loads(value)
    except ValueError as exc:
        raise UsageError("args must be a JSON object: %s" % exc)
    if not isinstance(parsed, dict):
        raise UsageError("args must be a JSON object, got %s" % type(parsed).__name__)
    return parsed


def _legacy_exit(response, raw=False):
    """_emit_tool_result, with selection and argument refusals as usage errors (exit 2), as the
    list/call/start/stop subcommands always reported them."""
    code = _emit_tool_result(response, raw)
    structured = ((response or {}).get("result") or {}).get("structuredContent") \
        if isinstance(response, dict) else None
    if code == 1 and isinstance(structured, dict) and structured.get("error") in _USAGE_ERRORS:
        return 2
    return code


def _selector_arg(opts):
    for key in ("pid", "name", "port"):
        if getattr(opts, key, None) is not None:
            return {key: getattr(opts, key)}
    return {}


def cmd_list(opts, proxy):
    return _legacy_exit(_tool_call(proxy, "editor_instance_list", {}))


def cmd_call(opts, proxy):
    # No selector sends no `instance`: the primary is reached exactly as MCP's plain `call` reaches
    # it, through the gateway-bound proxy (same lastSession evidence when it is down).
    arguments = {"method": opts.method}
    if _selector_arg(opts):
        arguments["instance"] = _selector_arg(opts)
    args = _parse_args_value(opts.args)
    if args is not None:
        arguments["args"] = args
    return _legacy_exit(_tool_call(proxy, "call", arguments), opts.raw)


def cmd_start(opts, proxy):
    args = {"name": opts.name, "mode": opts.mode, "reason": opts.reason, "game": opts.game,
            "port": opts.port or 0, "extra_args": list(opts.extra_arg or [])}
    for key in ("map", "timeout", "display"):
        if getattr(opts, key) is not None:
            args[key] = getattr(opts, key)
    # Called directly, not through handle, only to keep -PinWrightLaunchedBy=pinwright_cli.
    return _legacy_exit({"result": proxy._editor_instance_start(args, launched_by=LAUNCHED_BY)})


def cmd_stop(opts, proxy):
    args = {"instance": _selector_arg(opts), "reason": opts.reason}
    if not args["instance"]:
        raise UsageError("stop needs --pid, --name or --port")
    for flag in ("save", "discard", "force"):
        if getattr(opts, flag):
            args[flag] = True
    return _legacy_exit(_tool_call(proxy, "editor_instance_stop", args))


def cmd_tool(opts, proxy):
    if opts.name not in TOOL_NAMES:
        raise UsageError("unknown tool %r; one of: %s" % (opts.name, ", ".join(TOOL_NAMES)))
    args = _parse_args_value(opts.args)
    return _emit_tool_result(_tool_call(proxy, opts.name, {} if args is None else args), opts.raw)


def cmd_tools(opts, proxy):
    response = proxy.handle({"jsonrpc": "2.0", "id": 1, "method": "tools/list"})
    _emit({"tools": [{"name": tool.get("name"), "inputSchema": tool.get("inputSchema")}
                     for tool in response["result"]["tools"]]})
    return 0


def cmd_unreal(opts, proxy):
    # Epic's Unreal MCP toolsets, through the editor's toolset.* methods on PinWright's own
    # transport: the same `call` tool an MCP client would use.
    if opts.unreal_command == "tools":
        method, args = ("toolset.describe", {"names": opts.names}) if opts.names \
            else ("toolset.list", {})
    else:
        method, args = "toolset.call", {"toolName": opts.tool}
        if opts.toolset:
            args["toolsetName"] = opts.toolset
        tool_args = _parse_args_value(opts.args)
        if tool_args is not None:
            args["arguments"] = tool_args
    arguments = {"method": method, "args": args}
    if _selector_arg(opts):
        arguments["instance"] = _selector_arg(opts)
    return _legacy_exit(_tool_call(proxy, "call", arguments), opts.raw)


def _selector(parser):
    group = parser.add_mutually_exclusive_group()
    group.add_argument("--pid", type=int, help="instance by process id")
    group.add_argument("--name", help="instance by the name `start --name` gave it")
    group.add_argument("--port", type=int, help="instance by loopback port")


def build_parser():
    parser = argparse.ArgumentParser(
        prog="pinwright_cli.py",
        description="Drive PinWright editors and games of one project over loopback JSON-RPC.")
    parser.add_argument("--project", help=".uproject (or its folder); default: the host project")
    sub = parser.add_subparsers(dest="command", required=True)

    sub.add_parser("tools", help="every tool name and inputSchema (tools/list)")

    tool = sub.add_parser("tool", help="run one MCP tool, e.g. editor_start, editor_build")
    tool.add_argument("name", help="tool name, as `tools` lists them")
    tool.add_argument("args", nargs="?", help="JSON object, @file, or - for stdin; default {}")
    tool.add_argument("--timeout", type=float, default=150.0,
                      help="seconds for a forwarded `call` (default 150)")
    tool.add_argument("--raw", action="store_true", help="print the whole tool result")

    sub.add_parser("list", help="live instances of the project, probed")

    call = sub.add_parser("call", help="run one RPC; no args = its wiki page reference")
    _selector(call)
    call.add_argument("method", help="dotted RPC name, e.g. system.identity")
    call.add_argument("args", nargs="?", help="JSON object, @file, or - for stdin; {} for none")
    call.add_argument("--timeout", type=float, default=150.0, help="seconds (default 150)")
    call.add_argument("--raw", action="store_true", help="print the whole tool result")

    start = sub.add_parser("start", help="launch an editor (or -game) on its own port, wait ready")
    start.add_argument("--name", required=True, help="instance name, [A-Za-z0-9_.-], unique")
    start.add_argument("--mode", required=True, choices=mcp_proxy.LAUNCH_MODES)
    start.add_argument("--reason", required=True, help="why it is launched (one line)")
    start.add_argument("--game", action="store_true", help="launch with -game")
    start.add_argument("--port", type=int, help="loopback port; default 0 = ephemeral")
    start.add_argument("--map", help="startup map")
    start.add_argument("--timeout", type=float, help="readiness ceiling in seconds")
    start.add_argument("--display", choices=("desktop", "xvfb", "xephyr"),
                       help="Linux, --mode visible: a private X server (default desktop)")
    start.add_argument("--extra-arg", action="append",
                       help="extra switch; repeat; write --extra-arg=-Switch")

    stop = sub.add_parser("stop", help="editor.quit, then wait for the endpoint to go down")
    _selector(stop)
    stop.add_argument("--reason", default="pinwright_cli stop", help="recorded in the exit log")
    stop.add_argument("--save", action="store_true")
    stop.add_argument("--discard", action="store_true")
    stop.add_argument("--force", action="store_true", help="past EDITOR_IN_USE only")

    unreal = sub.add_parser("unreal", help="Epic's Unreal MCP toolsets (ToolsetRegistry), via toolset.*")
    unreal_sub = unreal.add_subparsers(dest="unreal_command", required=True)
    unreal_tools = unreal_sub.add_parser("tools", help="toolsets and tool summaries; names = full schemas")
    unreal_tools.add_argument("names", nargs="*", help="toolset or tool names to describe")
    unreal_call = unreal_sub.add_parser("call", help="run one Unreal MCP tool")
    unreal_call.add_argument("tool", help="<toolset>.<tool> as `unreal tools` lists it")
    unreal_call.add_argument("args", nargs="?", help="tool arguments: JSON object, @file, or -")
    unreal_call.add_argument("--toolset", help="toolset name, when <tool> is the bare tool name")
    for parser_ in (unreal_tools, unreal_call):
        _selector(parser_)
        parser_.add_argument("--timeout", type=float, default=150.0, help="seconds (default 150)")
        parser_.add_argument("--raw", action="store_true", help="print the whole tool result")
    return parser


_COMMANDS = {"list": cmd_list, "call": cmd_call, "start": cmd_start, "stop": cmd_stop,
             "tool": cmd_tool, "tools": cmd_tools, "unreal": cmd_unreal}


def main(argv=None):
    opts = build_parser().parse_args(argv)
    try:
        sys.stdout.reconfigure(encoding="utf-8")
    except AttributeError:
        pass
    mcp_proxy._CLIENT_ID = os.environ.get(CLIENT_ID_ENV) or DEFAULT_CLIENT_ID
    try:
        proxy = mcp_proxy.project_proxy(
            resolve_project(opts.project),
            opts.timeout if opts.command in ("call", "tool", "unreal") else 150.0)
        return _COMMANDS[opts.command](opts, proxy)
    except UsageError as exc:
        sys.stderr.write("pinwright_cli: %s\n" % exc)
        return 2


if __name__ == "__main__":
    sys.exit(main())
