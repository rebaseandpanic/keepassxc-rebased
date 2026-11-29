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
        TLS_PLUGIN_DIR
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
    # Prefer target plugins when cross compiling; host qtpaths describes the host Qt.
    find_path(QT_PLUGIN_ROOT platforms/libqcocoa.dylib
        HINTS "${Qt6_PREFIX}" "${Qt6_PREFIX}/Qt6"
        PATH_SUFFIXES plugins share/qt/plugins)
    if(NOT QT_PLUGIN_ROOT)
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
    endif()
    set(MACOS_QT_PLUGINS
        platforms/libqcocoa.dylib
        styles/libqmacstyle.dylib
        iconengines/libqsvgicon.dylib
        imageformats/libqgif.dylib
        imageformats/libqico.dylib
        imageformats/libqjpeg.dylib
        imageformats/libqsvg.dylib
        networkinformation/libqapplenetworkinformation.dylib
        networkinformation/libqscnetworkreachability.dylib)
    # Preserve upstream's TLS deployment fix, and pass every backend through
    # macdeployqt so that its dependencies and rpaths are also deployed.
    if(IS_DIRECTORY "${ARG_TLS_PLUGIN_DIR}")
        set(TLS_PLUGIN_ROOT "${ARG_TLS_PLUGIN_DIR}")
    else()
        set(TLS_PLUGIN_ROOT "${QT_PLUGIN_ROOT}/tls")
    endif()
    file(GLOB TLS_PLUGINS "${TLS_PLUGIN_ROOT}/*.dylib")
    foreach(TLS_PLUGIN ${TLS_PLUGINS})
        get_filename_component(TLS_PLUGIN_NAME "${TLS_PLUGIN}" NAME)
        list(APPEND MACOS_QT_PLUGINS "tls/${TLS_PLUGIN_NAME}")
    endforeach()
    set(PLUGIN_COPY_CODE "")
    foreach(PLUGIN ${MACOS_QT_PLUGINS})
        if(PLUGIN MATCHES "^tls/")
            get_filename_component(PLUGIN_NAME "${PLUGIN}" NAME)
            set(PLUGIN_PATH "${TLS_PLUGIN_ROOT}/${PLUGIN_NAME}")
        else()
            set(PLUGIN_PATH "${QT_PLUGIN_ROOT}/${PLUGIN}")
        endif()
        if(EXISTS "${PLUGIN_PATH}")
            get_filename_component(PLUGIN_TYPE "${PLUGIN}" DIRECTORY)
            get_filename_component(PLUGIN_SOURCE "${PLUGIN_PATH}" REALPATH)
            string(APPEND PLUGIN_COPY_CODE
                "file(INSTALL DESTINATION \"${ESCAPED_PREFIX}/${PLUGIN_INSTALL_DIR}/${PLUGIN_TYPE}\" TYPE FILE FILES \"${PLUGIN_SOURCE}\")\n")
            list(APPEND EXTRA_BINARIES "-executable=${ESCAPED_PREFIX}/${PLUGIN_INSTALL_DIR}/${PLUGIN}")
        elseif(PLUGIN STREQUAL "platforms/libqcocoa.dylib")
            message(FATAL_ERROR "Qt Cocoa platform plugin is required")
        elseif(PLUGIN STREQUAL "iconengines/libqsvgicon.dylib")
            message(FATAL_ERROR "Qt SVG icon engine plugin is required")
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
