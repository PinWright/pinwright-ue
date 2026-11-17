# Copyright (c) 2026 Alexander Penkin. MIT License.

"""The release manifest stages every module the descriptor declares, of any Type.

Static mirror of package-fab.ps1's Assert-DescriptorModulesStaged, so a module added to or retyped
in PinWright.uplugin fails here, without PowerShell, instead of at release time.
"""

import json
import pathlib
import unittest

PLUGIN_ROOT = pathlib.Path(__file__).resolve().parents[3]


def _covered(relative, patterns):
    return any(relative == p or relative.startswith(p + "/") for p in patterns)


class ReleaseManifestModulesTests(unittest.TestCase):
    def test_every_descriptor_module_ships_its_build_cs(self):
        descriptor = json.loads((PLUGIN_ROOT / "PinWright.uplugin").read_text(encoding="utf-8-sig"))
        manifest = json.loads((PLUGIN_ROOT / "scripts" / "release-manifest.json").read_text(
            encoding="utf-8"))
        include = [entry["path"] for entry in manifest["include"]]
        for module in descriptor["Modules"]:
            build_cs = "Source/%s/%s.Build.cs" % (module["Name"], module["Name"])
            with self.subTest(module=module["Name"], type=module.get("Type")):
                self.assertTrue((PLUGIN_ROOT / build_cs).is_file(), build_cs)
                self.assertTrue(_covered(build_cs, include), "%s is not in include" % build_cs)
                self.assertFalse(_covered(build_cs, manifest["excludePaths"]), build_cs)


if __name__ == "__main__":
    unittest.main()
