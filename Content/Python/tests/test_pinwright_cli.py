# Copyright (c) 2026 Alexander Penkin. MIT License.

"""Unit tests for pinwright_cli and the instance discovery it shares with mcp_proxy: discovery,
selection, token choice, the tool/tools subcommands' dispatch through Proxy.handle, exit codes.

Pure stdlib with temporary project folders and injected process-start lookups; no Unreal process
or socket is opened. Run from Content/Python with `python -m unittest tests.test_pinwright_cli`.
"""

import io
import json
import os
import shutil
import sys
import tempfile
import time
import unittest
from unittest import mock

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))

import mcp_proxy  # noqa: E402
import pinwright_cli  # noqa: E402


class InstanceDiscoveryTests(unittest.TestCase):
    def setUp(self):
        self.root = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, self.root, True)
        self.project = os.path.join(self.root, "Demo.uproject")
        with open(self.project, "w") as fh:
            fh.write("{}")
        self.pw = os.path.join(self.root, "Saved", "PinWright")
        os.makedirs(os.path.join(self.pw, "instances"))
        self.now_ms = time.time() * 1000
        # Where -SaveToUserDir puts Saved/: <UserSettingsDir>/<ProjectName>/Saved.
        user_settings = os.path.join(self.root, "user-settings")
        self.user_pw = os.path.join(user_settings, "Demo", "Saved", "PinWright")
        patcher = mock.patch.object(mcp_proxy, "_user_settings_dir", return_value=user_settings)
        patcher.start()
        self.addCleanup(patcher.stop)

    def _write(self, rel, data):
        path = os.path.join(self.pw, rel)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "w") as fh:
            fh.write(data if isinstance(data, str) else json.dumps(data))
        return path

    def _instance(self, pid, port, **extra):
        data = {"pid": pid, "port": port, "token": "t%d" % pid, "kind": "editor",
                "project": self.project, "startTime": "2026-01-01T00:00:00Z", "reason": ""}
        data.update(extra)
        return self._write(os.path.join("instances", "%d.json" % pid), data)

    def _start_ms(self, table):
        return lambda pid: table.get(pid)

    def test_stale_and_reused_pids_are_skipped_and_primary_gets_gateway_token(self):
        self._instance(100, 40000)
        self._instance(200, 40001)  # dead
        self._instance(300, 40002)  # pid reused by a process started after the file
        self._write("gateway-port", "40000")
        self._write(os.path.join("cli-names", "a.json"), {"name": "a", "pid": 100})
        live = mcp_proxy.load_instances(self.project, self._start_ms(
            {100: self.now_ms - 60000, 300: self.now_ms + 600000}))
        self.assertEqual([e["pid"] for e in live], [100])
        self.assertTrue(live[0]["primary"])
        self.assertEqual(live[0]["name"], "a")
        self.assertEqual(live[0]["tokenFile"], os.path.join(self.pw, "gateway-token"))

    def test_gateway_port_without_instance_file_is_the_primary(self):
        self._instance(100, 40001)
        self._write("gateway-port", "40000")
        live = mcp_proxy.load_instances(self.project, self._start_ms({100: 0}))
        primary = mcp_proxy.select_instance(live)
        self.assertEqual((primary["port"], primary["pid"]), (40000, None))
        self.assertNotIn("tokenFile", mcp_proxy.select_instance(live, port=40001))

    def test_non_primary_uses_its_own_token(self):
        self._instance(100, 40001)
        live = mcp_proxy.load_instances(self.project, self._start_ms({100: 0}))
        endpoint = mcp_proxy.Endpoint(self.project, live[0])
        self.assertEqual(endpoint._read_token(), "t100")
        self.assertEqual(endpoint._resolve_url(), "http://127.0.0.1:40001/mcp")

    def _user_instance(self, pid, port, project):
        path = os.path.join(self.user_pw, "instances", "%d.json" % pid)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "w") as fh:
            json.dump({"pid": pid, "port": port, "token": "t%d" % pid, "kind": "game",
                       "project": project, "startTime": "2026-01-01T00:00:00Z"}, fh)
        return path

    def test_save_to_user_dir_instance_is_found(self):
        # A -game launched with -SaveToUserDir writes under the user-dir Saved, not the project's.
        path = self._user_instance(100, 40001, self.project)
        live = mcp_proxy.load_instances(self.project, self._start_ms({100: 0}))
        self.assertEqual([(e["pid"], e["instanceFile"]) for e in live], [(100, path)])
        endpoint = mcp_proxy.Endpoint(self.project, live[0])
        self.assertEqual(endpoint._read_token(), "t100")

    def test_user_dir_instance_of_another_checkout_is_skipped(self):
        # Every checkout named Demo shares the user-dir Saved; only this project's files count.
        other = os.path.join(self.root, "other-checkout", "Demo.uproject")
        self._user_instance(100, 40001, other)
        self._user_instance(200, 40002, None)
        live = mcp_proxy.load_instances(self.project, self._start_ms({100: 0, 200: 0}))
        self.assertEqual(live, [])

    def test_selection_errors_are_usage_errors(self):
        live = [{"pid": 1, "port": 40001, "name": "x", "primary": False},
                {"pid": 2, "port": 40002, "name": "x", "primary": False}]
        with self.assertRaises(mcp_proxy.InstanceSelectionError) as ambiguous:
            mcp_proxy.select_instance(live, name="x")
        self.assertEqual(ambiguous.exception.code, "INSTANCE_AMBIGUOUS")
        with self.assertRaises(mcp_proxy.InstanceSelectionError) as missing:
            mcp_proxy.select_instance(live)  # no primary
        self.assertEqual(missing.exception.code, "INSTANCE_NOT_FOUND")
        self.assertEqual(mcp_proxy.select_instance(live, pid=2)["port"], 40002)

    def test_call_exit_code_follows_is_error(self):
        entry = {"pid": 1, "port": 40001, "token": "t", "primary": False}
        for is_error, code in ((False, 0), (True, 1)):
            reply = {"jsonrpc": "2.0", "id": 1, "result": {
                "isError": is_error, "content": [{"type": "text", "text": "x"}],
                "structuredContent": {"ok": not is_error}}}
            with mock.patch.object(mcp_proxy, "load_instances", return_value=[entry]), \
                    mock.patch.object(mcp_proxy.Endpoint, "handle", return_value=reply), \
                    mock.patch("sys.stdout", new_callable=io.StringIO) as out, \
                    mock.patch("sys.stderr", new_callable=io.StringIO):
                self.assertEqual(pinwright_cli.main(
                    ["--project", self.project, "call", "--pid", "1", "system.identity", "{}"]),
                    code)
            self.assertEqual(json.loads(out.getvalue()), {"ok": not is_error})

    def test_bad_args_json_is_exit_2(self):
        with mock.patch.object(mcp_proxy, "load_instances",
                               return_value=[{"pid": 1, "port": 40001, "primary": True}]), \
                mock.patch("sys.stderr", new_callable=io.StringIO):
            self.assertEqual(pinwright_cli.main(
                ["--project", self.project, "call", "system.identity", "[1]"]), 2)

    def test_call_without_a_live_instance_is_exit_2(self):
        with mock.patch.object(mcp_proxy, "load_instances", return_value=[]), \
                mock.patch("sys.stdout", new_callable=io.StringIO) as out, \
                mock.patch("sys.stderr", new_callable=io.StringIO):
            self.assertEqual(pinwright_cli.main(
                ["--project", self.project, "call", "--name", "nope", "system.identity", "{}"]), 2)
        self.assertEqual(json.loads(out.getvalue())["error"], "INSTANCE_NOT_FOUND")

    def test_call_selector_reaches_the_instance_without_forwarding_the_selector(self):
        entry = {"pid": 7, "port": 40007, "token": "t7", "primary": False, "name": "play1"}
        reply = {"jsonrpc": "2.0", "id": 1, "result": {"isError": False, "content": [],
                                                       "structuredContent": {"ok": True}}}
        seen = []

        def handle(endpoint, msg):
            seen.append((endpoint._resolve_url(), endpoint._read_token(), msg))
            return reply

        with mock.patch.object(mcp_proxy, "load_instances", return_value=[entry]), \
                mock.patch.object(mcp_proxy.Endpoint, "handle", autospec=True, side_effect=handle), \
                mock.patch("sys.stdout", new_callable=io.StringIO):
            self.assertEqual(pinwright_cli.main(
                ["--project", self.project, "call", "--name", "play1", "actor.list", "{}"]), 0)
        url, token, msg = seen[0]
        self.assertEqual((url, token), ("http://127.0.0.1:40007/mcp", "t7"))
        self.assertEqual(msg["params"], {"name": "call",
                                         "arguments": {"method": "actor.list", "args": {}}})


