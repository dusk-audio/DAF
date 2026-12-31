cmake_minimum_required(VERSION 3.15)
project(DafPluginEditorHost LANGUAGES C CXX)
enable_testing()

get_filename_component(DAF_ROOT "../.." ABSOLUTE BASE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")
set(DAF_LIBRARIES OFF CACHE BOOL "" FORCE)
set(DAF_EXAMPLES OFF CACHE BOOL "" FORCE)
set(DAF_WIDGETS_GALLERY OFF CACHE BOOL "" FORCE)
add_subdirectory("${DAF_ROOT}" daf)
daf__add_dgl_external(FALSE FALSE)

add_executable(plugin-embed-host "${DAF_ROOT}/tests/plugin-embed-host.cpp")
target_compile_features(plugin-embed-host PRIVATE cxx_std_11)
target_include_directories(plugin-embed-host PRIVATE "${DAF_ROOT}" "${DAF_ROOT}/daf/src")
target_link_libraries(plugin-embed-host PRIVATE dgl-external dgl-external-definitions
                                              dgl-system-libs-definitions ${CMAKE_DL_LIBS})
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
  target_compile_options(plugin-embed-host PRIVATE -Wall -Wextra -Werror)
endif()
if(APPLE)
  find_library(CORE_FOUNDATION_FRAMEWORK CoreFoundation)
  target_link_libraries(plugin-embed-host PRIVATE "${CORE_FOUNDATION_FRAMEWORK}")
endif()

# an editor that is closed with edits open (see tests/edit-at-close)
daf_add_plugin(edit-at-close
  TARGETS vst3
  UI_TYPE external
  FILES_DSP "${DAF_ROOT}/tests/edit-at-close/EditAtClosePlugin.cpp"
  FILES_UI "${DAF_ROOT}/tests/edit-at-close/EditAtCloseUI.cpp")
target_include_directories(edit-at-close PUBLIC "${DAF_ROOT}/tests/edit-at-close")
add_dependencies(plugin-embed-host edit-at-close-vst3)
if(APPLE)
  set(edit_at_close "${PROJECT_BINARY_DIR}/bin/edit-at-close.vst3")
else()
  set(edit_at_close "$<TARGET_FILE:edit-at-close-vst3>")
endif()
add_test(NAME plugin-edits-at-close COMMAND plugin-embed-host edits "vst3=${edit_at_close}")
# the UI ends some of its edits after the view has: DAF must take that without an assertion
set_tests_properties(plugin-edits-at-close PROPERTIES TIMEOUT 45 FAIL_REGULAR_EXPRESSION "assertion failure")

# an editor in a host that sizes its frame before it attaches the view, on a desktop with a scale factor
if(NOT APPLE)
  daf_add_plugin(sized-editor
    TARGETS vst3
    FILES_DSP "${DAF_ROOT}/examples/Parameters/ExamplePluginParameters.cpp"
    FILES_UI "${DAF_ROOT}/examples/Parameters/ExampleUIParameters.cpp")
  target_include_directories(sized-editor PUBLIC "${DAF_ROOT}/examples/Parameters")
  add_dependencies(plugin-embed-host sized-editor-vst3)
  add_test(NAME plugin-editor-sizes COMMAND plugin-embed-host sizes "vst3=$<TARGET_FILE:sized-editor-vst3>")
  set_tests_properties(plugin-editor-sizes PROPERTIES TIMEOUT 45 FAIL_REGULAR_EXPRESSION "assertion failure")
endif()

set(DAF_EDITOR_TEST_PLUGIN_DIR "" CACHE PATH "Directory containing the built d_meters plug-ins")
if(DAF_EDITOR_TEST_PLUGIN_DIR)
  set(vst3 "${DAF_EDITOR_TEST_PLUGIN_DIR}/d_meters.vst3")
  if(NOT APPLE)
    daf__determine_vst3_package_architecture(vst3_arch)
    if(WIN32)
      set(vst3 "${vst3}/Contents/${vst3_arch}-win/d_meters.vst3")
    else()
      set(vst3 "${vst3}/Contents/${vst3_arch}-linux/d_meters.so")
    endif()
  endif()

  add_test(NAME plugin-editor-host COMMAND plugin-embed-host embedded
           "vst3=${vst3}" "clap=${DAF_EDITOR_TEST_PLUGIN_DIR}/d_meters.clap")
  set_tests_properties(plugin-editor-host PROPERTIES TIMEOUT 45)
  if(APPLE)
    # A successful embed can still leave class lookup dependent on load order.
    set(duplicate_class "Class (DGL_|WebViewDelegate_)[^ ]+ is implemented in both")
    set_tests_properties(plugin-editor-host PROPERTIES FAIL_REGULAR_EXPRESSION "${duplicate_class}")
    # WebMeters also builds the DAF WebKit delegate in DafUI_macOS.mm.
    if(EXISTS "${DAF_EDITOR_TEST_PLUGIN_DIR}/d_webmeters.vst3"
       AND EXISTS "${DAF_EDITOR_TEST_PLUGIN_DIR}/d_webmeters.clap")
      add_test(NAME web-editor-host COMMAND plugin-embed-host embedded
               "vst3=${DAF_EDITOR_TEST_PLUGIN_DIR}/d_webmeters.vst3"
               "clap=${DAF_EDITOR_TEST_PLUGIN_DIR}/d_webmeters.clap")
      set_tests_properties(web-editor-host PROPERTIES TIMEOUT 45 FAIL_REGULAR_EXPRESSION "${duplicate_class}")
    endif()
  endif()
endif()
