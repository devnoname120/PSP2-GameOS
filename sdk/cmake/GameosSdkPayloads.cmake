# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 shoui520
#
# Helper for bundling GameOS installer payloads into a game VPK so the game
# can opt into self-contained installation via gameosSdkInstallEx() /
# GAMEOS_SDK_BOOT_FLAG_ALLOW_INSTALL without needing the standalone GameOS app.
#
# Usage:
#   include(path/to/sdk/cmake/GameosSdkPayloads.cmake)
#   gameos_sdk_collect_vpk_payloads(GAMEOS_VPK_FILES "${PATH_TO_GAMEOS_DATA}")
#   vita_create_vpk(MyGame.vpk MYGAME001 eboot.bin
#     VERSION 01.00
#     NAME "My Game"
#     ${GAMEOS_VPK_FILES}
#   )
#
# PATH_TO_GAMEOS_DATA should point to the `data/` directory extracted from a
# matching GameOS.vpk release (containing gameos_loader.skprx, fw360/, fw365/,
# psp2config.txt, psp2cfg_n.txt, kd/net_ps_stub.skprx, sync_stamp.txt).

function(gameos_sdk_collect_vpk_payloads OUT_VAR PAYLOAD_DIR)
  set(VPK_PREFIX "gameos_data")
  if(ARGC GREATER 2)
    set(VPK_PREFIX "${ARGV2}")
  endif()

  if(NOT EXISTS "${PAYLOAD_DIR}/gameos_loader.skprx")
    message(FATAL_ERROR
      "gameos_sdk_collect_vpk_payloads: missing ${PAYLOAD_DIR}/gameos_loader.skprx. "
      "Extract data/ from a matching GameOS.vpk release.")
  endif()

  file(GLOB_RECURSE _files RELATIVE "${PAYLOAD_DIR}" "${PAYLOAD_DIR}/*")
  set(_vpk_args "")
  foreach(_rel IN LISTS _files)
    list(APPEND _vpk_args FILE "${PAYLOAD_DIR}/${_rel}" "${VPK_PREFIX}/${_rel}")
  endforeach()

  set(${OUT_VAR} "${_vpk_args}" PARENT_SCOPE)
endfunction()
