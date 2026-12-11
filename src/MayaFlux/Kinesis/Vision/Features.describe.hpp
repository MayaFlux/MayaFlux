#pragma once

#include "MayaFlux/Transitive/Reflect/Describe.hpp"

#ifndef MAYAFLUX_REFLECT_SCAN

namespace MayaFlux::Reflect::Generated {

template <>
struct Description<::MayaFlux::Kinesis::Vision::BoundingBox> {
    static constexpr std::string_view name = "MayaFlux::Kinesis::Vision::BoundingBox";

    static constexpr auto members()
    {
        return std::tuple {
            Member<&::MayaFlux::Kinesis::Vision::BoundingBox::x> { "x" },
            Member<&::MayaFlux::Kinesis::Vision::BoundingBox::y> { "y" },
            Member<&::MayaFlux::Kinesis::Vision::BoundingBox::w> { "w" },
            Member<&::MayaFlux::Kinesis::Vision::BoundingBox::h> { "h" },
            Member<&::MayaFlux::Kinesis::Vision::BoundingBox::confidence> { "confidence" },
            Member<&::MayaFlux::Kinesis::Vision::BoundingBox::label_id> { "label_id" },
        };
    }
};

}

#endif
