# Helper functions of the N-Gage SDK.  The first group keeps the names and
# signatures of the previous toolchain; the second group is new.
include_guard(GLOBAL)
cmake_policy(SET CMP0053 NEW)

if(CMAKE_HOST_WIN32)
  set(_ngx ".exe")
else()
  set(_ngx "")
endif()
set(_NGAGE_TOOLS_DIR "${NGAGESDK_ROOT}/libexec/tools")
if(NOT EXISTS "${_NGAGE_TOOLS_DIR}/makesis${_ngx}" AND CMAKE_HOST_WIN32)
  set(_NGAGE_TOOLS_DIR "${EPOC_PLATFORM}/Tools")   # the SDK's original Win32 tools
endif()

# ------------------------------------------------------------------ compatible API

# build_dll(<static lib target> <file name> <extension> <uid1> <uid2> <uid3> <libs>)
# Links the static library <LIB>.lib into a DLL that exports every function
# defined in it (the previous implementation exported everything via dlltool).
function(build_dll LIB FILENAME EXTENSION UID1 UID2 UID3 LIBS)
  # the previous version generated <file>.def from the library; projects may depend on that target
  add_custom_target(${FILENAME}.def DEPENDS ${LIB})
  build_dll_ex("${LIB}" "${FILENAME}" "${EXTENSION}" "${UID1}" "${UID2}" "${UID3}" "${LIBS}" "")
  add_dependencies(${FILENAME}_tmp.exp ${FILENAME}.def)
endfunction()

# build_dll_ex(... <def_file>): exports listed in a .def file (EXPORTS section,
# ordinal order) or, when empty, all global functions of the library.
function(build_dll_ex LIB FILENAME EXTENSION UID1 UID2 UID3 LIBS def_file)
  set(_out "${CMAKE_CURRENT_BINARY_DIR}/${FILENAME}.${EXTENSION}")
  set(_exp)
  if(def_file)
    set(_exp "--def=${def_file}")
  else()
    set(_exp "--export-all")
  endif()
  # LIBS is a CMake list, passed on as separate arguments like before
  set(_libs ${LIBS})
  # The previous version linked in six steps, one target each (dlltool, ld, dlltool, dlltool, ld,
  # petran).  The link is a single step now, but the old target names stay available because
  # projects add dependencies between them; they are empty and chained in the old order.
  set(_prev ${LIB})
  foreach(_step _tmp.exp .bas .exp _tmp.lib .map)
    add_custom_target(${FILENAME}${_step})
    add_dependencies(${FILENAME}${_step} ${_prev})
    set(_prev ${FILENAME}${_step})
  endforeach()
  # target name as before (<file>.<ext>); like the previous version it always relinks.
  # The import library keeps its old name <file>_tmp.lib: <file>.lib is usually the static
  # library of the DLL's own code (LIB and FILENAME are often the same).
  add_custom_target(${FILENAME}.${EXTENSION} ALL
    COMMAND "${NGAGE_CC}" --dll ${_exp} "--uid1=${UID1}" "--uid2=${UID2}" "--uid3=${UID3}"
            "--dll-name=${FILENAME}[${UID3}].${EXTENSION}"
            --whole-archive "$<TARGET_FILE:${LIB}>" --no-whole-archive ${_libs}
            -o "${_out}" --implib "${CMAKE_CURRENT_BINARY_DIR}/${FILENAME}_tmp.lib"
    DEPENDS ${LIB} VERBATIM)
  add_dependencies(${FILENAME}.${EXTENSION} ${_prev})
endfunction()

function(pack_assets resource_dir resources)
  add_custom_target(data.pfs ALL
    WORKING_DIRECTORY ${resource_dir}
    COMMAND "${SDK_ROOT}/tools/packer${_ngx}" ${resources})
endfunction()

function(copy_file_ex main_dep source_dir dest_dir src_file dst_file)
  add_custom_command(TARGET ${main_dep} POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy ${source_dir}/${src_file} ${dest_dir}/${dst_file})
endfunction()

function(copy_file main_dep source_dir dest_dir file)
  copy_file_ex(${main_dep} ${source_dir} ${dest_dir} ${file} ${file})
endfunction()

function(install_file main_dep project_name source_dir file drive_letter)
  add_custom_command(TARGET ${main_dep} POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy ${source_dir}/${file} ${drive_letter}:/system/apps/${project_name}/${file})
endfunction()

