# Formwright

Formwright is a free 3D sculpting and painting app for Windows. You sculpt in
voxels, like clay, and every stroke can carry a full PBR material: colour,
metallic, roughness, emission and subsurface.

When the form is settled, the painting can carry on in texture space. One
command decimates and unwraps the sculpt and bakes its paint into texture
maps; from there, or on any UV-mapped mesh you bring in, Formwright is a full
PBR texture painter: a layer stack with masks, folders, fill and filter
layers, smart materials, and brushes that write several channels in one
stroke. Render the result in the built-in path tracer, or export glTF for
Blender, a game engine or anything else that reads it.

## Download

Get the latest Windows build from the [Releases page](../../releases). Unzip
it anywhere and run `formwright_viewport.exe`. Windows may warn that the app is
from an unknown publisher, because the build is not code-signed: choose
**More info**, then **Run anyway**.

**You need:**

- Windows 10 or 11, 64-bit.
- A graphics card and driver with OpenGL 3.3 or later. Most cards from the
  last ten years qualify; if Formwright says it cannot start its graphics,
  update your driver from NVIDIA, AMD or Intel.
- Optional: a pen tablet. Pressure works through Windows Ink.

To build it yourself, see [BUILDING.md](BUILDING.md).

## Quick start

Five minutes from a cube to a painted, textured model.

1. **Start sculpting.** A new session opens with a cube and a welcome card:
   choose **Sculpt in clay**. (Later, press `Y` or pick **Sculpt** in the mode
   menu at the top.) The cube turns into voxel clay you can build up and
   carve freely; `D` switches between voxels and a smooth surface mesh.
2. **Shape it.** Keys `1` to `8` pick brushes, or click one in the tool
   shelf. Right-drag sizes the brush: sideways for the radius, up and down
   for strength. `Ctrl+Z` undoes. Middle-drag orbits the view, Shift+middle-drag
   pans and the wheel zooms, as in Blender.
3. **Paint materials.** Press `T` until the tool is **Paint**, choose a
   material in the Tool panel on the right, and paint. Gold, rubber,
   glowing paint and skin all live in the clay itself. Turn on **Sculpt with
   this material** and new clay comes out already painted.
4. **Finish the sculpt.** `Tab` or `Y` puts the result back onto the object.
5. **Make a textured copy.** **File > Game-Ready Copy** builds a light copy
   beside your sculpt (20,000 triangles, 2K texture maps) with your paint
   baked into its textures.
6. **Keep painting.** Select the copy and press `P` to texture paint it.
   `Ctrl+N` adds a layer, `Shift+1` to `Shift+6` arm the channels a stroke
   writes, and `B` cycles paint, blur, smudge, clone and fill. See
   [Texture painting](#texture-painting) below.
7. **Export.** Select the copy and use **File > Export glTF** (`Ctrl+Shift+E`)
   to write a `.glb` file. **File > Export for Engine** makes the copy and
   exports it in one go, straight from the sculpt.
8. **Save.** `Ctrl+S` saves the whole project, voxels and paint included.
   The first time, it asks where (it suggests `Documents\Formwright`).

Lost? `Ctrl+P` searches every command by name, `F1` lists the keys, and
Formwright writes a recovery copy of unsaved work every few minutes.

## Texture painting

Voxel paint lives in the clay, so it needs no UVs. Once a model has them,
whether it is a decimated copy of a sculpt or a mesh you imported, `P` opens
a GPU texture-painting session on it, seeded from its material so nothing is
lost.

- **Six PBR channels:** base colour, roughness, metallic, normal, height and
  emission. Arm any of them and one stroke writes them all.
- **Layers** with normal, multiply, add and screen blending, folders,
  per-layer opacity and visibility.
- **Masks** that stack painted strokes, procedural generators, fills and
  levels, and can be anchored to the layers below.
- **Fill layers, filter layers and smart materials:** 41 procedural
  materials and 15 smart materials that read baked curvature and ambient
  occlusion to place wear, dirt and patina.
- **Tools:** paint, blur, sharpen, smudge, clone and fill, with pressure,
  symmetry and tri-planar fills.
- **Baking:** a guided five-step bake from a high-poly sculpt to the
  low-poly's UVs, for normal, height, AO, curvature and the PBR maps.

The [PBR painting guide](docs/PBR_PAINTING.md) covers each in detail.

## Using your model elsewhere

| Tool | How to bring in a `.glb` |
| --- | --- |
| Blender | **File > Import > glTF 2.0** |
| Unreal Engine 5 | Drag the file into the Content Browser |
| Godot 4 | Drop the file into the project folder |
| Unity | Install the free **glTFast** package (Package Manager), then drop the file into Assets |

Formwright also opens glTF, OBJ and Blender `.blend` files (`Ctrl+O`, or drag
one onto the window), so you can start from an existing model.

## Learn more

- [User guide](docs/USER_GUIDE.md): every mode and tool in detail.
- [Keyboard reference](docs/KEYBOARD_SHORTCUTS.md): every shortcut, by mode.
- [Voxel sculpting](docs/VOXEL_SCULPTING.md),
  [PBR painting](docs/PBR_PAINTING.md) and
  [sculpt workflow notes](docs/painting-sculpting.md).
- [glTF compatibility](docs/GLTF_COMPATIBILITY.md): what survives export.
- [Driving Formwright from scripts and AI agents](docs/AGENT_DRIVEN_WORKFLOW.md).
- [Building and architecture](BUILDING.md), and the
  [documentation index](docs/README.md).

## Licence

Formwright is free software, licensed under the [GNU General Public License,
version 3](LICENSE). Third-party code under `third_party/` keeps its own
licence, alongside it.
