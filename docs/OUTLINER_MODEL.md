# The Outliner's data model

How Formwright holds parenting and collection membership apart, as Blender does,
without changing what the rest of the program reads.

## What it was

`PreviewObject::parent` was the only link. A row's parent was either a
collection or an object, so an object was in one collection at most, and
parenting an object to another took it out of its collection.

## What it is

- `parent` stays the tree and transform parent. Every transform, the renderers'
  scene walks and the project format's older versions keep reading it.
- `collections` is new: further collections an object is **linked** into, by
  object index. Membership is the nearest collection up `parent` plus these.
- `instance_of` is new: on an Empty, the collection it instances, or -1.
- The Scene Collection is the root, `parent == -1`. It is drawn as a row of its
  own and is not an object, so no index, file or scene walk has to know about it.

Parenting an object to another keeps its collection: when the new parent is not
in it, the old collection becomes a link. Moving to a collection or to the root
(a drag, `Ctrl+M`) is a move: it clears the links, and an object parent with
them, as Blender's drop clears a parent.

## Visibility

An object is hidden when it or anything holding it says so, and with links a
row has several routes: it shows if **any** route shows.
`preview_tree_hidden` is that rule, used by the raster view and the tracers.

## Rows

An object in two collections has two rows, each with its own depth and holder.
`visible_depth`, `visible_holder` and `visible_kind` run parallel to `visible`.
`visible[row]` is always the object, so selection, drag and hit tests are
unchanged; a mesh-data or material row is a row of its owner with a kind.

## Instances

`outliner_instances` lists each mesh an instance shows and its matrix, nested
instances included and cycles stopped. The raster view draws them in a second
loop and the tracer adds their triangles, and those are the only two places.
A source collection's own hide and exclude do not hide its instances, which is
the usual way to work: exclude the source, place instances of it.

## Migration

Project format 34 appends, per object, the link count, the links and
`instance_of`. A project before 34 reads with no links and no instances, so its
`parent` values mean exactly what they meant and its tree looks the same.
`tests/data/projects/v32_collection_tree.andcc` was written by the format 32
code and is loaded by `tests/test_outliner_ops.cpp`. A saved project still opens
in a build before 34 only if that build is not older than the file: formats only
grow.

## Limits

- Collections are not linked into several parents, only objects.
- The raster view's fixed list holds eight lights, instances' included. glTF
  export writes what an instance shows as meshes and lights of their own.
- No modifier rows: Formwright has no modifier stack.
