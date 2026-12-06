# PTEX support

PTEX is a viable future texture backend for Formwright, especially for sculpted,
scanned, or procedurally generated meshes where authoring UVs is expensive and
texture seams are undesirable. PTEX stores a separate texture for each mesh
face, together with mipmaps and adjacency data for filtering across face
boundaries. The official implementation supports polymeshes, triangle and
quad meshes, subdivision surfaces, multiple channels, integer, half, and float
data, and metadata.

The upstream project and API are maintained by Walt Disney Animation Studios:

- <https://www.disneyanimation.com/open-source/ptex/>
- <https://github.com/wdas/ptex>
- <https://ptex.us/apidocs/>

## Fit with the current renderer

Formwright currently paints and renders through UV coordinates. `TiledRgbaImage`,
GPU paint, channel compositing, the UV editor, texel-density feedback, and glTF
texture export all assume ordinary 2D images. PTEX instead needs a face ID and
coordinates local to that face.

The recommended design is a hybrid backend:

1. Add a `PtexImage` / `PtexChannel` abstraction keyed by mesh face.
2. Store PTEX payloads as optional project blobs. The existing content-addressed
   project format is suitable for embedding or deduplicating them.
3. Use the upstream library for PTEX file I/O, mipmaps, metadata, and filtering.
4. Cache visible face textures into GPU pages or a temporary atlas for viewport
   rendering. The CPU PTEX representation should remain authoritative.
5. Add explicit PTEX-to-UV and UV-to-PTEX baking for interchange and for tools
   that require UVs, such as the current glTF path.

Direct interactive PTEX painting can follow once the cache and face-coordinate
path are established. It should use face IDs and barycentric or local-face
coordinates instead of projecting dabs into a UV atlas.

## Topology and remeshing constraint

PTEX data follows face identity and adjacency. Dynamic topology, voxel remeshing,
and surface extraction create new faces, so their textures cannot survive by
copying face IDs. A topology change needs an explicit appearance transfer:
project the old PTEX result onto the new surface, then allocate new per-face
textures. This is a bake/reprojection operation and should be visible in the
UI. The current remesh workflow therefore remains UV-independent but does not
promise automatic PTEX preservation.

PTEX is a stronger fit after topology is reasonably stable. UV textures remain
the default for glTF compatibility, ordinary image editing, and workflows that
need a shared rectangular atlas.

## Suggested implementation order

- optional CMake/vcpkg PTEX dependency and a small read/write adapter;
- project blob support and deterministic PTEX metadata validation;
- CPU PTEX preview through a bounded GPU page cache;
- PTEX/UV baking with tests for color, normal, scalar, and displacement data;
- interactive face-local painting and sparse per-face undo;
- topology-change reprojection and remesh integration.

The first milestone should be import, export, and viewport preview. Making PTEX
the default painting representation before that cache and transfer path exists
would couple topology editing, GPU sampling, undo, and project persistence too
early.

