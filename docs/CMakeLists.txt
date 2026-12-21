# SPDX-FileCopyrightText: (C) 2019 - 2026 Chris Rizzitello <sithlord48@gmail.com>
# SPDX-License-Identifier: MIT


option(BUILD_DEV_DOCS "Build and install developer documentation" OFF)
if (BUILD_DEV_DOCS)
  add_subdirectory(dev)
endif()

set(HELP_FILES HelpMain.md Configuration.md Issues.md Security.md)
set(HELP_FILES_ZH_CN ${HELP_FILES})
list(TRANSFORM HELP_FILES_ZH_CN PREPEND "zh_CN/")

# Show our documents in the IDE
add_custom_target(docs ALL
  SOURCES
    Readme.md
    ${HELP_FILES}
    ${HELP_FILES_ZH_CN}
)

install(FILES Readme.md ${HELP_FILES} DESTINATION ${CMAKE_INSTALL_DOCDIR})
install(FILES ${HELP_FILES_ZH_CN} DESTINATION ${CMAKE_INSTALL_DOCDIR}/zh_CN)

# Make sure that help docs are moved.
foreach(help_file IN LISTS HELP_FILES HELP_FILES_ZH_CN)
  add_custom_command(TARGET docs PRE_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
      "${CMAKE_CURRENT_SOURCE_DIR}/${help_file}"
      "${CMAKE_CURRENT_BINARY_DIR}/${help_file}"
    VERBATIM
  )
endforeach()

