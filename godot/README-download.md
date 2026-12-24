# Chomu for Godot

The Chomu add-on for Godot 4.3 and later, ready to use. The Mac library, `libchomu_godot.macos.dylib`, runs on Apple silicon and Intel, on macOS 11 and later. The Windows library, `libchomu_godot.windows.x86_64.dll`, runs on 64-bit Windows 10 and 11. A download has one of them or both, and the game runs on the systems whose library is in this folder.

1. Put this `chomu` folder into your game's `addons` folder, so that the game has `addons/chomu/chomu.gdextension`.
2. Open the game in Godot. A `Chomu` node is now among the nodes you can add.
3. Add a `Chomu` node to a scene and set its **Project Key**. The key comes from the [home page](https://chomu.ai/home/).

The [guide](https://github.com/NeosphereInc/chomu-cpp/blob/main/godot/README.md) has every method and signal.

The library contains ngtcp2 (MIT license) and OpenSSL (Apache 2.0 license). A game that ships it must include their notices, which are in the `licenses` folder with Chomu's own.
