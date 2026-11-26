# Turn the translation files lang/<code>.json into C++ tables (windows/lang_tables.hpp).
# Each file is one JSON object: English text -> translation. A translation must keep every
# {0}, {1}, ... of its English text.
# Usage: cmake -DOUT=<file.cpp> -P embed.cmake <code>.json ...
cmake_minimum_required(VERSION 3.22)

# A text as a C++ wide string literal.
function(c_literal text out)
    string(REPLACE "\\" "\\\\" text "${text}")
    string(REPLACE "\"" "\\\"" text "${text}")
    string(REPLACE "\n" "\\n" text "${text}")
    set(${out} "L\"${text}\"" PARENT_SCOPE)
endfunction()

set(tables "")
set(list "")
set(count 0)
math(EXPR last "${CMAKE_ARGC} - 1")
foreach(i RANGE 0 ${last})
    set(file "${CMAKE_ARGV${i}}")
    if(NOT file MATCHES "\\.json$")
        continue()
    endif()
    get_filename_component(code "${file}" NAME_WE)
    file(READ "${file}" json)
    string(JSON n LENGTH "${json}")
    set(table "const Translation k_${code}[] = {\n")
    math(EXPR n_last "${n} - 1")
    foreach(j RANGE 0 ${n_last})
        string(JSON en MEMBER "${json}" ${j})
        string(JSON text GET "${json}" "${en}")
        string(REGEX MATCHALL "{[0-9]}" holes "${en}")
        foreach(hole IN LISTS holes)
            string(FIND "${text}" "${hole}" at)
            if(at EQUAL -1)
                message(FATAL_ERROR "${file}: \"${text}\" lacks ${hole} of \"${en}\"")
            endif()
        endforeach()
        c_literal("${en}" en_lit)
        c_literal("${text}" text_lit)
        string(APPEND table "    {${en_lit}, ${text_lit}},\n")
    endforeach()
    string(APPEND table "};\n")
    string(APPEND tables "${table}")
    string(APPEND list "    {L\"${code}\", k_${code}, std::size(k_${code})},\n")
    math(EXPR count "${count} + 1")
endforeach()

file(WRITE "${OUT}.tmp" "// Generated from pc/lang/*.json by pc/lang/embed.cmake.
#include <iterator>

#include \"lang_tables.hpp\"

namespace c5::pc::win {

namespace {
${tables}}  // namespace

const Language kLanguages[] = {
${list}};
const size_t kLanguageCount = ${count};

}  // namespace c5::pc::win
")
file(COPY_FILE "${OUT}.tmp" "${OUT}" ONLY_IF_DIFFERENT)
file(REMOVE "${OUT}.tmp")