# build_resource(<source dir> <basename> <extra cpp args>) -> <basename>.rsc/.rsg
function(build_resource source_dir basename extra_args)
  separate_arguments(_extra NATIVE_COMMAND "${extra_args}")
  # target name as before (<basename>.rsc); like the previous version it always runs
  add_custom_target(${basename}.rsc ALL
    COMMAND "${NGAGE_RCOMP}" ${_extra} -I "${source_dir}" -I "${source_dir}/../inc"
            "${source_dir}/${basename}.rss" -o "${CMAKE_CURRENT_BINARY_DIR}/${basename}.rsc"
            -H "${CMAKE_CURRENT_BINARY_DIR}/${basename}.rsg"
    DEPENDS "${source_dir}/${basename}.rss" VERBATIM)
endfunction()

function(build_aif source_dir basename UID3)
  add_custom_target(${basename}.aif ALL
    DEPENDS ${source_dir}/${basename}.aifspec
    WORKING_DIRECTORY ${source_dir}
    COMMAND "${SDK_ROOT}/tools/genaif${_ngx}" -u ${UID3} ${source_dir}/${basename}.aifspec
            ${CMAKE_CURRENT_BINARY_DIR}/${basename}.aif)
  if(TARGET ${basename}.mbm)
    add_dependencies(${basename}.aif ${basename}.mbm)   # icons made by build_mbm()
  endif()
endfunction()

function(build_sis source_dir basename)
  add_custom_target(${basename}.sis ALL
    DEPENDS ${source_dir}/${basename}.pkg
    WORKING_DIRECTORY ${source_dir}
    COMMAND "${_NGAGE_TOOLS_DIR}/makesis${_ngx}" ${source_dir}/${basename}.pkg ${CMAKE_CURRENT_BINARY_DIR}/${basename}.sis)
endfunction()

# ------------------------------------------------------------------ new API

# ngage_exe(<target> UID3 <uid> [STACK n] [HEAP min max])
function(ngage_exe target)
  cmake_parse_arguments(A "" "UID3;STACK" "HEAP" ${ARGN})
  if(A_UID3)
    target_link_options(${target} PRIVATE "--uid3=${A_UID3}")
  endif()
  if(A_STACK)
    target_link_options(${target} PRIVATE "--stack=${A_STACK}")
  endif()
  if(A_HEAP)
    list(GET A_HEAP 0 _hmin)
    list(GET A_HEAP 1 _hmax)
    target_link_options(${target} PRIVATE "--heap=${_hmin},${_hmax}")
  endif()
endfunction()

# ngage_app(<target> UID3 <uid>): polymorphic .app DLL exporting NewApplication()
function(ngage_app target)
  cmake_parse_arguments(A "" "UID3" "" ${ARGN})
  target_link_options(${target} PRIVATE --app "--uid3=${A_UID3}")
  set_target_properties(${target} PROPERTIES SUFFIX ".app")
  target_compile_definitions(${target} PRIVATE __DLL__)
endfunction()

# ngage_gcc2_sources(<file>...): compile these C++ files with the Symbian GCC2
# backend even when NGAGE_CXX_BACKEND=clang.
function(ngage_gcc2_sources)
  set_property(SOURCE ${ARGN} APPEND PROPERTY COMPILE_OPTIONS "--gcc2")
endfunction()

# build_mbm(<source dir> <basename> <png>... [FIT <WxH>...] [NO_MASK])
# Converts PNGs (with alpha) to <source dir>/<basename>.mbm: per PNG a 24-bit
# colour bitmap and an 8-bit mask, in the order given.  For application icons
# pass one PNG per size (42x29 and 44x44); FIT makes those sizes from a single
# PNG instead.  Relative PNG paths are taken from <source dir>.  The .mbm is
# written next to the .aifspec that names it; call build_mbm() before
# build_aif() with the same arguments and the AIF is built after it.
function(build_mbm source_dir basename)
  cmake_parse_arguments(A "NO_MASK" "" "FIT" ${ARGN})
  set(_out "${source_dir}/${basename}.mbm")
  set(_pngs)
  foreach(_p ${A_UNPARSED_ARGUMENTS})
    get_filename_component(_p "${_p}" ABSOLUTE BASE_DIR "${source_dir}")
    list(APPEND _pngs "${_p}")
  endforeach()
  if(NOT _pngs)
    message(FATAL_ERROR "build_mbm(${basename}): no PNG files given")
  endif()
  set(_opts)
  if(A_FIT)
    string(REPLACE ";" "," _fit "${A_FIT}")
    list(APPEND _opts --fit "${_fit}")
  endif()
  if(A_NO_MASK)
    list(APPEND _opts --no-mask)
  endif()
  add_custom_command(OUTPUT "${_out}"
    COMMAND "${NGAGE_PNG2MBM}" ${_opts} -o "${_out}" ${_pngs}
    DEPENDS ${_pngs} VERBATIM)
  add_custom_target(${basename}.mbm ALL DEPENDS "${_out}")
