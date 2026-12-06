# Project package format and durability

An `.andcc` project starts with `ANDCCPRJ`, a little-endian version, stored
payload size, and FNV-1a checksum. Readers accept versions 1 through 27 and run
one consecutive migration ladder after validation.

| Version | Addition | Migration to current state |
| --- | --- | --- |
| 1 | Transactional scene | Later collections default empty. |
| 2 | Material documents, volumes, journal | Later painted stacks default empty. |
| 3 | Painted texture stacks | Authored flags default false. |
| 4 | Authored painted-channel flags | Subsurface is added as transparent and unauthored, using base-color dimensions. |
| 5 | Subsurface and seam marks | Preview snapshot defaults absent. |
| 6 | Complete preview snapshot | Sibling order defaults to zero. |
| 7 | Outliner sibling order | No model change; v8 changes only outer framing. |
| 8 | Bounded zlib/raw payload frame | No model change; v9 changes payload ownership. |
| 9 | Validated content-addressed blob table | No model change; v10 adds a camera field. |
| 10 | Camera display size | Display size defaults to one unit; v11 changes only mesh storage. |
| 11 | Binary mesh geometry blobs | World settings default absent. |
| 12 | World settings (source, HDRI path, strength, rotation, background) | Painted stacks default to one object. |
| 13 | Painted stacks shared between objects | No model change; v14 changes only outer framing. |
| 14 | Chunked zlib compression past 64 MiB | No model change; v15 changes only outer framing. |
| 15 | zstd chunks, compressed without assembling the payload | Outliner state defaults absent. |
| 16 | Outliner expanded rows (persistent ids) | Draws get no subsurface, radius 0.12/0.06/0.03. |
| 17 | Per-draw subsurface weight and RGB radius | Painted stacks are not recorded as bound; opening binds them. |
| 18 | Painted stacks recorded as bound to the preview textures | Rest matrices default to identity, units to none, orthographic aspect to square, samplers to glTF's defaults. |
| 19 | Interchange round trip: object rest matrices, import units, orthographic aspect, texture samplers | Draws carry no face sets or hidden triangles. |
| 20 | Surface sculpt face sets and hidden triangles per draw (each list empty or one entry per triangle) | Layers have no mask and are not fills. |
| 21 | Painted layers gain a gray mask (or none), a mask-enabled flag, a fill layer's material graph JSON and its UV repeats; blend values 4-9 add overlay, soft light, darken, lighten, difference, subtract | Masks carry no stack: one paint effect covering everything. |
| 22 | Painted layer masks gain their mask-stack JSON and the RGBA8 texture their paint effects read (premultiplied, alpha the coverage) | Normal and height have no 16-bit texels. |
| 23 | Painted normal and height channels may carry RGBA16 texels alongside their RGBA8 compatibility copy | No layer is a filter layer. |
| 24 | Painted layers may be filter layers: their `layer_filter_to_json`, applied to the stack below in the channels flagged authored | Layers are numbered in stack order. |
| 25 | Painted layers carry an id, unique within their stack, which anchor mask effects name them by | Fills are UV-mapped. |
| 26 | Painted layers carry a fill projection (0 UV, 1 tri-planar) and a tri-planar blend sharpness (1 to 32) | Superseded by 27. |
| 27 | Painted layers carry a folder flag and the id of the folder holding them (0 for none); a member sits below its folder | No triangle was sculpted by hand. |
| 28 | Each draw's regions end with its hand flags, one byte per triangle (or none): the triangles sculpted by hand, which the agent's strokes leave alone | Cameras have depth of field off. |
| 29 | The preview payload ends with each camera's depth of field: on (u32), f-stop and focus distance (scene units) | Draws have the default BSDF inputs. |
| 30 | Then each draw's BSDF inputs (`BsdfInputs`): emission colour and strength, alpha, alpha mode (u32), alpha cutoff, transmission, IOR, coat and its roughness, sheen, its roughness and tint, specular level and tint | No material is named. |
| 31 | Then the named materials (count; each its name, base colour, roughness, metallic, six map slots, subsurface weight and radius, BSDF inputs) and each draw's material index (-1 for none) | Lights stay points. |
| 32 | Then per light its radius, angle, area shape (square, rectangle, disk, ellipse), size, size Y and axis; a light's type may be 3, area | No row is excluded, unselectable, a holdout or indirect only, and none has a colour tag. |
| 33 | Then per object a flags word (1 exclude, 2 not selectable, 4 holdout, 8 indirect only) and its colour tag (u32, 0 to 8) | No object is linked into a further collection; no Empty instances one. |
| 34 | Then per object its link count (u32), those collections' indices, and the collection it instances (-1 for none) | Every object is visible to every ray type. |
| 35 | Then per object its ray visibility (u32: the camera, diffuse, glossy, transmission and shadow ray bits) | No material has a volume; every one has a surface. |
| 36 | Then each draw's, then each named material's, volume: density, colour, absorption colour, anisotropy, emission colour and strength, and whether it has a surface | Emission sampling is Auto, apertures are round, and no camera has a focus object. |
| 37 | Then each draw's, then each named material's, Emission Sampling (u32: none, auto, front, back, both), and per camera its aperture blades (u32), rotation (radians), ratio, and focus object (i32, -1 for none) | Every object is smooth shaded. |
| 38 | No new fields: bit 32 of each object's Outliner flags word (format 33) is Shade Flat | No paint stack remembers a high-poly bake source. |
| 39 | Then, after the painted binding flag, per painted stack the name of the high-poly object its Baked details layer was baked from (string, empty for the object itself) | Current format. |

