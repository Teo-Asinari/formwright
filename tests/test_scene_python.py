import gc
import tempfile
from pathlib import Path

import _andcc_scene as dcc


def main():
    with tempfile.TemporaryDirectory() as directory:
        journal = Path(directory) / "session.journal"
        history = dcc.History(journal)
        mesh = history.allocate_mesh_id()
        material = history.allocate_material_id()
        image = history.allocate_image_id()
        obj = history.allocate_object_id()

        create = dcc.Transaction()
        create.create_cube(mesh)
        create.create_material(material, "Clay")
        create.create_image(image, "Albedo", 8, 4)
        create.create_object(obj, "Sculpt", mesh, material)
        assert history.commit(create) is None
        assert history.objects[0].name == "Sculpt"
        assert dcc.Transaction.deserialize(create.serialize()).serialize() == create.serialize()

        pixels = dcc.Transaction()
        pixels.write_image_region(image, 1, 1, 1, 1, [1, 2, 3, 4])
        assert history.commit(pixels) is None
        assert dcc.Transaction.deserialize(pixels.serialize()).serialize() == pixels.serialize()
        assert history.undo() is None
        assert history.redo() is None

        rename = dcc.Transaction()
        rename.rename_object(obj, "Hero")
        assert history.commit(rename) is None
        assert history.objects[0].name == "Hero"
        assert history.undo() is None and history.objects[0].name == "Sculpt"
        assert history.redo() is None and history.objects[0].name == "Hero"

        invalid = dcc.Transaction()
        invalid.delete_mesh(mesh)
        before = history.canonical_state()
        error = history.commit(invalid)
        assert error.command_index == 0 and "referenced" in error.message
        assert history.canonical_state() == before

        recovered = dcc.History.recover(journal)
        assert recovered.canonical_state() == history.canonical_state()
        assert recovered.undo_size == 0

        scene = dcc.Scene()
        decoded = dcc.Transaction.deserialize(create.serialize())
        assert scene.validate(decoded) is None
        assert scene.apply(decoded) is None
        assert scene.meshes[0].vertex_count == 24
        assert scene.images[0].width == 8

        # Returned entity snapshots own their strings independently of wrappers.
        snapshot = history.objects[0]
        del history
        gc.collect()
        assert snapshot.name == "Hero"


if __name__ == "__main__":
    main()
