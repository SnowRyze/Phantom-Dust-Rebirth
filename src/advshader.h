#pragma once
// The Advanced Shader for custom maps (docs/ADVANCED_SHADER.md): a new material shader name, LBTSADV, added to the
// game's list of shaders a map material can name. Its object borrows the game's LBTS code for lights, eye, textures
// and the light-map vertex data, but draws with pdnet's own vertex and pixel shaders (HLSL in advshader.cpp,
// compiled at start). The game's own shaders are not changed.
namespace pdnet::advshader
{
    // Installs the two hooks (game shader program lookup, map material load). Called once from gamepatches::Apply.
    void Install();
}
