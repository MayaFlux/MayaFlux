#pragma once

#include "MayaFlux/Transitive/Reflect/Describe.hpp"

#ifndef MAYAFLUX_REFLECT_SCAN

namespace MayaFlux::Reflect::Generated {

template <>
struct Description<::MayaFlux::Kakshya::MeshAssemblyChannel> {
    static constexpr std::string_view name = "MayaFlux::Kakshya::MeshAssemblyChannel";

    static constexpr auto members()
    {
        return std::tuple {
            Member<&::MayaFlux::Kakshya::MeshAssemblyChannel::row> { "row" },
            Member<&::MayaFlux::Kakshya::MeshAssemblyChannel::translation> { "translation" },
            Member<&::MayaFlux::Kakshya::MeshAssemblyChannel::rotation> { "rotation" },
            Member<&::MayaFlux::Kakshya::MeshAssemblyChannel::scale> { "scale" },
            Member<&::MayaFlux::Kakshya::MeshAssemblyChannel::before> { "before" },
            Member<&::MayaFlux::Kakshya::MeshAssemblyChannel::after> { "after" },
        };
    }
};

template <>
struct Description<::MayaFlux::Kakshya::MeshAssemblyGroup> {
    static constexpr std::string_view name = "MayaFlux::Kakshya::MeshAssemblyGroup";

    static constexpr auto members()
    {
        return std::tuple {
            Member<&::MayaFlux::Kakshya::MeshAssemblyGroup::source> { "source" },
            Member<&::MayaFlux::Kakshya::MeshAssemblyGroup::material> { "material" },
            Member<&::MayaFlux::Kakshya::MeshAssemblyGroup::rows> { "rows" },
        };
    }
};

template <>
struct Description<::MayaFlux::Kakshya::MeshAssemblyMaterial> {
    static constexpr std::string_view name = "MayaFlux::Kakshya::MeshAssemblyMaterial";

    static constexpr auto members()
    {
        return std::tuple {
            Member<&::MayaFlux::Kakshya::MeshAssemblyMaterial::name> { "name" },
            Member<&::MayaFlux::Kakshya::MeshAssemblyMaterial::diffuse_path> { "diffuse_path" },
            Member<&::MayaFlux::Kakshya::MeshAssemblyMaterial::diffuse_embedded> { "diffuse_embedded" },
            Member<&::MayaFlux::Kakshya::MeshAssemblyMaterial::facets> { "facets" },
        };
    }
};

template <>
struct Description<::MayaFlux::Kakshya::MeshAssemblyMotion> {
    static constexpr std::string_view name = "MayaFlux::Kakshya::MeshAssemblyMotion";

    static constexpr auto members()
    {
        return std::tuple {
            Member<&::MayaFlux::Kakshya::MeshAssemblyMotion::name> { "name" },
            Member<&::MayaFlux::Kakshya::MeshAssemblyMotion::channels> { "channels" },
            Member<&::MayaFlux::Kakshya::MeshAssemblyMotion::weights> { "weights" },
            Member<&::MayaFlux::Kakshya::MeshAssemblyMotion::tracks> { "tracks" },
        };
    }
};

template <>
struct Description<::MayaFlux::Kakshya::MeshAssemblyPlacement> {
    static constexpr std::string_view name = "MayaFlux::Kakshya::MeshAssemblyPlacement";

    static constexpr auto members()
    {
        return std::tuple {
            Member<&::MayaFlux::Kakshya::MeshAssemblyPlacement::name> { "name" },
            Member<&::MayaFlux::Kakshya::MeshAssemblyPlacement::parent> { "parent" },
            Member<&::MayaFlux::Kakshya::MeshAssemblyPlacement::source> { "source" },
            Member<&::MayaFlux::Kakshya::MeshAssemblyPlacement::material> { "material" },
            Member<&::MayaFlux::Kakshya::MeshAssemblyPlacement::skeleton> { "skeleton" },
            Member<&::MayaFlux::Kakshya::MeshAssemblyPlacement::local> { "local" },
        };
    }
};

template <>
struct Description<::MayaFlux::Kakshya::MeshAssemblySource> {
    static constexpr std::string_view name = "MayaFlux::Kakshya::MeshAssemblySource";

    static constexpr auto members()
    {
        return std::tuple {
            Member<&::MayaFlux::Kakshya::MeshAssemblySource::geometry> { "geometry" },
            Member<&::MayaFlux::Kakshya::MeshAssemblySource::name> { "name" },
            Member<&::MayaFlux::Kakshya::MeshAssemblySource::origin> { "origin" },
            Member<&::MayaFlux::Kakshya::MeshAssemblySource::time> { "time" },
            Member<&::MayaFlux::Kakshya::MeshAssemblySource::variance> { "variance" },
            Member<&::MayaFlux::Kakshya::MeshAssemblySource::facets> { "facets" },
        };
    }
};

template <>
struct Description<::MayaFlux::Kakshya::MeshAssemblySurface> {
    static constexpr std::string_view name = "MayaFlux::Kakshya::MeshAssemblySurface";

