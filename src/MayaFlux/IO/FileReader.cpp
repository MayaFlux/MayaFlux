#include "FileReader.hpp"

namespace MayaFlux::IO {

FileReaderRegistry& FileReaderRegistry::instance()
{
    static FileReaderRegistry registry;
    return registry;
}

} // namespace MayaFlux::IO
