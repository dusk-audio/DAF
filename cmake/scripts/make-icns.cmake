# Dusk Audio Framework (DAF)
# Copyright (C) 2026 Dusk Audio
#
# SPDX-License-Identifier: ISC

# Makes the icon of a macOS bundle from a PNG, for daf_add_application() in DAF-application.cmake:
#
#   cmake -DINPUT=icon.png -DSIZE=1024 -DOUTPUT=icon.icns -P make-icns.cmake
#
# SIZE is that of the PNG. Sizes that are larger are left out.

function(run)
  execute_process(COMMAND ${ARGN} RESULT_VARIABLE _result OUTPUT_VARIABLE _output ERROR_VARIABLE _output)
  if(NOT "${_result}" STREQUAL "0")
    message(FATAL_ERROR "${INPUT} could not be made an icon (${_result}): ${_output}")
  endif()
endfunction()

set(_set "${OUTPUT}.iconset")
file(REMOVE_RECURSE "${_set}")
file(MAKE_DIRECTORY "${_set}")
foreach(_points 16 32 128 256 512)
  foreach(_scale 1 2)
    math(EXPR _pixels "${_points} * ${_scale}")
    if(NOT _pixels GREATER SIZE)
      set(_name "icon_${_points}x${_points}")
      if(_scale EQUAL 2)
        string(APPEND _name "@2x")
      endif()
      run(sips -s format png -z ${_pixels} ${_pixels} "${INPUT}" --out "${_set}/${_name}.png")
    endif()
  endforeach()
endforeach()
run(iconutil --convert icns --output "${OUTPUT}" "${_set}")
file(REMOVE_RECURSE "${_set}")
