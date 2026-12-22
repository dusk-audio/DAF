# Dusk Audio Framework (DAF)
# Copyright (C) 2026 Dusk Audio
#
# SPDX-License-Identifier: ISC

# Applications as their system expects them, and files that are built into a program. This needs CMake 3.15.
#
# Example:
#
# project(Editor VERSION 1.2.0)
#
# daf_add_application(Editor
#   IDENTIFIER com.example.editor
#   PRODUCT_NAME "Example Editor"
#   COMPANY_NAME "Example Ltd"
#   ICON images/icon.png)
#
# target_sources(Editor PRIVATE src/Main.cpp)
#
# daf_embed_files(Editor
#   NAMESPACE Assets
#   FILES images/logo.png texts/license.txt)

if(APPLE)
  set(DAF_CODESIGN_IDENTITY "-" CACHE STRING
    "What daf_add_application() signs with, such as \"Developer ID Application: Name (TEAM)\", or - for no identity")
endif()

# daf_add_application(target <args...>)
# ------------------------------------------------------------------------------
#
# Add a desktop application built using the Dusk Audio Framework.
#
# This is daf_add_executable() with what an application has besides its code: on
# macOS a signed bundle, on Windows a version resource, a manifest for sharp
# windows on every monitor and no console, and an icon everywhere. The file
# carries the name of the target, which the property OUTPUT_NAME changes.
#
# ------------------------------------------------------------------------------
# Arguments:
#
#   `IDENTIFIER` <id>
#       a reversed domain name that no other application has, for example
#       com.example.editor. Required.
#
#   `PRODUCT_NAME` <name>
#       the name that the user sees, by default that of the target
#
#   `COMPANY_NAME` <name>
#       who makes the application, for Windows
#
#   `COPYRIGHT` <text>
#       for the properties of the program and its about panel
#
#   `VERSION` <version>
#       up to four numbers with dots between them, by default the version of the
#       project
#
#   `ICON` <file>
#       a square PNG, best with 1024 pixels. It becomes the icon of the bundle or
#       of the .exe file, and that of the windows on Windows and Linux. To make
#       it, a small program runs during the build, on Windows and Linux.
#
#   `CONSOLE`
#       on Windows, the program belongs to a console and opens one if it has none
#
#   `UI_TYPE`, `NO_SHARED_RESOURCES`, `USE_FILE_BROWSER`, `USE_WEB_VIEW`
#       see daf_add_executable()
#
#   `HELPERS` <target1>...<targetN>
#       other programs that the application starts, without a window for example.
#       They are copied next to the program, which on macOS is inside the bundle.
#
# Arguments for macOS, which other systems ignore:
#
#   `DOCUMENT_TYPES` <type1>...<typeN>
#       what the application opens, each as "Name=extension,extension"
#
#   `PLIST_TEXTS` <text1>...<textN>
#       more entries for the property list of the bundle, each as "Key=text". A
#       program that records needs "NSMicrophoneUsageDescription=The reason".
#
#   `HARDENED_RUNTIME`
#       sign with the hardened runtime, which Apple asks for to notarize a program
#
#   `ENTITLEMENTS` <key1>...<keyN>
#       what the signature allows the application and its helpers, for example
#       com.apple.security.device.audio-input to record with the hardened runtime,
#       or com.apple.security.cs.disable-library-validation to load the plug-ins
#       of other companies
#
# The bundle is signed with DAF_CODESIGN_IDENTITY, by default without an
# identity. Something that is added to the bundle later breaks the signature.
# Its minimum system version is that in CMAKE_OSX_DEPLOYMENT_TARGET, a cache
# variable to set before project().
#
function(daf_add_application NAME)
  daf__check_version_for_applications()
  set(_options CONSOLE HARDENED_RUNTIME NO_SHARED_RESOURCES USE_FILE_BROWSER USE_WEB_VIEW)
  set(_single COMPANY_NAME COPYRIGHT ICON IDENTIFIER PRODUCT_NAME UI_TYPE VERSION)
  set(_multiple DOCUMENT_TYPES ENTITLEMENTS HELPERS PLIST_TEXTS)
  cmake_parse_arguments(PARSE_ARGV 1 _daf_app "${_options}" "${_single}" "${_multiple}")
  if(_daf_app_UNPARSED_ARGUMENTS)
    message(FATAL_ERROR "Unknown arguments for application ${NAME}: ${_daf_app_UNPARSED_ARGUMENTS}")
  endif()

  if(NOT "${_daf_app_IDENTIFIER}" MATCHES "^[A-Za-z0-9-]+(\\.[A-Za-z0-9-]+)+$")
    message(FATAL_ERROR "Application ${NAME} needs an IDENTIFIER such as com.example.editor")
  endif()
  if("${_daf_app_PRODUCT_NAME}" STREQUAL "")
    set(_daf_app_PRODUCT_NAME "${NAME}")
  endif()
  if("${_daf_app_VERSION}" STREQUAL "")
    set(_daf_app_VERSION "${PROJECT_VERSION}")
  endif()
  if(NOT "${_daf_app_VERSION}" MATCHES "^[0-9]+(\\.[0-9]+)?(\\.[0-9]+)?(\\.[0-9]+)?$")
    message(FATAL_ERROR "Application ${NAME} needs a VERSION such as 1.2.3, or a project() with one")
  endif()
  if(NOT "${_daf_app_ICON}" STREQUAL "")
    get_filename_component(_daf_app_ICON "${_daf_app_ICON}" ABSOLUTE)
    daf__get_icon_size(_icon_size "${_daf_app_ICON}")
  endif()

  set(_arguments)
  foreach(_option NO_SHARED_RESOURCES USE_FILE_BROWSER USE_WEB_VIEW)
    if(_daf_app_${_option})
      list(APPEND _arguments "${_option}")
    endif()
  endforeach()
  if(_daf_app_UI_TYPE)
    list(APPEND _arguments UI_TYPE "${_daf_app_UI_TYPE}")
  endif()
  daf_add_executable("${NAME}" ${_arguments})

  # All that belongs to the application is made here first.
  set(_dir "${CMAKE_CURRENT_BINARY_DIR}/${NAME}-application")
  file(MAKE_DIRECTORY "${_dir}")

  if(APPLE)
    daf__make_bundle("${NAME}" "${_dir}")
  elseif(WIN32)
    daf__add_windows_resources("${NAME}" "${_dir}")
  elseif(CMAKE_SYSTEM_NAME MATCHES "Emscripten|Haiku" OR "${_daf_app_UI_TYPE}" MATCHES "^(external|webview)$")
    # the windows have no icon, or are not those of DGL
  elseif(NOT "${_daf_app_ICON}" STREQUAL "")
    daf__convert_icon(cpp "${_daf_app_ICON}" "${_dir}/icon.cpp" "${DAF_ROOT_DIR}/dgl/Window.hpp")
    target_sources("${NAME}" PRIVATE "${_dir}/icon.cpp")
  endif()

  if(NOT APPLE)
    foreach(_helper ${_daf_app_HELPERS})
      daf__depend_on_helper("${NAME}" "${_helper}")
      add_custom_command(TARGET "${NAME}" POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:${_helper}>" "$<TARGET_FILE_DIR:${NAME}>"
        VERBATIM)
    endforeach()
  endif()
