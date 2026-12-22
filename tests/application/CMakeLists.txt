# An application made with daf_add_application() and daf_embed_files(), with everything that they offer. It checks
# itself, see tests/ApplicationBuild.cpp.
cmake_minimum_required(VERSION 3.15)
set(CMAKE_OSX_DEPLOYMENT_TARGET "11.0" CACHE STRING "The minimum system version of the bundle")
project(DafApplicationTests VERSION 1.20.3 LANGUAGES C CXX)
enable_testing()

get_filename_component(DAF_ROOT "../.." ABSOLUTE)
set(DAF_LIBRARIES OFF CACHE BOOL "" FORCE)
set(DAF_EXAMPLES OFF CACHE BOOL "" FORCE)
set(DAF_WIDGETS_GALLERY OFF CACHE BOOL "" FORCE)
add_subdirectory("${DAF_ROOT}" daf)

add_executable(application-helper "${DAF_ROOT}/tests/ApplicationHelper.cpp")

daf_add_application(application-test
  IDENTIFIER com.dusk-audio.application-test
  PRODUCT_NAME "Tést \"App\" & <Co>; \${1} a@b@c"
  COMPANY_NAME "Dusk \\new \"Audio\""
  COPYRIGHT "© 2026 Dusk Audio;\nall of it"
  ICON icon.png
  NO_SHARED_RESOURCES
  USE_FILE_BROWSER
  USE_WEB_VIEW
  DOCUMENT_TYPES "Test & Session=daftest,daftest2" "Sound=wav"
  PLIST_TEXTS "NSMicrophoneUsageDescription=Records you; <really> = yes"
  HARDENED_RUNTIME
  ENTITLEMENTS com.apple.security.device.audio-input com.apple.security.cs.disable-library-validation
  HELPERS application-helper)

# Every length from nothing to more than one number, a text and something large, all in one folder
set(_files_dir "${CMAKE_CURRENT_BINARY_DIR}/files")
set(_files icon.png)
configure_file(icon.png "${_files_dir}/icon.png" COPYONLY)
foreach(_length RANGE 1 9)
  string(SUBSTRING "\"\\;$\r\t%?'" 0 ${_length} _content)
  file(WRITE "${_files_dir}/${_length}-bytes.bin" "${_content}")
  list(APPEND _files "${_length}-bytes.bin")
endforeach()
file(WRITE "${_files_dir}/empty" "")
configure_file("${DAF_ROOT}/README.md" "${_files_dir}/a file +.txt" COPYONLY)
string(REPEAT "0123456789abcdef" 65536 _content)
file(WRITE "${_files_dir}/large" "${_content}")
configure_file("${DAF_ROOT}/LICENSE" "${_files_dir}/LICENSE" COPYONLY)
file(WRITE "${_files_dir}/größe" "an umlaut")
list(APPEND _files empty "a file +.txt" large LICENSE "größe")
list(TRANSFORM _files PREPEND "${_files_dir}/")
daf_embed_files(application-test NAMESPACE Files FILES ${_files})

target_sources(application-test PRIVATE "${DAF_ROOT}/tests/ApplicationBuild.cpp")
target_include_directories(application-test PRIVATE "${DAF_ROOT}")
target_compile_definitions(application-test PRIVATE
  DONT_SET_USING_DGL_NAMESPACE
  "TEST_FILES_DIR=\"${_files_dir}\""
  "TEST_MINIMUM_SYSTEM=\"${CMAKE_OSX_DEPLOYMENT_TARGET}\"")
if(APPLE)
  target_link_libraries(application-test PRIVATE
    "-framework CoreFoundation" "-framework CoreGraphics" "-framework ImageIO" "-framework Security")
elseif(WIN32)
  target_link_libraries(application-test PRIVATE version)
endif()
add_test(NAME application-test COMMAND application-test)
set_tests_properties(application-test PROPERTIES TIMEOUT 60)

if(WIN32)
  daf_add_application(application-console
    IDENTIFIER com.dusk-audio.application-console
    CONSOLE
    NO_SHARED_RESOURCES)
  target_sources(application-console PRIVATE "${DAF_ROOT}/tests/ApplicationHelper.cpp")
endif()
