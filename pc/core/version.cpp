#include "version.hpp"

#include <cstring>

namespace c5::pc {

const char *program_version()
{
    return C5PC_VERSION;                        // set by CMake from pc/VERSION
}

bool dev_build()
{
    return std::strstr(C5PC_VERSION, "-dev") != nullptr;
}

}  // namespace c5::pc
