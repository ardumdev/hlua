# usage: cmake -DNATIVES=<dir> -DVERSION=<x.y.z> -DOUT=<dir> [-DREQUIRE_ALL=ON] -P unity_tgz.cmake
# NATIVES layout: win-x64/hlua.dll  linux-x64/libhlua.so  osx/libhlua.dylib
# Builds <OUT>/com.hlua-<VERSION>.tgz, a Unity tarball package (needs a .meta for every file and folder).
get_filename_component(ROOT ${CMAKE_CURRENT_LIST_DIR}/.. ABSOLUTE)
set(PKG ${ROOT}/bindings/unity/com.hlua)
set(STAGE ${OUT}/stage)
set(P ${STAGE}/package)
file(REMOVE_RECURSE ${STAGE})
file(MAKE_DIRECTORY ${P}/Runtime)

foreach(f package.json package.json.meta README.md README.md.meta Runtime.meta Runtime/Hlua.Runtime.asmdef Runtime/Hlua.Runtime.asmdef.meta)
  get_filename_component(d ${f} DIRECTORY)
  file(COPY ${PKG}/${f} DESTINATION ${P}/${d})
endforeach()
file(READ ${P}/package.json PJ)
string(REGEX REPLACE "\"version\": \"[^\"]*\"" "\"version\": \"${VERSION}\"" PJ "${PJ}")
file(WRITE ${P}/package.json "${PJ}")

# GUID = md5 of the package-relative path: 32 hex chars, stable across releases
function(guid rel out)
  string(MD5 g "com.hlua/${rel}")
  set(${out} ${g} PARENT_SCOPE)
endfunction()
function(folder_meta rel)
  guid(${rel} g)
  file(WRITE ${P}/${rel}.meta "fileFormatVersion: 2\nguid: ${g}\nfolderAsset: yes\nDefaultImporter:\n  externalObjects: {}\n  userData: \n  assetBundleName: \n  assetBundleVariant: \n")
endfunction()

file(GLOB CS ${ROOT}/bindings/dotnet/Hlua/*.cs)
foreach(c ${CS})
  get_filename_component(n ${c} NAME)
  file(COPY ${c} DESTINATION ${P}/Runtime)
  guid(Runtime/${n} g)
  file(WRITE ${P}/Runtime/${n}.meta "fileFormatVersion: 2\nguid: ${g}\nMonoImporter:\n  serializedVersion: 2\n  defaultReferences: []\n  executionOrder: 0\n  icon: {instanceID: 0}\n  userData: \n  assetBundleName: \n  assetBundleVariant: \n")
endforeach()

# rid;file;plugin folder;Plugins~ folder
foreach(spec "win-x64|hlua.dll|x86_64" "linux-x64|libhlua.so|x86_64" "osx|libhlua.dylib|macOS")
  string(REPLACE "|" ";" s "${spec}")
  list(GET s 0 rid)
  list(GET s 1 lib)
  list(GET s 2 dir)
  if(EXISTS ${NATIVES}/${rid}/${lib})
    file(COPY ${NATIVES}/${rid}/${lib} DESTINATION ${P}/Runtime/Plugins/${dir})
    file(COPY ${PKG}/Plugins~/${dir}/${lib}.meta DESTINATION ${P}/Runtime/Plugins/${dir})
  elseif(REQUIRE_ALL)
    message(FATAL_ERROR "missing native ${NATIVES}/${rid}/${lib}")
  endif()
endforeach()
folder_meta(Runtime/Plugins)
foreach(dir x86_64 macOS)
  file(MAKE_DIRECTORY ${P}/Runtime/Plugins/${dir}) # kept even if its native was skipped, so the meta has a folder
  folder_meta(Runtime/Plugins/${dir})
endforeach()

execute_process(COMMAND ${CMAKE_COMMAND} -E tar czf ${OUT}/com.hlua-${VERSION}.tgz package WORKING_DIRECTORY ${STAGE} RESULT_VARIABLE rc)
if(rc)
  message(FATAL_ERROR "tar failed (${rc})")
endif()
