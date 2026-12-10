# `sdf`: an implicit-solid generator with its own statement vocabulary

Some solids are easy to state and miserable to model as meshes: a poured-concrete pool whose wall is
"vertical, then a 2 m fillet into a floor that follows a survey grid", a ramp sitting in a lower
level, a berm or banked turn on a track, a rock, a cave, an overhang. Each is a few numbers as a
distance field and hundreds of booleans, lofts and repairs as triangles. We added one generator,
`sdf`, whose `{ … }` block holds signed-distance statements combined in order; the compiler samples
the field on a voxel lattice, meshes it, and simplifies the result. The first consumer is a host
project's skatepark concrete (deck levels, bowls, pools, a flow course with hips and spines), which
had been imported as a 1.2 M-triangle mesh because nothing in the format could state it.

## Decision

- **A generator, not a new block kind.** `sdf voxel= region= reduce= { … }` is an ordinary part op
  (`bGenerator`), so material slots, `color=`, `at=` / `rotate=` / `scale=`, the merge, collision,
  UV ops and the health report all apply unchanged. Its block is parsed in a fourth op context,
  `sdf`, so `box`, `sphere` and `capsule` mean exact distance shapes there and mesh generators in a
  part, the way `collision` already reuses those names.
- **Generic primitives, statement order as priority.** `heightfield` (ground below a field),
  `prism` (an outline extruded between two fields; `replace=true` clears its column first, so a
  later prism wins and a lower level can sit inside a higher one), `carve` (a pocket below a rim
  outline: vertical extension, a transition of `radius` into the floor, or a straight `bank`),
  `mound` (cosine-shouldered bump / ridge / mesa, standalone or raising a carve floor), `box`,
  `sphere`, `capsule`, and `union` / `subtract` / `intersection` blocks with a smooth `blend=`. Nothing
  in the vocabulary names a skatepark; the host's emitter maps its zones, pockets and floor
  additions onto these.
- **Fields are flattened spellings, not objects.** A height, floor or radius is one of `top=`,
  `top_plane=(z0, gx, gy)`, `top_points=[(x, y, v), …]` (inverse distance) or `top_grid="f.npy"`. The
  value system has no map type, and prefixed scalars are the precedent for nested engine options.
  Two spellings of one slot are `PWMODEL_FIELD_CONFLICT`.
- **Dense samples stay data.** A survey grid is referenced as a `.npy` file plus a `.json` sidecar
  (`x0`, `y0`, `cell`), resolved against the source file's directory. Inlining 100 k samples would
  make the text a dump; the design rule that a heightfield *is* its data still holds, and the
  grid's edits happen in the grid, not by regenerating it from parameters.
- **Marching tetrahedra, single-threaded meshing, parallel sampling.** The 256-case marching-cubes
  table (the engine's `FMarchingCubes`) has ambiguous faces that leave holes, and its parallel path
  emits vertices in scheduling order. The Kuhn 6-tetrahedron split has no ambiguity, so the surface
  is watertight and manifold by construction; it is emitted in lattice order, so identical text gives
  an identical mesh. Field sampling is `ParallelFor` over columns, each written by one task.
- **Regions tile.** `region=(x0, y0, x1, y1)` bounds the X-Y samples; Z is derived and snapped to the
  global voxel lattice, and `reduce=` never moves region-boundary vertices, so adjacent files on one
  lattice meet exactly. That is how a large site stays under `GEOM_MAX_TRIANGLES_PER_DYNAMIC_MESH`:
  one file per tile. The cap itself is unchanged (it guards the boolean, subdivision and mesh-load
  paths that allocate from it, not this generator), and a separate 64 M-sample lattice budget
  (256 MB of field) bounds the generator's own memory.

## Considered options

- **A skatepark op** (`concrete_site` with zones and pockets). Rejected by the owner: it would help
  nobody building an unrelated level, which is the plugin's acceptance test.
- **Importing the dense mesh.** Works today through `asset.import`, but the mesh is not editable: a
  wall radius or a deck level is a re-run of an external script and a re-import.
- **Engine `FMarchingCubes` + sorting the output.** Sorting fixes the ordering but not the
  ambiguous-face holes; an open interior edge would break the open-surface gate below.
- **A heightfield-only construct.** Cannot express vertical walls, overhangs, caves or a pool's
  extension, which are the reason the construct exists.

## Consequences accepted

- A surface that reaches the region's sides or bottom is **open** there (`isClosed` false). The gate
  for such a tile is: manifold, consistently oriented, no self-intersections, one component, and
  every boundary edge on a region side. A shape inside its region is closed and takes the ordinary
  `isClosed && signedVolume > 0` gate.
- Detail finer than one voxel is lost, and marching tetrahedra emit roughly twice the triangles of
  marching cubes before `reduce=`; authors set `reduce=` for the density they want.
- `prism replace=true` clears exactly at its outline, so walls sit on their outlines; a one-voxel
  strip re-adds earlier solid below the lower top so equal-height levels join without a crack.
  `grow=` stands a level's walls proud of its outline (park_geo grows every zone by 2 cm), and a
  carve's `cap=` clears the blade such a grown level would leave along a rim.
- Sharp edges that do not follow the lattice mesh as a saw-tooth up to about half a voxel deep
  (measured on a probe at 5 cm: 2.2 cm max, face normals off 40-50°; smooth parts 0.08 cm and 3°).
  The remedy is a radius, not a smarter mesher: `carve edge=` rounds a rim, and at 2 voxels the
  error falls to 0.17 voxel. Dual contouring would keep edges sharp, but it has no watertight
  guarantee, so it was not adopted. `prism` edges have no radius yet.
- Decimation is bounded: no collapse may move the surface more than 0.1 voxel, so `reduce` is a
  ceiling and decimation cannot add saw of its own.
- A carve's `foot=` (wall depth read at the wall foot, Gaussian-smoothed with `foot_blur=`) and
  `rim_smooth=` (rim profile along the outline) are computed on the region's lattice, padded by
  eight samples so neighbouring tiles agree, rather than evaluated per point: they are the two
  statements whose value at a point depends on samples around it.
