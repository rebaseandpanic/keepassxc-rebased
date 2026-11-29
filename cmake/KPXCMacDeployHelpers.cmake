# Copyright (C) 2026 rebaseandpanic <https://github.com/rebaseandpanic>
# SPDX-License-Identifier: GPL-2.0-only OR GPL-3.0-only
#
# Running macdeployqt on a POST_BUILD copied binaries is pointless when using CPack because
# the copied binaries will be overridden by the corresponding install(TARGETS) commands.
# That's why we run macdeployqt using install(CODE) on the already installed binaries.
# The precondition is that all install(TARGETS) calls have to be called before this function is
# called.
# macdeloyqt is called only once, but it is given all executables that should be processed.
function(kpxc_run_macdeployqt_at_install_time)
    set(NO_VALUE_OPTIONS)
    set(SINGLE_VALUE_OPTIONS
        APP_NAME
    )
    set(MULTI_VALUE_OPTIONS
        EXTRA_BINARIES
    )
    cmake_parse_arguments(PARSE_ARGV 0 ARG
        "${NO_VALUE_OPTIONS}" "${SINGLE_VALUE_OPTIONS}" "${MULTI_VALUE_OPTIONS}"
    )

    set(ESCAPED_PREFIX "\${CMAKE_INSTALL_PREFIX}")
    set(APP_BUNDLE_NAME "${ARG_APP_NAME}.app")
    set(APP_BUNDLE_PATH "${ESCAPED_PREFIX}/${APP_BUNDLE_NAME}")

    # Collect extra binaries and plugins that should be handled by macdpeloyqt.
    set(EXTRA_BINARIES "")
    foreach(EXTRA_BINARY ${ARG_EXTRA_BINARIES})
        set(INSTALLED_BINARY_PATH "${ESCAPED_PREFIX}/${EXTRA_BINARY}")
        list(APPEND EXTRA_BINARIES "-executable=${INSTALLED_BINARY_PATH}")
    endforeach()

    # A system Qt may contain PDF and virtual keyboard plugins unrelated to this app.
    find_program(QTPATHS_EXE qtpaths HINTS "${Qt6_TOOLS_PREFIX}/bin")
    if(NOT QTPATHS_EXE)
        message(FATAL_ERROR "qtpaths is required to locate macOS deployment plugins")
    endif()
    execute_process(COMMAND "${QTPATHS_EXE}" --query QT_INSTALL_PLUGINS
                    OUTPUT_VARIABLE QT_PLUGIN_ROOT OUTPUT_STRIP_TRAILING_WHITESPACE
                    RESULT_VARIABLE QTPATHS_RESULT)
    if(NOT QTPATHS_RESULT EQUAL 0)
        message(FATAL_ERROR "Cannot locate Qt plugins")
    endif()
    set(MACOS_QT_PLUGINS
        platforms/libqcocoa.dylib
        styles/libqmacstyle.dylib
        imageformats/libqgif.dylib
        imageformats/libqico.dylib
        imageformats/libqjpeg.dylib
        imageformats/libqsvg.dylib
        tls/libqsecuretransportbackend.dylib
        tls/libqcertonlybackend.dylib
        networkinformation/libqscnetworkreachability.dylib)
    set(PLUGIN_COPY_CODE "")
    foreach(PLUGIN ${MACOS_QT_PLUGINS})
        if(EXISTS "${QT_PLUGIN_ROOT}/${PLUGIN}")
            get_filename_component(PLUGIN_TYPE "${PLUGIN}" DIRECTORY)
            get_filename_component(PLUGIN_SOURCE "${QT_PLUGIN_ROOT}/${PLUGIN}" REALPATH)
            string(APPEND PLUGIN_COPY_CODE
                "file(INSTALL DESTINATION \"${ESCAPED_PREFIX}/${PLUGIN_INSTALL_DIR}/${PLUGIN_TYPE}\" TYPE FILE FILES \"${PLUGIN_SOURCE}\")\n")
            list(APPEND EXTRA_BINARIES "-executable=${ESCAPED_PREFIX}/${PLUGIN_INSTALL_DIR}/${PLUGIN}")
        elseif(PLUGIN STREQUAL "platforms/libqcocoa.dylib")
            message(FATAL_ERROR "Qt Cocoa platform plugin is required")
        endif()
    endforeach()

    list(JOIN EXTRA_BINARIES " " EXTRA_BINARIES_STR)

    if(CMAKE_VERSION VERSION_GREATER "3.14")
        set(COMMAND_ECHO "COMMAND_ECHO STDOUT")
    else()
        set(COMMAND_ECHO "")
    endif()

    set(COMMAND_ARGS
        ${DEPLOYQT_EXE}
        ${APP_BUNDLE_PATH}

        # Adjusts dependency rpaths of extra binaries
        ${EXTRA_BINARIES_STR}
        -no-plugins
        -no-codesign
        -libpath=${Qt6_TOOLS_PREFIX}/lib

        # Silences warnings on subsequent re-installations
        -always-overwrite
    )

    install(CODE
    "
${PLUGIN_COPY_CODE}
execute_process(
    COMMAND ${COMMAND_ARGS}
    ${COMMAND_ECHO}
    RESULT_VARIABLE EXIT_CODE
)
if(NOT EXIT_CODE EQUAL 0)
    message(FATAL_ERROR
        \"Running ${COMMAND_ARGS} failed with exit code \${EXIT_CODE}.\")
endif()
")
endfunction()
