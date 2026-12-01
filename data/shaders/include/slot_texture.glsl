#ifndef MF_SLOT_TEXTURE_GLSL
#define MF_SLOT_TEXTURE_GLSL

/**
 * Whether a slot's texture is the single clear texel MeshNetworkBuffer binds to a
 * slot without one, which then shows its vertex colour.
 */
bool slot_untextured(sampler2D held)
{
    return textureSize(held, 0) == ivec2(1) && texelFetch(held, ivec2(0), 0) == vec4(0.0);
}

#endif
