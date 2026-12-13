#include "WriterRegistry.hpp"

#include "Image/ImageWriter.hpp"
#include "Model/ModelWriter.hpp"
#include "Volume/VolumeWriter.hpp"

namespace MayaFlux::IO {

template <typename Writer>
WriterRegistry<Writer>& WriterRegistry<Writer>::instance()
{
    static WriterRegistry registry;
    return registry;
}

template MAYAFLUX_API WriterRegistry<ImageWriter>& WriterRegistry<ImageWriter>::instance();
template MAYAFLUX_API WriterRegistry<ModelWriter>& WriterRegistry<ModelWriter>::instance();
template MAYAFLUX_API WriterRegistry<VolumeWriter>& WriterRegistry<VolumeWriter>::instance();

} // namespace MayaFlux::IO
