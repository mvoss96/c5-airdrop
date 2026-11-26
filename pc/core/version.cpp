#include "version.hpp"

namespace c5::pc {

const char *program_version()
{
    return C5PC_VERSION;                        // set by CMake from pc/VERSION
}

}  // namespace c5::pc
