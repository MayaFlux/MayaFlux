#include "VolumeData.hpp"

namespace MayaFlux::Kakshya {

const Facet<glm::mat4>& volume_placement()
{
    static const Facet<glm::mat4> key { glm::mat4(1.0F) };
    return key;
}

const Facet<glm::dvec3>& volume_background()
{
    static const Facet<glm::dvec3> key { glm::dvec3(0.0) };
    return key;
}

} // namespace MayaFlux::Kakshya
