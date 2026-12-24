# Compiles every file in panel/ into the binary, so the control panel cannot be
# altered on disk and the program stays a single file.
#
#   pf_embed_panel(<panel dir> <output .c>)   configure-time registration
#   cmake -DPANEL_DIR=.. -DOUT=.. -P EmbedPanel.cmake   build-time generator

if(CMAKE_SCRIPT_MODE_FILE)
  file(GLOB_RECURSE files RELATIVE "${PANEL_DIR}" "${PANEL_DIR}/*")
  list(SORT files)
  set(body "/* Generated from panel/. Do not edit. */\n#include \"admin/assets.h\"\n\n")
  set(table "")
  set(index 0)
  foreach(rel IN LISTS files)
    file(READ "${PANEL_DIR}/${rel}" hex HEX)
    string(LENGTH "${hex}" hex_len)
    math(EXPR size "${hex_len} / 2")
    string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," bytes "${hex}")
    # Break lines so no compiler hits a line-length limit.
    string(REGEX REPLACE "((0x[0-9a-f][0-9a-f],)(0x[0-9a-f][0-9a-f],)(0x[0-9a-f][0-9a-f],)(0x[0-9a-f][0-9a-f],)(0x[0-9a-f][0-9a-f],)(0x[0-9a-f][0-9a-f],)(0x[0-9a-f][0-9a-f],)(0x[0-9a-f][0-9a-f],))" "\\1\n" bytes "${bytes}")
    string(APPEND body "static const unsigned char pf_asset_${index}[] = {\n${bytes}0x00};\n\n")
    string(APPEND table "    {\"/${rel}\", pf_asset_${index}, ${size}u},\n")
    math(EXPR index "${index} + 1")
  endforeach()
  string(APPEND body "const pf_asset pf_panel_assets[] = {\n${table}    {0, 0, 0}\n};\n")
  file(WRITE "${OUT}" "${body}")
  return()
endif()

set(PF_EMBED_SCRIPT "${CMAKE_CURRENT_LIST_FILE}")

function(pf_embed_panel panel_dir out)
  file(GLOB_RECURSE inputs CONFIGURE_DEPENDS "${panel_dir}/*")
  add_custom_command(
    OUTPUT "${out}"
    COMMAND "${CMAKE_COMMAND}" "-DPANEL_DIR=${panel_dir}" "-DOUT=${out}" -P "${PF_EMBED_SCRIPT}"
    DEPENDS ${inputs} "${PF_EMBED_SCRIPT}"
    COMMENT "Embedding control panel assets"
    VERBATIM)
endfunction()
