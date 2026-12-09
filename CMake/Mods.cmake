include(functions/copy_files)
include(functions/trim_retired_files)

if(NOT DEFINED DEVILUTIONX_MODS_OUTPUT_DIRECTORY)
  set(DEVILUTIONX_MODS_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/mods")
endif()

set(hellfire_mod
  manifest.ini
  lua/mods/hf/init.lua
  nlevels/cutl5w.clx
  nlevels/cutl6w.clx
  nlevels/l5data/cornerstone.dun
  nlevels/l5data/uberroom.dun
  txtdata/classes/sorcerer/attributes.tsv
  txtdata/classes/sorcerer/starting_loadout.tsv
  txtdata/classes/classdat.tsv
  txtdata/items/item_prefixes.tsv
  txtdata/items/item_suffixes.tsv
  txtdata/items/unique_itemdat.tsv
  txtdata/missiles/misdat.tsv
  txtdata/missiles/missile_sprites.tsv
  txtdata/monsters/monstdat.tsv
  txtdata/sound/effects.tsv
  txtdata/spells/spelldat.tsv
  txtdata/towners/quest_dialog.tsv
  txtdata/towners/towners.tsv
  ui_art/diablo.pal
  ui_art/hf_titlew.clx
  ui_art/supportw.clx
  ui_art/mainmenuw.clx)

if(NOT UNPACKED_MPQS)
  list(APPEND hellfire_mod
    data/inv/objcurs2-widths.txt)
endif()

if(APPLE)
  foreach(asset_file ${hellfire_mod})
    set(src "${CMAKE_CURRENT_SOURCE_DIR}/mods/hf/${asset_file}")
    get_filename_component(_asset_dir "${asset_file}" DIRECTORY)
    set_source_files_properties("${src}" PROPERTIES
      MACOSX_PACKAGE_LOCATION "Resources/mods/hf/${_asset_dir}"
      XCODE_EXPLICIT_FILE_TYPE compiled)
    target_sources(${BIN_TARGET} PRIVATE "${src}")
  endforeach()
else()
  copy_files(
    FILES ${hellfire_mod}
    SRC_PREFIX "mods/hf/"
    OUTPUT_DIR "${DEVILUTIONX_MODS_OUTPUT_DIRECTORY}/hf"
    OUTPUT_VARIABLE HELLFIRE_OUTPUT_FILES)
  set(HELLFIRE_MPQ_FILES ${hellfire_mod})
  add_trim_target(hellfire_trim_assets
    ROOT_FOLDER "${DEVILUTIONX_MODS_OUTPUT_DIRECTORY}/hf"
    CURRENT_FILES ${HELLFIRE_MPQ_FILES})

  if(BUILD_ASSETS_MPQ)
    set(HELLFIRE_MPQ "${DEVILUTIONX_MODS_OUTPUT_DIRECTORY}/hf.mpq")
    add_custom_command(
      COMMENT "Building hf.mpq"
      OUTPUT "${HELLFIRE_MPQ}"
      COMMAND ${CMAKE_COMMAND} -E remove -f "${HELLFIRE_MPQ}"
      COMMAND ${SMPQ} -A -M 1 -C BZIP2 -c "${HELLFIRE_MPQ}" ${HELLFIRE_MPQ_FILES}
      WORKING_DIRECTORY "${DEVILUTIONX_MODS_OUTPUT_DIRECTORY}/hf"
      DEPENDS ${TRIM_COMMAND_BYPRODUCT} ${HELLFIRE_OUTPUT_FILES}
      VERBATIM)
    add_custom_target(hellfire_mpq DEPENDS "${HELLFIRE_MPQ}")
    add_dependencies(hellfire_mpq hellfire_trim_assets)
    add_dependencies(libdevilutionx hellfire_mpq)
  else()
    add_custom_target(hellfire_copied_assets DEPENDS ${HELLFIRE_OUTPUT_FILES})
    add_dependencies(hellfire_copied_assets hellfire_trim_assets)
    add_dependencies(libdevilutionx hellfire_copied_assets)
  endif()
endif()

# The example mod mods/risingsun (docs/custom-towns.md) is not built in: it is packed into mods/risingsun.mpq, to be put in a
# player's mods folder. A packed mod is identified by its hash, so it plays in multiplayer; loose mod files do not (loose
# *.lua, *.tsv or *.sol files turn multiplayer off).
set(risingsun_mod
  manifest.ini
  lua/mods/risingsun/init.lua
  towners/twnf/twnflean.cel
  levels/risingsun/tavern.cel
  levels/risingsun/tavern.dun
  levels/risingsun/tavern.min
  levels/risingsun/tavern.sol
  levels/risingsun/tavern.til
  levels/risingsun/fire.cl2
  levels/risingsun/tavern.pal
  levels/risingsun/tavern_add.cel
  levels/risingsun/tavern_add.min
  levels/risingsun/tavern_add.sol
  levels/risingsun/tavern_add.til
  levels/risingsun/tavern_town.dun
  levels/risingsun/tavern_roof.dun
  levels/risingsun/firetown.cl2
  levels/risingsun/automap.dun
  levels/risingsun/loft.cel
  levels/risingsun/loft.dun
  levels/risingsun/loft.min
  levels/risingsun/loft.pal
  levels/risingsun/loft.sol
  levels/risingsun/loft.til)

if(BUILD_ASSETS_MPQ)
  set(RISINGSUN_MPQ "${DEVILUTIONX_MODS_OUTPUT_DIRECTORY}/risingsun.mpq")
  list(TRANSFORM risingsun_mod PREPEND "${CMAKE_CURRENT_SOURCE_DIR}/mods/risingsun/" OUTPUT_VARIABLE RISINGSUN_SOURCES)
  add_custom_command(
    COMMENT "Building risingsun.mpq"
    OUTPUT "${RISINGSUN_MPQ}"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${DEVILUTIONX_MODS_OUTPUT_DIRECTORY}"
    COMMAND ${CMAKE_COMMAND} -E remove -f "${RISINGSUN_MPQ}"
    COMMAND ${SMPQ} -A -M 1 -C BZIP2 -c "${RISINGSUN_MPQ}" ${risingsun_mod}
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/mods/risingsun"
    DEPENDS ${RISINGSUN_SOURCES}
    VERBATIM)
  add_custom_target(risingsun_mpq ALL DEPENDS "${RISINGSUN_MPQ}")
endif()
