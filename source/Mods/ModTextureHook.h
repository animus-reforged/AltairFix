#ifndef ALTAIRFIX_GAME_MODTEXTUREHOOK_H
#define ALTAIRFIX_GAME_MODTEXTUREHOOK_H

#include <d3d9.h>

namespace AltairFix::Game::ModTextureHook
{
    /// @brief Hooks the DX9 SetTexture function to substitute modded textures.
    ///
    /// The vtable write is performed once on the render thread. The hook
    /// resolves each texture through the mod loader before forwarding to the
    /// original DX9 implementation.
    ///
    /// @param device Live Direct3D 9 device.
    void Install(IDirect3DDevice9* device);

    /// @brief Removes the hook before the ASI is unloaded.
    void Shutdown();
} // namespace AltairFix::Game::ModTextureHook

#endif // ALTAIRFIX_GAME_MODTEXTUREHOOK_H