endfunction()

# daf_embed_files(target <args...>)
# ------------------------------------------------------------------------------
#
# Build files into a program or a library, whose code then has them in memory.
# For the UI of a plugin, the target is <plugin>-ui. Files of many megabytes
# take their time, about ten seconds for 10 MB.
#
# The target can include <namespace>.hpp, which has a constant for each file. It
# is named after the file, with an underscore for every character that a name in
# C++ cannot have, so that logo.png is found as Assets::logo_png:
#
#   #include "Assets.hpp"
#
#   image.loadFromMemory(Assets::logo_png.data, Assets::logo_png.size);
#
# Assets::find("logo.png") returns the same file, or null if there is none with
# that name, and Assets::files is the list of all of them.
#
# ------------------------------------------------------------------------------
# Arguments:
#
#   `NAMESPACE` <namespace>
#       the namespace of the constants and the name of the header
#
#   `FILES` <file1>...<fileN>
#       the files, whose names must differ even without their folders
#
function(daf_embed_files NAME)
  daf__check_version_for_applications()
  cmake_parse_arguments(PARSE_ARGV 1 _daf_embed "" "NAMESPACE" "FILES")
  if(_daf_embed_UNPARSED_ARGUMENTS)
    message(FATAL_ERROR "Unknown arguments for the embedded files of ${NAME}: ${_daf_embed_UNPARSED_ARGUMENTS}")
  endif()
  if(NOT "${_daf_embed_NAMESPACE}" MATCHES "^[A-Za-z_][A-Za-z0-9_]*$" OR NOT _daf_embed_FILES)
    message(FATAL_ERROR "The embedded files of ${NAME} need a NAMESPACE that is a name in C++, and FILES")
  endif()
  get_target_property(_namespaces "${NAME}" DAF_EMBEDDED_NAMESPACES)
  if("${_daf_embed_NAMESPACE}" IN_LIST _namespaces)
    message(FATAL_ERROR "${NAME} has embedded files in the namespace ${_daf_embed_NAMESPACE} already")
  endif()
  set_property(TARGET "${NAME}" APPEND PROPERTY DAF_EMBEDDED_NAMESPACES "${_daf_embed_NAMESPACE}")

  include(TestBigEndian)
  test_big_endian(DAF_TARGET_IS_BIG_ENDIAN)

  set(_script "${DAF_ROOT_DIR}/cmake/scripts/embed-file.cmake")
  set(_dir "${CMAKE_CURRENT_BINARY_DIR}/${NAME}-files")
  set(_symbols)
  foreach(_file IN LISTS _daf_embed_FILES)
    get_filename_component(_path "${_file}" ABSOLUTE)
    get_filename_component(_file_name "${_file}" NAME)
    string(MAKE_C_IDENTIFIER "${_file_name}" _symbol)
    if("${_symbol}" IN_LIST _symbols)
      message(FATAL_ERROR "The embedded files of ${NAME} have two for the name ${_daf_embed_NAMESPACE}::${_symbol}")
    endif()
    list(APPEND _symbols "${_symbol}")

    set(_source "${_dir}/${_daf_embed_NAMESPACE}-${_symbol}.cpp")
    add_custom_command(OUTPUT "${_source}"
      COMMAND "${CMAKE_COMMAND}" "-DINPUT=${_path}" "-DOUTPUT=${_source}" "-DNAMESPACE=${_daf_embed_NAMESPACE}"
              "-DSYMBOL=${_symbol}" "-DBIG_ENDIAN=${DAF_TARGET_IS_BIG_ENDIAN}" -P "${_script}"
      DEPENDS "${_path}" "${_script}"
      COMMENT "Embedding ${_file_name}"
      VERBATIM)
    target_sources("${NAME}" PRIVATE "${_source}")
  endforeach()

  list(LENGTH _symbols _count)
  list(JOIN _symbols ";\nextern const File " _constants)
  list(JOIN _symbols ", &" _addresses)
  daf__write_if_different("${_dir}/${_daf_embed_NAMESPACE}.hpp" "\
// Made by daf_embed_files(), do not edit

#pragma once

#include <cstddef>

namespace ${_daf_embed_NAMESPACE} {

struct File {
    const char* name;          // without the folder
    const unsigned char* data; // aligned to 8 bytes, with a zero after the last one
    std::size_t size;
};

extern const File ${_constants};

extern const File* const files[${_count}];

// The file with a name, or null
const File* find(const char* name);

}
")
  daf__write_if_different("${_dir}/${_daf_embed_NAMESPACE}.cpp" "\
// Made by daf_embed_files(), do not edit

#include \"${_daf_embed_NAMESPACE}.hpp\"

#include <cstring>

namespace ${_daf_embed_NAMESPACE} {

const File* const files[${_count}] = { &${_addresses} };

const File* find(const char* const name)
{
    for (const File* const file : files)
        if (std::strcmp(file->name, name) == 0)
            return file;
    return nullptr;
}

}
")
  target_sources("${NAME}" PRIVATE "${_dir}/${_daf_embed_NAMESPACE}.cpp")
  target_include_directories("${NAME}" PUBLIC "$<BUILD_INTERFACE:${_dir}>")
endfunction()

# ------------------------------------------------------------------------------
# DAF private functions (prefixed with `daf__`)
# ------------------------------------------------------------------------------

function(daf__check_version_for_applications)
  if(CMAKE_VERSION VERSION_LESS "3.15")
    message(FATAL_ERROR "daf_add_application() and daf_embed_files() need CMake 3.15 or later")
  endif()
endfunction()

# daf__write_if_different
# ------------------------------------------------------------------------------
#
# Write a file, unless it has that content already and nothing has to be built
# again because of it.
#
function(daf__write_if_different FILE CONTENT)
  file(WRITE "${FILE}.new" "${CONTENT}")
  configure_file("${FILE}.new" "${FILE}" COPYONLY)
  file(REMOVE "${FILE}.new")
endfunction()

# daf__get_icon_size
# ------------------------------------------------------------------------------
#
# Read the size of a PNG, which has to be square.
#
function(daf__get_icon_size VAR FILE)
  if(NOT EXISTS "${FILE}")
    message(FATAL_ERROR "There is no icon ${FILE}")
  endif()
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${FILE}")

  # the signature, the length and name of the first chunk, then the width and height
  file(READ "${FILE}" _header LIMIT 24 HEX)
  if(NOT "${_header}" MATCHES "^89504e470d0a1a0a........49484452(........)(........)$")
    message(FATAL_ERROR "The icon ${FILE} is not a PNG")
  endif()
  math(EXPR _width "0x${CMAKE_MATCH_1}")
  math(EXPR _height "0x${CMAKE_MATCH_2}")
  if(NOT _width EQUAL _height OR _width LESS 16)
    message(FATAL_ERROR "The icon ${FILE} has ${_width}x${_height} pixels, but has to be square with 16 or more")
  elseif(_width LESS 256)
    message(WARNING "The icon ${FILE} has only ${_width} pixels, and will not look good in large sizes")
  endif()
  set("${VAR}" "${_width}" PARENT_SCOPE)
endfunction()

# daf__convert_icon
# ------------------------------------------------------------------------------
#
# Make an icon out of a PNG with the program in utils/icon-converter.
#
function(daf__convert_icon KIND INPUT OUTPUT)
  if(NOT TARGET daf_icon_converter)
    add_executable(daf_icon_converter "${DAF_ROOT_DIR}/utils/icon-converter/icon_converter.cpp")
    set_target_properties(daf_icon_converter PROPERTIES CXX_STANDARD 11 CXX_STANDARD_REQUIRED TRUE)
    if(MSVC)
      target_compile_definitions(daf_icon_converter PRIVATE _CRT_SECURE_NO_WARNINGS NOMINMAX)
    elseif(MINGW)
      target_link_libraries(daf_icon_converter PRIVATE -static)
    endif()
  endif()

  if(CMAKE_CROSSCOMPILING AND "${CMAKE_CROSSCOMPILING_EMULATOR}" STREQUAL "")
    message(FATAL_ERROR "To make an icon, a program of the build has to run: set CMAKE_CROSSCOMPILING_EMULATOR")
  endif()
  separate_arguments(CMAKE_CROSSCOMPILING_EMULATOR)
  get_filename_component(_input_name "${INPUT}" NAME)
  add_custom_command(OUTPUT "${OUTPUT}"
    COMMAND ${CMAKE_CROSSCOMPILING_EMULATOR} "$<TARGET_FILE:daf_icon_converter>" "${KIND}" "${INPUT}" "${OUTPUT}" ${ARGN}
    DEPENDS daf_icon_converter "${INPUT}"
    COMMENT "Making an icon of ${_input_name}"
    VERBATIM)
endfunction()

# daf__depend_on_helper
# ------------------------------------------------------------------------------
#
# Build a helper before the application, and copy it again whenever it changes.
#
function(daf__depend_on_helper NAME HELPER)
  add_dependencies("${NAME}" "${HELPER}")
  set_property(TARGET "${NAME}" APPEND PROPERTY LINK_DEPENDS "$<TARGET_FILE:${HELPER}>")
endfunction()

# daf__escape_xml
# ------------------------------------------------------------------------------
#
# Make a text part of an XML file that CMake configures once more.
#
function(daf__escape_xml VAR TEXT)
  string(REPLACE "&" "&amp;" TEXT "${TEXT}")
  string(REPLACE "<" "&lt;" TEXT "${TEXT}")
  string(REPLACE ">" "&gt;" TEXT "${TEXT}")
  string(REPLACE "$" "&#36;" TEXT "${TEXT}")
  string(REPLACE "@" "&#64;" TEXT "${TEXT}")
  set("${VAR}" "${TEXT}" PARENT_SCOPE)
endfunction()

# daf__append_plist_text
# ------------------------------------------------------------------------------
#
# Append an entry to the source of a property list.
#
function(daf__append_plist_text VAR KEY TEXT)
  daf__escape_xml(_text "${TEXT}")
  set("${VAR}" "${${VAR}}  <key>${KEY}</key>\n  <string>${_text}</string>\n" PARENT_SCOPE)
endfunction()

# daf__make_bundle
# ------------------------------------------------------------------------------
#
# Make an application a macOS bundle, with the arguments of daf_add_application().
#
function(daf__make_bundle NAME DIR)
  set(_header "<?xml version=\"1.0\" encoding=\"UTF-8\"?>
<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">
<plist version=\"1.0\">
<dict>
")
  set(_footer "</dict>
</plist>
")

  # CMake puts in the name of the program when it copies the list into the bundle.
  set(_plist "  <key>CFBundleExecutable</key>\n  <string>\${MACOSX_BUNDLE_EXECUTABLE_NAME}</string>\n")
  daf__append_plist_text(_plist CFBundleDevelopmentRegion "en")
  daf__append_plist_text(_plist CFBundleIdentifier "${_daf_app_IDENTIFIER}")
  daf__append_plist_text(_plist CFBundleInfoDictionaryVersion "6.0")
  daf__append_plist_text(_plist CFBundleName "${_daf_app_PRODUCT_NAME}")
  daf__append_plist_text(_plist CFBundleDisplayName "${_daf_app_PRODUCT_NAME}")
  daf__append_plist_text(_plist CFBundlePackageType "APPL")
  daf__append_plist_text(_plist CFBundleShortVersionString "${_daf_app_VERSION}")
  daf__append_plist_text(_plist CFBundleVersion "${_daf_app_VERSION}")
  daf__append_plist_text(_plist NSPrincipalClass "NSApplication")
  if(NOT "${_daf_app_COPYRIGHT}" STREQUAL "")
    daf__append_plist_text(_plist NSHumanReadableCopyright "${_daf_app_COPYRIGHT}")
  endif()
  if(CMAKE_OSX_DEPLOYMENT_TARGET)
    daf__append_plist_text(_plist LSMinimumSystemVersion "${CMAKE_OSX_DEPLOYMENT_TARGET}")
  endif()
  if(NOT "${_daf_app_ICON}" STREQUAL "")
    daf__append_plist_text(_plist CFBundleIconFile "${NAME}.icns")
  endif()
  foreach(_entry IN LISTS _daf_app_PLIST_TEXTS)
    if(NOT "${_entry}" MATCHES "^([A-Za-z0-9]+)=(.+)$")
      message(FATAL_ERROR "The PLIST_TEXTS of ${NAME} need the form \"Key=text\", unlike \"${_entry}\"")
    endif()
    daf__append_plist_text(_plist "${CMAKE_MATCH_1}" "${CMAKE_MATCH_2}")
  endforeach()
  string(APPEND _plist "  <key>NSHighResolutionCapable</key>\n  <true/>\n")

  if(_daf_app_DOCUMENT_TYPES)
    string(APPEND _plist "  <key>CFBundleDocumentTypes</key>\n  <array>\n")
    foreach(_type IN LISTS _daf_app_DOCUMENT_TYPES)
      if(NOT "${_type}" MATCHES "^([^=]+)=([A-Za-z0-9_-]+(,[A-Za-z0-9_-]+)*)$")
        message(FATAL_ERROR
          "The DOCUMENT_TYPES of ${NAME} need the form \"Name=extension,extension\", unlike \"${_type}\"")
      endif()
      string(REPLACE "," "</string>\n        <string>" _extensions "${CMAKE_MATCH_2}")
      daf__escape_xml(_type_name "${CMAKE_MATCH_1}")
      string(APPEND _plist "    <dict>
      <key>CFBundleTypeName</key>
      <string>${_type_name}</string>
      <key>CFBundleTypeRole</key>
      <string>Editor</string>
      <key>CFBundleTypeExtensions</key>
      <array>
        <string>${_extensions}</string>
      </array>
    </dict>
")
    endforeach()
    string(APPEND _plist "  </array>\n")
  endif()

  daf__write_if_different("${DIR}/Info.plist" "${_header}${_plist}${_footer}")
  set_target_properties("${NAME}" PROPERTIES
    MACOSX_BUNDLE TRUE
    MACOSX_BUNDLE_INFO_PLIST "${DIR}/Info.plist")
  # The signature covers all of the bundle, so it is made again after any change.
  set_property(TARGET "${NAME}" APPEND PROPERTY LINK_DEPENDS "${DIR}/Info.plist")

  if(NOT "${_daf_app_ICON}" STREQUAL "")
    set(_script "${DAF_ROOT_DIR}/cmake/scripts/make-icns.cmake")
    add_custom_command(OUTPUT "${DIR}/${NAME}.icns"
      COMMAND "${CMAKE_COMMAND}" "-DINPUT=${_daf_app_ICON}" "-DSIZE=${_icon_size}" "-DOUTPUT=${DIR}/${NAME}.icns"
              -P "${_script}"
      DEPENDS "${_daf_app_ICON}" "${_script}"
      COMMENT "Making the icon of ${NAME}"
      VERBATIM)
    target_sources("${NAME}" PRIVATE "${DIR}/${NAME}.icns")
    set_property(TARGET "${NAME}" APPEND PROPERTY LINK_DEPENDS "${DIR}/${NAME}.icns")
    add_custom_command(TARGET "${NAME}" POST_BUILD
      COMMAND "${CMAKE_COMMAND}" -E make_directory "$<TARGET_BUNDLE_CONTENT_DIR:${NAME}>/Resources"
      COMMAND "${CMAKE_COMMAND}" -E copy "${DIR}/${NAME}.icns" "$<TARGET_BUNDLE_CONTENT_DIR:${NAME}>/Resources"
      VERBATIM)
  endif()

  set(_sign codesign --force --sign "${DAF_CODESIGN_IDENTITY}")
  if(NOT "${DAF_CODESIGN_IDENTITY}" STREQUAL "-")
    list(APPEND _sign --timestamp)
  endif()
  if(_daf_app_HARDENED_RUNTIME)
    list(APPEND _sign --options runtime)
  endif()
  if(_daf_app_ENTITLEMENTS)
    set(_entitlements)
    foreach(_key ${_daf_app_ENTITLEMENTS})
      if(NOT "${_key}" MATCHES "^[A-Za-z0-9.-]+$")
        message(FATAL_ERROR "\"${_key}\" is not an entitlement for ${NAME}")
      endif()
      string(APPEND _entitlements "  <key>${_key}</key>\n  <true/>\n")
    endforeach()
    daf__write_if_different("${DIR}/entitlements.plist" "${_header}${_entitlements}${_footer}")
    set_property(TARGET "${NAME}" APPEND PROPERTY LINK_DEPENDS "${DIR}/entitlements.plist")
    list(APPEND _sign --entitlements "${DIR}/entitlements.plist")
  endif()

  foreach(_helper ${_daf_app_HELPERS})
    daf__depend_on_helper("${NAME}" "${_helper}")
    add_custom_command(TARGET "${NAME}" POST_BUILD
      COMMAND "${CMAKE_COMMAND}" -E copy "$<TARGET_FILE:${_helper}>" "$<TARGET_FILE_DIR:${NAME}>"
      COMMAND ${_sign} "$<TARGET_FILE_DIR:${NAME}>/$<TARGET_FILE_NAME:${_helper}>"
      VERBATIM)
  endforeach()
  add_custom_command(TARGET "${NAME}" POST_BUILD
    COMMAND ${_sign} "$<TARGET_BUNDLE_DIR:${NAME}>"
    COMMENT "Signing ${NAME}"
    VERBATIM)
endfunction()

# daf__add_windows_resources
# ------------------------------------------------------------------------------
#
# Add the icon, version and manifest of an application on Windows, with the
# arguments of daf_add_application().
#
function(daf__add_windows_resources NAME DIR)
  if(NOT _daf_app_CONSOLE)
    set_target_properties("${NAME}" PROPERTIES WIN32_EXECUTABLE TRUE)
    if(MSVC)
      # the entry point of a program with a regular main(), see daf__build_jack
      target_link_options("${NAME}" PRIVATE "/ENTRY:mainCRTStartup")
    endif()
  endif()

  string(REPLACE "." "," _numbers "${_daf_app_VERSION}.0.0.0")
  string(REGEX MATCH "^[0-9]+,[0-9]+,[0-9]+,[0-9]+" _numbers "${_numbers}")
  string(REPLACE "," "." _version "${_numbers}")

  # The linker of MSVC has the rights that a program asks for in a manifest of its own, and joins the two.
  set(_rights)
  if(NOT MSVC)
    set(_rights "  <trustInfo xmlns=\"urn:schemas-microsoft-com:asm.v3\">
    <security>
      <requestedPrivileges>
        <requestedExecutionLevel level=\"asInvoker\" uiAccess=\"false\"/>
      </requestedPrivileges>
    </security>
  </trustInfo>
")
  endif()
  daf__write_if_different("${DIR}/${NAME}.manifest" "\
<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>
<assembly xmlns=\"urn:schemas-microsoft-com:asm.v1\" manifestVersion=\"1.0\">
  <assemblyIdentity type=\"win32\" name=\"${_daf_app_IDENTIFIER}\" version=\"${_version}\"/>
  <dependency>
    <dependentAssembly>
      <assemblyIdentity type=\"win32\" name=\"Microsoft.Windows.Common-Controls\" version=\"6.0.0.0\"
        processorArchitecture=\"*\" publicKeyToken=\"6595b64144ccf1df\" language=\"*\"/>
    </dependentAssembly>
  </dependency>
${_rights}  <compatibility xmlns=\"urn:schemas-microsoft-com:compatibility.v1\">
    <application>
      <supportedOS Id=\"{35138b9a-5d96-4fbd-8e2d-a2440225f93a}\"/>
      <supportedOS Id=\"{4a2f28e3-53b9-4441-ba9c-d69d4a4a6e38}\"/>
      <supportedOS Id=\"{1f676c76-80e1-4239-95bb-83d0f6d0da78}\"/>
      <supportedOS Id=\"{8e0f7a12-bfb3-4fe8-b9a5-48fd50a15a9a}\"/>
    </application>
  </compatibility>
  <application xmlns=\"urn:schemas-microsoft-com:asm.v3\">
    <windowsSettings>
      <dpiAware xmlns=\"http://schemas.microsoft.com/SMI/2005/WindowsSettings\">true/pm</dpiAware>
      <dpiAwareness xmlns=\"http://schemas.microsoft.com/SMI/2016/WindowsSettings\">PerMonitorV2, PerMonitor</dpiAwareness>
    </windowsSettings>
  </application>
</assembly>
")

  # This needs no header, whose constants are 24 for RT_MANIFEST and those of a Windows program in FILEOS and FILETYPE.
  set(_resources "// Made by daf_add_application(), do not edit\n\n#pragma code_page(65001)\n\n")
  if(NOT "${_daf_app_ICON}" STREQUAL "")
    daf__convert_icon(ico "${_daf_app_ICON}" "${DIR}/${NAME}.ico")
    string(APPEND _resources "1 ICON \"${DIR}/${NAME}.ico\"\n\n")
  endif()
  if(MSVC)
    target_sources("${NAME}" PRIVATE "${DIR}/${NAME}.manifest")
  else()
    string(APPEND _resources "1 24 \"${DIR}/${NAME}.manifest\"\n\n")
  endif()
  string(APPEND _resources "1 VERSIONINFO
FILEVERSION ${_numbers}
PRODUCTVERSION ${_numbers}
FILEFLAGSMASK 0x3f
FILEFLAGS 0
FILEOS 0x40004
FILETYPE 1
BEGIN
  BLOCK \"StringFileInfo\"
  BEGIN
    BLOCK \"040904b0\"
    BEGIN
")
  daf__append_resource_text(_resources CompanyName "${_daf_app_COMPANY_NAME}")
  daf__append_resource_text(_resources FileDescription "${_daf_app_PRODUCT_NAME}")
  daf__append_resource_text(_resources FileVersion "${_daf_app_VERSION}")
  daf__append_resource_text(_resources InternalName "${NAME}")
  daf__append_resource_text(_resources LegalCopyright "${_daf_app_COPYRIGHT}")
  daf__append_resource_text(_resources OriginalFilename "${NAME}.exe")
  daf__append_resource_text(_resources ProductName "${_daf_app_PRODUCT_NAME}")
  daf__append_resource_text(_resources ProductVersion "${_daf_app_VERSION}")
  string(APPEND _resources "    END
  END
  BLOCK \"VarFileInfo\"
  BEGIN
    VALUE \"Translation\", 0x409, 1200
  END
END
")
  daf__write_if_different("${DIR}/${NAME}.rc" "${_resources}")
  target_sources("${NAME}" PRIVATE "${DIR}/${NAME}.rc")
  if(NOT "${_daf_app_ICON}" STREQUAL "")
    set_property(SOURCE "${DIR}/${NAME}.rc" APPEND PROPERTY OBJECT_DEPENDS "${DIR}/${NAME}.ico")
  endif()
  if(NOT MSVC)
    set_property(SOURCE "${DIR}/${NAME}.rc" APPEND PROPERTY OBJECT_DEPENDS "${DIR}/${NAME}.manifest")
  endif()
endfunction()

# daf__append_resource_text
# ------------------------------------------------------------------------------
#
# Append a text to the source of a version resource.
#
function(daf__append_resource_text VAR KEY TEXT)
  string(REPLACE "\\" "\\\\" TEXT "${TEXT}")
  string(REPLACE "\"" "\"\"" TEXT "${TEXT}")
  string(REPLACE "\n" "\\n" TEXT "${TEXT}")
  set("${VAR}" "${${VAR}}      VALUE \"${KEY}\", \"${TEXT}\"\n" PARENT_SCOPE)
endfunction()
