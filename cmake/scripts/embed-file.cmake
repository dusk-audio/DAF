# Dusk Audio Framework (DAF)
# Copyright (C) 2026 Dusk Audio
#
# SPDX-License-Identifier: ISC

# Writes a file as the source code of a constant, for daf_embed_files() in DAF-application.cmake:
#
#   cmake -DINPUT=logo.png -DOUTPUT=logo.cpp -DNAMESPACE=Assets -DSYMBOL=logo_png -DBIG_ENDIAN=0 -P embed-file.cmake
#
# It is an array of 64-bit numbers, which compiles many times faster than one of bytes.

get_filename_component(_name "${INPUT}" NAME)
if("${_name}" MATCHES "[^ -~]")
  # MSVC would take UTF-8 for text in the character set of the system.
  file(WRITE "${OUTPUT}" "${_name}")
  file(READ "${OUTPUT}" _name HEX)
  string(REGEX REPLACE "(..)" "\\\\x\\1" _name "${_name}")
else()
  string(REPLACE "\\" "\\\\" _name "${_name}")
  string(REPLACE "\"" "\\\"" _name "${_name}")
endif()

file(READ "${INPUT}" _digits HEX)
string(LENGTH "${_digits}" _length)
math(EXPR _size "${_length} / 2")
math(EXPR _rest "${_length} % 16")
if(_rest)
  math(EXPR _missing "16 - ${_rest}")
  string(SUBSTRING "0000000000000000" 0 ${_missing} _zeros)
  string(APPEND _digits "${_zeros}")
endif()

if(BIG_ENDIAN)
  string(REGEX REPLACE "(................)" "0x\\1,\n" _numbers "${_digits}")
else()
  string(REGEX REPLACE "(..)(..)(..)(..)(..)(..)(..)(..)" "0x\\8\\7\\6\\5\\4\\3\\2\\1,\n" _numbers "${_digits}")
endif()

file(WRITE "${OUTPUT}" "\
// Made by daf_embed_files(), do not edit

#include \"${NAMESPACE}.hpp\"

static const unsigned long long k_${SYMBOL}[] = {
${_numbers}0
};

const ${NAMESPACE}::File ${NAMESPACE}::${SYMBOL} = {
    \"${_name}\", reinterpret_cast<const unsigned char*>(k_${SYMBOL}), ${_size}
};
")
