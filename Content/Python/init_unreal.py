# Copyright (c) 2026 Alexander Penkin. MIT License.

"""PinWright's Python start-up script: when an enabled plugin provides Epic's ToolsetRegistry
(Unreal MCP, or ToolsetRegistry itself), offer PinWright's methods to it as a toolset. PinWright
switches no plugin on; without the registry this does nothing."""

import unreal

if hasattr(unreal, "ToolsetRegistry"):
    import pinwright

    pinwright.register_toolset()