endfunction()

# ngage_resource(<target> <rss> [UID2 x UID3 y]): .rss -> .rsc + .rsg header
function(ngage_resource target rss)
  cmake_parse_arguments(A "" "UID2;UID3" "" ${ARGN})
  get_filename_component(_name "${rss}" NAME_WE)
  get_filename_component(_src "${rss}" ABSOLUTE)
  set(_rsc "${CMAKE_CURRENT_BINARY_DIR}/${_name}.rsc")
  set(_rsg "${CMAKE_CURRENT_BINARY_DIR}/${_name}.rsg")
  set(_uids)
  if(A_UID2)
    set(_uids --uid2 ${A_UID2} --uid3 ${A_UID3})
  endif()
  add_custom_command(OUTPUT "${_rsc}" "${_rsg}"
    COMMAND "${NGAGE_RCOMP}" "${_src}" -o "${_rsc}" -H "${_rsg}" ${_uids}
    DEPENDS "${_src}" VERBATIM)
  add_custom_target(${target}_${_name}_rsc DEPENDS "${_rsc}" "${_rsg}")
  add_dependencies(${target} ${target}_${_name}_rsc)
  target_include_directories(${target} PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
endfunction()

# ------------------------------------------------------------------ ngage-link (deploy over Bluetooth)

# Every .exe and .app target gets <target>-deploy (copy changed files to the
# phone) and <target>-run (deploy, start, report the exit), both through
# ngage-link.  Called at the end of the top-level CMakeLists.txt; names the
# project defines itself are left alone.  -DNGAGE_LINK_TARGETS=OFF turns it off.
function(_ngage_link_targets_in dir)
  get_property(_targets DIRECTORY "${dir}" PROPERTY BUILDSYSTEM_TARGETS)
  foreach(_t IN LISTS _targets)
    get_target_property(_type ${_t} TYPE)
    get_target_property(_suffix ${_t} SUFFIX)
    if(NOT _type STREQUAL "EXECUTABLE")
      continue()
    endif()
    if(_suffix AND NOT _suffix STREQUAL ".app" AND NOT _suffix STREQUAL ".exe")
      continue()                                 # .mdl, .dll, ...: not startable
    endif()
    foreach(_what run deploy)
      if(NOT TARGET ${_t}-${_what})
        add_custom_target(${_t}-${_what}
          COMMAND "${NGAGE_LINK}" ${_what} "$<TARGET_FILE:${_t}>"
          DEPENDS ${_t} USES_TERMINAL VERBATIM
          COMMENT "ngage-link ${_what} $<TARGET_FILE_NAME:${_t}>")
      endif()
    endforeach()
  endforeach()
  get_property(_subdirs DIRECTORY "${dir}" PROPERTY SUBDIRECTORIES)
  foreach(_d IN LISTS _subdirs)
    _ngage_link_targets_in("${_d}")
  endforeach()
endfunction()

function(_ngage_add_link_targets)
  _ngage_link_targets_in("${CMAKE_SOURCE_DIR}")
  # Visual Studio launches only programs inside the opened folder, so a
  # project with a launch.vs.json gets local copies of the SDK tools.
  if(CMAKE_HOST_WIN32 AND EXISTS "${CMAKE_SOURCE_DIR}/launch.vs.json" AND EXISTS "${NGAGE_LINK}")
    configure_file("${NGAGE_LINK}" "${CMAKE_SOURCE_DIR}/ngage-link.exe" COPYONLY)
    configure_file("${NGAGE_LINK}" "${CMAKE_SOURCE_DIR}/ngage-gdb.exe" COPYONLY)
    if(EXISTS "${NGAGESDK_ROOT}/bin/ngage-emu.exe")
      configure_file("${NGAGESDK_ROOT}/bin/ngage-emu.exe" "${CMAKE_SOURCE_DIR}/ngage-emu.exe" COPYONLY)
    endif()
    # tells the copies where the SDK is (gdb in libexec/gdb, the phone agent in lib/ngagelink)
    file(WRITE "${CMAKE_SOURCE_DIR}/ngage-link.sdk.tmp" "${NGAGESDK_ROOT}\n")
    configure_file("${CMAKE_SOURCE_DIR}/ngage-link.sdk.tmp" "${CMAKE_SOURCE_DIR}/ngage-link.sdk" COPYONLY)
    file(REMOVE "${CMAKE_SOURCE_DIR}/ngage-link.sdk.tmp")
  endif()
endfunction()
