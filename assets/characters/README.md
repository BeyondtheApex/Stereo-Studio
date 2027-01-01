# Character assets

The two bundled, fully dressed adult characters are the rigged GLB releases from Grab3D. The files were renamed locally. Their content is unchanged. Both use the publisher's [CC0 1.0 dedication](https://grab3d.com/license/). The included [LICENSE.txt](LICENSE.txt) contains the publisher's notice and AI-assisted origin disclosure. Grab3D reports Meshy-assisted geometry and textures followed by Blender cleanup. These assets are ordinary fictional characters.

| Local asset | Model page | Original rigged file | SHA-256 |
| --- | --- | --- | --- |
| `studio.glb` | [Woman in Sweater](https://grab3d.com/models/characters/woman-in-sweater/) | [Publisher download](https://grab3d.com/dl/woman-in-sweater-rigged/woman-in-sweater-rigged.glb) | `6241e2c7e4cd75aa4f303919b1fe78407bb5d30baa2f6b874f6fb9054420dc83` |
| `companion.glb` | [Man in T-Shirt](https://grab3d.com/models/characters/man-in-t-shirt/) | [Publisher download](https://grab3d.com/dl/man-in-t-shirt-rigged/man-in-t-shirt-rigged.glb) | `fd28741177f5dda9942aa444b3035d11d07d80f7b70044445ececb1586d98d5f` |

Each source provides 24 skin joints, a 0.625 s run, a 1.0 s walk, and three embedded 2048 × 2048 textures. The engine treats base color as sRGB. Tangent-space normals and the packed roughness/metallic texture are linear. The source files have no individual finger skeletons.

The sibling `.face.json` files are original per-mesh measurements for the engine's procedural facial controls. Ship them alongside the GLBs to enable the supplied expression examples. They do not change either original file.

The included loader is [cgltf v1.15](https://github.com/jkuhlmann/cgltf/tree/85cd62382dfea638278962690cf515023f33ed00), pinned at commit `85cd62382dfea638278962690cf515023f33ed00` under its [MIT license](../../src/character/vendor/cgltf.LICENSE).

## Gesture library

`gestures.gltf` is an original, mesh-free motion source created in this project with [make-gestures.mjs](../../authoring/motionlib/make-gestures.mjs). It has no external buffers, sampled third-party gestures, or avatar geometry. It includes wave, offer, nod, advance, and quarterTurn clips. The last two are travel tracks for composition with a lower-body motion. Rebuild it with `node authoring/motionlib/make-gestures.mjs`. Its SHA-256 is `89ee1ab24781e9d9fc532cc74c35aaa12ea4b30ec25021bfae7cd460dfcc1e95`.

When distributing a build with the optional ozz-animation dependency enabled, include [the ozz MIT notice](../../src/character/vendor/ozz.LICENSE).
