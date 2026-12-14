# SPDX-License-Identifier: Apache-2.0
# Created by mlevitin & Codex.

foreach(marker IN ITEMS "action=group_write" "layer=transfer action=send" "layer=nisca action=send_tr"
    "layer=scs action=send sequence=" "vc_generation=[^ ]+ action=%s")
  file(STRINGS "${daemon}" matches REGEX "${marker}" LIMIT_COUNT 1)
  if(expect_trace AND NOT matches)
    message(FATAL_ERROR "Debug daemon is missing frame trace: ${marker}")
  elseif(NOT expect_trace AND matches)
    message(FATAL_ERROR "Non-debug daemon contains frame trace: ${marker}")
  endif()
endforeach()
