# Copyright (c) 2026 Alexander Penkin. MIT License.

"""Unit tests for mcp_proxy's instance surface: call's `instance` selector and the
editor_instance_list / editor_instance_start / editor_instance_stop tools.

Pure stdlib with a temporary project folder; instance files name this test process's own pid (alive,
started before the file), and every socket and launch is mocked.
"""

import json
import os
import shutil
import sys
import tempfile
import unittest
from unittest import mock

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))

import mcp_proxy  # noqa: E402

OK = {"content": [{"type": "text", "text": "ok"}], "structuredContent": {"ok": True},
      "isError": False}


class InstanceToolsTests(unittest.TestCase):
    def setUp(self):
        self.root = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, self.root, True)
        self.project = os.path.join(self.root, "Demo.uproject")
        with open(self.project, "w") as fh:
            fh.write("{}")
        self.pw = os.path.join(self.root, "Saved", "PinWright")
        patcher = mock.patch.object(mcp_proxy, "_user_settings_dir", return_value=None)
        patcher.start()
        self.addCleanup(patcher.stop)
        self.proxy = mcp_proxy.project_proxy(self.project)

    def _write(self, rel, data):
        path = os.path.join(self.pw, rel)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "w") as fh:
            json.dump(data, fh)
        return path

    def _instance(self, port, name=None):
        pid = os.getpid()
        self._write(os.path.join("instances", "%d.json" % pid), {
            "pid": pid, "port": port, "token": "secret", "kind": "game", "project": self.project})
        if name:
            self._write(os.path.join("cli-names", name + ".json"), {"name": name, "pid": pid})
        return pid

    def _tool(self, name, arguments):
        return self.proxy.handle({"jsonrpc": "2.0", "id": 9, "method": "tools/call",
                                  "params": {"name": name, "arguments": arguments}})

    def test_tools_list_adds_the_instance_tools_and_the_call_selector(self):
        with mock.patch.object(self.proxy, "refresh_tools", return_value=[mcp_proxy.CALL_TOOL]):
            tools = self.proxy.handle({"jsonrpc": "2.0", "id": 1, "method": "tools/list"})
        tools = tools["result"]["tools"]
        names = [tool["name"] for tool in tools]
        for name in ("editor_instance_list", "editor_instance_start", "editor_instance_stop"):
            self.assertIn(name, names)
        self.assertIn("instance", tools[0]["inputSchema"]["properties"])
        self.assertNotIn("instance", mcp_proxy.CALL_TOOL["inputSchema"]["properties"])

    def test_call_with_instance_forwards_to_its_port_and_token_without_the_selector(self):
        self._instance(40007, name="play1")
        posted = []

        def post(endpoint, payload, url, timeout):
            posted.append((url, endpoint._read_token(), payload))
            if payload.get("method") == "ping":
                return {"jsonrpc": "2.0", "id": payload["id"], "result": {"editorReady": True}}
            return {"jsonrpc": "2.0", "id": payload["id"], "result": OK}

        with mock.patch.object(mcp_proxy.Proxy, "_post", autospec=True, side_effect=post):
            response = self._tool("call", {"method": "actor.list", "args": {},
                                           "instance": {"name": "play1"}})
        self.assertEqual(response["result"], OK)
        url, token, payload = posted[-1]
        self.assertEqual((url, token), ("http://127.0.0.1:40007/mcp", "secret"))
        self.assertEqual(payload["params"]["arguments"], {"method": "actor.list", "args": {}})

    def test_call_with_unknown_or_malformed_instance_is_refused_before_any_request(self):
        self._instance(40007, name="play1")
        with mock.patch.object(mcp_proxy.Proxy, "_post", autospec=True) as post:
            missing = self._tool("call", {"method": "x.y", "instance": {"name": "nope"}})
            bad = self._tool("call", {"method": "x.y", "instance": {"pid": 1, "port": 2}})
        post.assert_not_called()
        self.assertEqual(missing["result"]["structuredContent"]["error"], "INSTANCE_NOT_FOUND")
        self.assertEqual(bad["result"]["structuredContent"]["error"], "INVALID_ARGUMENTS")

    def test_instance_list_probes_each_instance_and_hides_its_token(self):
        pid = self._instance(40007, name="play1")
        with mock.patch.object(mcp_proxy.Proxy, "_probe_state", autospec=True,
                               return_value=("alive", None)):
            result = self._tool("editor_instance_list", {})["result"]
        entries = result["structuredContent"]["instances"]
        self.assertEqual([(e["pid"], e["port"], e["name"], e["state"]) for e in entries],
                         [(pid, 40007, "play1", "alive")])
        self.assertNotIn("token", entries[0])

    def test_instance_start_refuses_a_held_name_and_a_bad_name(self):
        self._instance(40007, name="play1")
        with mock.patch.object(mcp_proxy.Proxy, "_editor_start", autospec=True) as start:
            held = self._tool("editor_instance_start",
                              {"name": "play1", "mode": "headless", "reason": "r"})
            bad = self._tool("editor_instance_start",
                             {"name": "../x", "mode": "headless", "reason": "r"})
        start.assert_not_called()
        self.assertEqual(held["result"]["structuredContent"]["error"], "INSTANCE_IN_USE")
        self.assertEqual(bad["result"]["structuredContent"]["error"], "INVALID_ARGUMENTS")

    def test_instance_start_launches_through_an_endpoint_on_its_own_port(self):
        seen = []

        def start(endpoint, args, launched_by):
            seen.append((endpoint, args, launched_by))
            endpoint.on_spawn(os.getpid())
            return {"content": [], "structuredContent": {"success": True}, "isError": False}

        with mock.patch.object(mcp_proxy.Proxy, "_editor_start", autospec=True,
                               side_effect=start):
            result = self._tool("editor_instance_start", {
                "name": "play1", "mode": "offscreen", "reason": "r", "game": True,
                "map": "/Game/M"})["result"]
        endpoint, args, launched_by = seen[0]
        self.assertIsInstance(endpoint, mcp_proxy.Endpoint)
        self.assertIsNone(endpoint.port_file)  # never the primary slot's gateway-port
        self.assertEqual(launched_by, "editor_instance_start")
        self.assertEqual(args["extra_args"][:2], ["-PinWrightPort=0", "-game"])
        self.assertTrue(args["extra_args"][2].endswith(os.path.join("Logs", "Demo-play1.log")))
        self.assertEqual((args["mode"], args["map"]), ("offscreen", "/Game/M"))
        self.assertEqual((result["structuredContent"]["name"],
                          result["structuredContent"]["kind"]), ("play1", "game"))
        with open(os.path.join(self.pw, "cli-names", "play1.json")) as fh:
            self.assertEqual(json.load(fh)["pid"], os.getpid())

    def test_an_instance_launched_with_user_dir_is_found_under_that_dir(self):
        # -UserDir moves FPaths::ProjectSavedDir, so the instance file lands under <dir>/Saved.
        def start(endpoint, args, launched_by):
            pid = endpoint.launched_pid = os.getpid()
            endpoint.on_spawn(pid)
            path = os.path.join(self.root, "Client2", "Saved", "PinWright", "instances",
                                "%d.json" % pid)
            os.makedirs(os.path.dirname(path))
            with open(path, "w") as fh:
                json.dump({"pid": pid, "port": 27311, "token": "t", "kind": "game",
                           "project": self.project}, fh)
            return {"content": [], "structuredContent": {"success": True}, "isError": False}

        with mock.patch.object(mcp_proxy.Proxy, "_editor_start", autospec=True,
                               side_effect=start):
            result = self._tool("editor_instance_start", {
                "name": "client2", "mode": "offscreen", "reason": "r", "game": True,
                "extra_args": ["-UserDir=Client2"]})["result"]
        self.assertEqual(result["structuredContent"]["port"], 27311)
        found = mcp_proxy.select_instance(mcp_proxy.load_instances(self.project), name="client2")
        self.assertEqual(found["port"], 27311)

    def test_instance_stop_quits_through_editor_quit_and_never_kills(self):
        self._instance(40007, name="play1")
        quit_ok = {"jsonrpc": "2.0", "id": 1, "result": OK}
        with mock.patch.object(mcp_proxy.Endpoint, "rpc", autospec=True,
                               return_value=quit_ok) as rpc, \
                mock.patch.object(mcp_proxy.Endpoint, "_wait_for_endpoint_down", autospec=True,
                                  side_effect=[True, False]):
            stopped = self._tool("editor_instance_stop",
                                 {"instance": {"name": "play1"}, "save": True, "force": True})
            slow = self._tool("editor_instance_stop", {"instance": {"port": 40007}})
        endpoint, method, quit_args = rpc.call_args_list[0][0]
        self.assertEqual(endpoint.url, "http://127.0.0.1:40007/mcp")
        self.assertEqual((method, quit_args), ("editor.quit", {
            "reason": "editor_instance_stop", "save": True, "force": True}))
        self.assertFalse(stopped["result"]["isError"])
        self.assertTrue(stopped["result"]["structuredContent"]["stopped"])
        self.assertTrue(slow["result"]["isError"])
        self.assertEqual(slow["result"]["structuredContent"]["error"], "EDITOR_STOP_TIMEOUT")

    def test_instance_stop_takes_an_empty_selector_as_the_primary_editor(self):
        os.makedirs(self.pw, exist_ok=True)
        with open(os.path.join(self.pw, "gateway-port"), "w") as fh:
            fh.write("40009")
        with mock.patch.object(mcp_proxy.Endpoint, "rpc", autospec=True, return_value={
                "jsonrpc": "2.0", "id": 1, "result": OK}) as rpc,                 mock.patch.object(mcp_proxy.Endpoint, "_wait_for_endpoint_down", autospec=True,
                                  return_value=True):
            stopped = self._tool("editor_instance_stop", {"instance": {}, "discard": True})
        self.assertFalse(stopped["result"]["isError"], stopped)
        self.assertEqual(rpc.call_args_list[0][0][0].url, "http://127.0.0.1:40009/mcp")

    def test_instance_stop_relays_a_refused_quit_and_validates_first(self):
        self._instance(40007, name="play1")
        refused = {"content": [{"type": "text", "text": "UNSAVED_CHANGES"}],
                   "structuredContent": {"error": "UNSAVED_CHANGES"}, "isError": True}
        with mock.patch.object(mcp_proxy.Endpoint, "rpc", autospec=True, return_value={
                "jsonrpc": "2.0", "id": 1, "result": refused}), \
                mock.patch.object(mcp_proxy.Endpoint, "_wait_for_endpoint_down",
                                  autospec=True) as wait:
            relayed = self._tool("editor_instance_stop", {"instance": {"name": "play1"}})
            both = self._tool("editor_instance_stop",
                              {"instance": {"name": "play1"}, "save": True, "discard": True})
            none = self._tool("editor_instance_stop", {})
        wait.assert_not_called()
        self.assertEqual(relayed["result"], refused)
        self.assertEqual(both["result"]["structuredContent"]["error"], "INVALID_ARGUMENTS")
        self.assertEqual(none["result"]["structuredContent"]["error"], "INVALID_ARGUMENTS")


if __name__ == "__main__":
    unittest.main()
