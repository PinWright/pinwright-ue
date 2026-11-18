# system.console

<!-- No prelude by design: WikiOverlay::LoadMethodSection derives the overlay file by
     stripping the last dotted segment, so the `### system.console.search` section must
     live here (not in system.md) to reach the generated system.console.search page. -->

### system.console.search

Search the live console registry. Pass exactly one of `query` (non-empty substring) or `names` (exact names). Optional: `kind` (`"variable"`, `"command"`, or `"any"`, default `"any"`), `limit` (1-500, default 50), and projections: `namesOnly: true` drops `help`, while `fields` allow-lists `name`/`kind`/`help`/`currentValue`/`setBy`/`flags`. Broad default queries emit full help per row and may spill to a file; use a projection, narrower `query`, or smaller `limit` to keep the result inline.

**`setBy` is who holds the value, `flags` is what the object is.** Each variable row carries `setBy`, the engine's name for the priority its current value was written at (`Constructor`, `Scalability`, `GameSetting`, `ProjectSetting`, `SystemSettingsIni`, `DeviceProfile`, `Commandline`, `Code`, `Console`, ...). The engine silently discards a `Set` at a lower priority than the current one, so a value at `Console` will not move when the Scalability panel or `performance.set_scalability` (both at `Scalability`) write it — `setBy` is how to see that pin before the write rather than after it fails.

**Read known names in one call with `names`.** `{"names": ["r.ScreenPercentage", "t.MaxFPS"], "fields": ["currentValue", "setBy"]}` does an exact, case-insensitive registry lookup per name (no substring walk) and returns one row per name in request order, each with `found` (`false` for a name that is not a registered console object) and `name` always present. `kind` and `limit` do not apply; `totalMatches` counts the found names. Use it for the read-back after a batch of sets instead of one `query` search per CVar.

Use this before `system.console_command` or `editor.console_command` when you know the rough name but not the exact command/CVar.
