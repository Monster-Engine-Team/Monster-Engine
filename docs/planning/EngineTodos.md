# Improvements and features

2. move all the code that is related with character controller, character input and other abstractions to the engine it self. these classes are generic enough to be in the engine.
4. implement an easy way to add trigger colliders in the scene to be used as a game interactor
5. make the engine's math part a separated lib.
6. implement an efficient way to render point lights in the engine.

8. implement controller input so it works on Steam Deck and other platforms.
9. improve how the debug system and the physics system fit together, so no code is duplicated.
10. implement a navigation volume that builds the navigation grid inside the selected area.