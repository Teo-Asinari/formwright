# Transactional image storage

Scene `Image` entities own `TiledRgbaImage` CPU storage. `WriteImageRegion`
(`WI` in the canonical codec) is validated atomically and records the replaced
bytes as its inverse, so undo, redo, durable journal recovery, and deletion
restoration preserve pixels. Copying a tiled image deep-copies CPU pixels and
does not copy or alias context-bound GPU allocations.

When OpenGL, GLEW, and SDL2 are available, `dcc_opengl_tiles` provides
`OpenGlGpuTileStorage`. Each tile is an RGBA8 2D texture and upload/download use
the dirty-tile synchronization contract. The viewport creates this backend
only after its OpenGL context is current and detaches images before destroying
the context. Call `abandon_context()` after unrecoverable context loss; then
recreate the backend, attach it, and `sync_to_gpu()` from the authoritative CPU
copy once a new context exists.