    static constexpr auto members()
    {
        return std::tuple {
            Member<&::MayaFlux::Kakshya::MeshAssemblySurface::base_color> { "base_color" },
            Member<&::MayaFlux::Kakshya::MeshAssemblySurface::metallic> { "metallic" },
            Member<&::MayaFlux::Kakshya::MeshAssemblySurface::roughness> { "roughness" },
            Member<&::MayaFlux::Kakshya::MeshAssemblySurface::emissive> { "emissive" },
            Member<&::MayaFlux::Kakshya::MeshAssemblySurface::alpha_cutoff> { "alpha_cutoff" },
            Member<&::MayaFlux::Kakshya::MeshAssemblySurface::alpha> { "alpha" },
            Member<&::MayaFlux::Kakshya::MeshAssemblySurface::double_sided> { "double_sided" },
            Member<&::MayaFlux::Kakshya::MeshAssemblySurface::normal_scale> { "normal_scale" },
            Member<&::MayaFlux::Kakshya::MeshAssemblySurface::occlusion_strength> { "occlusion_strength" },
            Member<&::MayaFlux::Kakshya::MeshAssemblySurface::unlit> { "unlit" },
            Member<&::MayaFlux::Kakshya::MeshAssemblySurface::ior> { "ior" },
            Member<&::MayaFlux::Kakshya::MeshAssemblySurface::transmission> { "transmission" },
            Member<&::MayaFlux::Kakshya::MeshAssemblySurface::thickness> { "thickness" },
            Member<&::MayaFlux::Kakshya::MeshAssemblySurface::attenuation_distance> { "attenuation_distance" },
            Member<&::MayaFlux::Kakshya::MeshAssemblySurface::attenuation_color> { "attenuation_color" },
            Member<&::MayaFlux::Kakshya::MeshAssemblySurface::specular> { "specular" },
            Member<&::MayaFlux::Kakshya::MeshAssemblySurface::specular_color> { "specular_color" },
            Member<&::MayaFlux::Kakshya::MeshAssemblySurface::clearcoat> { "clearcoat" },
            Member<&::MayaFlux::Kakshya::MeshAssemblySurface::clearcoat_roughness> { "clearcoat_roughness" },
            Member<&::MayaFlux::Kakshya::MeshAssemblySurface::clearcoat_normal_scale> { "clearcoat_normal_scale" },
            Member<&::MayaFlux::Kakshya::MeshAssemblySurface::sheen_color> { "sheen_color" },
            Member<&::MayaFlux::Kakshya::MeshAssemblySurface::sheen_roughness> { "sheen_roughness" },
            Member<&::MayaFlux::Kakshya::MeshAssemblySurface::anisotropy> { "anisotropy" },
            Member<&::MayaFlux::Kakshya::MeshAssemblySurface::anisotropy_rotation> { "anisotropy_rotation" },
            Member<&::MayaFlux::Kakshya::MeshAssemblySurface::iridescence> { "iridescence" },
            Member<&::MayaFlux::Kakshya::MeshAssemblySurface::iridescence_ior> { "iridescence_ior" },
            Member<&::MayaFlux::Kakshya::MeshAssemblySurface::iridescence_thickness_min> { "iridescence_thickness_min" },
            Member<&::MayaFlux::Kakshya::MeshAssemblySurface::iridescence_thickness_max> { "iridescence_thickness_max" },
            Member<&::MayaFlux::Kakshya::MeshAssemblySurface::dispersion> { "dispersion" },
        };
    }
};

template <>
struct Description<::MayaFlux::Kakshya::MeshAssemblyTrack> {
    static constexpr std::string_view name = "MayaFlux::Kakshya::MeshAssemblyTrack";

    static constexpr auto members()
    {
        return std::tuple {
            Member<&::MayaFlux::Kakshya::MeshAssemblyTrack::value> { "value" },
            Member<&::MayaFlux::Kakshya::MeshAssemblyTrack::index> { "index" },
            Member<&::MayaFlux::Kakshya::MeshAssemblyTrack::map> { "map" },
            Member<&::MayaFlux::Kakshya::MeshAssemblyTrack::keys> { "keys" },
        };
    }
};

template <>
struct Description<::MayaFlux::Kakshya::MeshAssemblyWeights> {
    static constexpr std::string_view name = "MayaFlux::Kakshya::MeshAssemblyWeights";

    static constexpr auto members()
    {
        return std::tuple {
            Member<&::MayaFlux::Kakshya::MeshAssemblyWeights::row> { "row" },
            Member<&::MayaFlux::Kakshya::MeshAssemblyWeights::targets> { "targets" },
        };
    }
};

}

#endif