class ToolSubcommandTests(unittest.TestCase):
    """`tool` and `tools` dispatch through the same Proxy.handle the MCP proxy serves, on a Proxy
    bound to the project's gateway files (so the primary-slot guards really probe)."""

    def setUp(self):
        self.root = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, self.root, True)
        self.project = os.path.join(self.root, "Demo.uproject")
        with open(self.project, "w") as fh:
            fh.write("{}")
        self.pw = os.path.join(self.root, "Saved", "PinWright")

    def _run(self, argv, reply):
        calls = []

        def handle(proxy, msg):
            calls.append((proxy, msg))
            return reply

        with mock.patch.object(mcp_proxy.Proxy, "handle", autospec=True, side_effect=handle), \
                mock.patch("sys.stdout", new_callable=io.StringIO) as out, \
                mock.patch("sys.stderr", new_callable=io.StringIO):
            code = pinwright_cli.main(["--project", self.project] + argv)
        return code, calls, out.getvalue()

    def test_tool_sends_the_named_tool_and_arguments_to_a_gateway_bound_proxy(self):
        for is_error, code in ((False, 0), (True, 1)):
            reply = {"jsonrpc": "2.0", "id": 1, "result": {
                "isError": is_error, "content": [{"type": "text", "text": "x"}],
                "structuredContent": {"ok": not is_error}}}
            exit_code, calls, out = self._run(
                ["tool", "editor_start", '{"mode": "headless", "reason": "r"}'], reply)
            self.assertEqual(exit_code, code)
            self.assertEqual(json.loads(out), {"ok": not is_error})
            proxy, msg = calls[0]
            self.assertEqual(msg["method"], "tools/call")
            self.assertEqual(msg["params"], {"name": "editor_start",
                                             "arguments": {"mode": "headless", "reason": "r"}})
            self.assertNotIsInstance(proxy, mcp_proxy.Endpoint)
            self.assertEqual(proxy.port_file, os.path.join(self.pw, "gateway-port"))
            self.assertEqual(proxy.token_file, os.path.join(self.pw, "gateway-token"))
            self.assertEqual(proxy.uproject, self.project)

    def test_tool_without_args_sends_an_empty_object_and_rpc_error_is_exit_1(self):
        reply = {"jsonrpc": "2.0", "id": 1, "error": {"code": -32603, "message": "down"}}
        exit_code, calls, out = self._run(["tool", "editor_list"], reply)
        self.assertEqual(exit_code, 1)
        self.assertEqual(calls[0][1]["params"], {"name": "editor_list", "arguments": {}})
        self.assertEqual(json.loads(out)["message"], "down")

    def test_call_without_selector_matches_mcp_call_through_the_gateway_proxy(self):
        reply = {"jsonrpc": "2.0", "id": 1, "result": {"isError": False, "content": [],
                                                       "structuredContent": {"ok": True}}}
        exit_code, calls, _ = self._run(["call", "system.identity", "{}"], reply)
        self.assertEqual(exit_code, 0)
        proxy, msg = calls[0]
        self.assertEqual(msg["params"], {"name": "call", "arguments": {
            "method": "system.identity", "args": {}}})
        self.assertNotIsInstance(proxy, mcp_proxy.Endpoint)
        self.assertEqual(proxy.port_file, os.path.join(self.pw, "gateway-port"))
        self.assertEqual(len(calls), 1)  # handled once, never re-routed to an Endpoint

    def test_unknown_tool_is_exit_2_and_nothing_is_sent(self):
        exit_code, calls, _ = self._run(["tool", "editor_strat", "{}"], None)
        self.assertEqual(exit_code, 2)
        self.assertEqual(calls, [])

    def test_every_proxy_tool_name_is_accepted(self):
        self.assertEqual(set(pinwright_cli.TOOL_NAMES),
                         {"call"} | {tool["name"] for tool in mcp_proxy.LOCAL_TOOLS})

    def test_tools_lists_every_tool_with_its_schema(self):
        proxy = mcp_proxy.project_proxy(self.project)
        with mock.patch.object(mcp_proxy, "project_proxy", return_value=proxy), \
                mock.patch.object(proxy, "refresh_tools", return_value=[mcp_proxy.CALL_TOOL]), \
                mock.patch("sys.stdout", new_callable=io.StringIO) as out:
            self.assertEqual(pinwright_cli.main(["--project", self.project, "tools"]), 0)
        tools = json.loads(out.getvalue())["tools"]
        self.assertEqual([tool["name"] for tool in tools], list(pinwright_cli.TOOL_NAMES))
        self.assertIn("instance", tools[0]["inputSchema"]["properties"])

    def test_start_and_stop_map_onto_the_instance_tools(self):
        ok = {"content": [], "structuredContent": {"ok": True}, "isError": False}
        with mock.patch.object(mcp_proxy.Proxy, "_editor_instance_start", autospec=True,
                               return_value=ok) as start, \
                mock.patch("sys.stdout", new_callable=io.StringIO):
            self.assertEqual(pinwright_cli.main(
                ["--project", self.project, "start", "--name", "p1", "--mode", "headless",
                 "--reason", "r", "--game", "--extra-arg=-X", "--display", "xvfb"]), 0)
        self.assertEqual(start.call_args[0][1], {
            "name": "p1", "mode": "headless", "reason": "r", "game": True, "port": 0,
            "extra_args": ["-X"], "display": "xvfb"})
        self.assertEqual(start.call_args[1], {"launched_by": "pinwright_cli"})
        exit_code, calls, _ = self._run(
            ["stop", "--name", "p1", "--save"], {"jsonrpc": "2.0", "id": 1, "result": ok})
        self.assertEqual(exit_code, 0)
        self.assertEqual(calls[0][1]["params"], {"name": "editor_instance_stop", "arguments": {
            "instance": {"name": "p1"}, "reason": "pinwright_cli stop", "save": True}})

    def test_unreal_maps_onto_the_toolset_methods_through_call(self):
        ok = {"jsonrpc": "2.0", "id": 1, "result": {"isError": False, "content": [],
                                                    "structuredContent": {"ok": True}}}
        for argv, sent in (
                (["unreal", "tools"], {"method": "toolset.list", "args": {}}),
                (["unreal", "tools", "a.B", "a.B.c"],
                 {"method": "toolset.describe", "args": {"names": ["a.B", "a.B.c"]}}),
                (["unreal", "call", "a.B.c", '{"x": 1}', "--name", "p1"],
                 {"method": "toolset.call", "args": {"toolName": "a.B.c", "arguments": {"x": 1}},
                  "instance": {"name": "p1"}}),
                (["unreal", "call", "c", "--toolset", "a.B"],
                 {"method": "toolset.call", "args": {"toolName": "c", "toolsetName": "a.B"}})):
            exit_code, calls, _ = self._run(argv, ok)
            self.assertEqual(exit_code, 0)
            self.assertEqual(calls[0][1]["params"], {"name": "call", "arguments": sent})


if __name__ == "__main__":
    unittest.main()
