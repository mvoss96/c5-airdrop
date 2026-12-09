// Version of the PC program, taken from pc/VERSION at build time.
#pragma once

namespace c5::pc {

// Program version as "major.minor.patch", with "-dev.N" for a dev build.
const char *program_version();

// True for a dev build (pc/VERSION like "0.9.0-dev.1"): it takes dev releases and dev
// firmware, and its windows and status icon say so.
bool dev_build();

}  // namespace c5::pc
