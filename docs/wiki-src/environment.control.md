# environment.control

<!-- No prelude by design: WikiOverlay::LoadMethodSection derives the overlay file by
     stripping the last dotted segment, so `### environment.control.*` sections must
     live here (not in environment.md) to reach the generated method pages. -->

### environment.control.set_sun_position

Aim the sun from compass angles, or from a UTC date-time and a place. Give exactly one of:

- `azimuthDeg` + `elevationDeg`: the sun's compass bearing (degrees clockwise from geographic north, 90 = east) and its height above the horizon.
- `lightYawDeg` + `elevationDeg`: the light's own UE yaw, the direction its light travels. Use this when your data stores the light-travel yaw rather than a compass bearing.
- `dateTimeUtc` + `latitude` + `longitude`: ISO 8601 (`2026-06-21T14:30:00Z`; an offset such as `+02:00` is converted to UTC), latitude north-positive, longitude east-positive.

**Convention.** `northYawDeg` is the UE world yaw that points to geographic north (default `0`: north is +X, and because UE yaw turns +X towards +Y seen from above, east is +Y). A directional light shines along its forward axis from the sun towards the ground, so the light gets **pitch = -elevation, yaw = northYawDeg + azimuth + 180, roll = 0**. The response echoes `azimuthDeg`, `elevationDeg`, `northYawDeg`, `lightYawDeg`, `lightPitchDeg` and the rotation read back after the set (`appliedRotation`), so a value stored as a compass bearing and one stored as a light-travel yaw can be converted either way.

**Solar position.** `dateTimeUtc` uses the NOAA Global Monitoring Laboratory's *General Solar Position Calculations* (fractional year, equation of time, declination, hour angle). It is the geometric position: no atmospheric refraction, which lifts the apparent sun by up to about 0.6 degrees at the horizon; elsewhere it is accurate to well under a degree. The response adds `source: "solarPosition"`, the parsed `dateTimeUtc`, `latitude` and `longitude`.

**Target.** `actorName` names a `DirectionalLight` (the actor is rotated) or any other actor carrying a `DirectionalLightComponent` (that component is rotated, the actor is not; `target: "component"`). Without it, the world's first `DirectionalLight` is used, as in `set_time_of_day`. An actor with no directional light is `SUN_NOT_FOUND`. A sky system that drives its own sun from Blueprint variables overwrites a rotated component on its next construction; set its variables with `actor.set_blueprint_variables` instead (it reruns the construction script in the editor).

**Below the horizon.** A negative elevation is applied as given and adds a warning: the light then shines upward and lights no ground.

**Refusals.** No direction, two directions at once, an angle without `elevationDeg`, a date-time without `latitude`/`longitude`, an unparseable date-time, or an out-of-range angle are `INVALID_ARGUMENT`.
