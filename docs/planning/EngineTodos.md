# Improvements and features

2. move all the code that is related with character controller, character input and other abstractions to the engine it self. these classes are generic enough to be in the engine.
4. implement an easy way to add trigger colliders in the scene to be used as a game interactor
5. make the engine's math part a separated lib.
6. implement an efficient way to render point lights in the engine.

8. implement controller input so it works on Steam Deck and other platforms.
9. improve how the debug system and the physics system fit together, so no code is duplicated.
10. implement a navigation volume that builds the navigation grid inside the selected area.

## Forest scenes

- **Vegetation visibility and streaming.** The forest house has 11,287 small cover instances after thinning. Distance culling in the game still leaves their ECS records and shared models resident. Add spatial batches with per-species ranges, hysteresis, gradual transitions, separate shadow ranges and a residency budget. Use the editor camera outside play mode. Measure visible instances, CPU submission, GPU time and memory on the same walk.
- **Texture preparation and packaging.** A cold forest load spends time building block texture cache entries before the first frame. The package also copies the whole source texture library. Cook reachable textures, including layered material dependencies, during packaging. Report cold and warm times to first frame and package size.
- **Scene environment parity.** Expose cloud layers, height fog and foliage distance settings as serialized scene data shared by the editor and player. Compare at identical cameras, exposure and wind time.
- **Outdoor lighting diagnostics.** On the original woodland trail, the GI view contained valid surfaces but the indirect contribution at fixed exposure was small under the canopy. Compare cutout and voxel coverage, sky visibility and bounced light against per-pixel reference rays in a static grove. Report linear irradiance and GPU time before changing defaults.
- **Profiling capacity.** Vulkan reported more than 2048 queries in a forest frame. Track dropped timings and scale the query budget without synchronous readback.