The v8+ frame declares its expanded size before decode, which must be exactly
the byte count produced. Codec 0 is raw and codec 1 one zlib stream, both
limited to 2 GiB (zlib's `int` sizes; 512 MiB before v11 turned away real
7M-triangle scenes). In v14 a payload past 64 MiB is codec 2: a chunk count,
then per 64 MiB chunk its expanded size and an independent zlib stream,
compressed and decoded in parallel. From v15 it is codec 3, the same frame
with zstd streams and chunks of up to 64 MiB cut from the payload's pieces
where they lie, so the payload is never assembled to be written. Both are
limited to 16 GiB; an imported scene with 4K Impasto paint stacks reaches
2 GiB and saves in under 4 s (zlib took 16 s). From v11
each mesh's vertices and indices are blobs of little-endian floats and
`uint32`s rather than part of the scene transaction's text, which cost about
66 bytes per vertex. The v9 blob table is
sorted by address. Every blob is rehashed before any logical reference is
resolved; duplicate, mismatched, and missing entries are rejected. Blobs are
opaque bytes and cannot reference one another, so the format cannot encode a
blob-reference cycle.

## Save and recovery protocol

1. Write and flush `<project>.tmp`.
2. Force the temp file to stable storage.
3. Copy an existing main file to `<project>.bak` and force the backup.
4. Atomically replace the main name with the temp file.
5. On POSIX, fsync the containing directory so the rename is durable.

Load ignores a leftover temp file. It validates the main package completely and
falls back to the last-good backup if the main file is missing or corrupt.

Linux exercises file fsync, directory fsync, stale-temp handling, corrupt-main
backup recovery, and failed replacement cleanup in the normal test suite.
Windows uses a write-open `_commit` for files and
`MoveFileExW(MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)` for install.
That code compiles, but native Windows interruption and filesystem durability
remain a platform smoke-test item; Linux results are not presented as proof of
Windows storage behavior.

## Preview geometry compaction before save

Editing keeps superseded draw/vertex/index buffers while undo can refer to them.
The viewport compacts its private project preview before serialization: only
object-owned draws and the vertex/index records they reference are packed. A
legacy preview without objects retains all draws. Hidden objects and shared
draw bindings remain present; no coincident positions are welded, so UV seams,
hard normals and disconnected corners retain their distinct records. Materials,
face sets, hidden/hand face masks, hierarchy, cameras and texture data survive.
The live scene and undo bindings are not rewritten by saving.

Loading compacts older preview snapshots before building viewport caches. This
also removes old on-disk edit buffers without changing the package version or
raising the 20M-vertex/40M-triangle parser bounds. Invalid referenced ranges are
rejected before compaction mutates its input. A genuinely oversized referenced
mesh remains subject to the package limit.

Mesh splits mark the project unsaved, including when a later save fails. A failed
encode occurs before the atomic file replacement, preserving the prior save.
