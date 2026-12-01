# SPDX-FileCopyrightText: 2026 Méven Car <meven@kde.org>
# SPDX-License-Identifier: BSD-3-Clause

# Precompiled Qt headers, shared by the targets that compile with the same QT_ macros and the same
# position-independent code. GCC falls back to parsing the headers when a macro differs.

set(KWIN_PRECOMPILED_HEADERS
    <QByteArray>
    <QCoreApplication>
    <QDataStream>
    <QDebug>
    <QHash>
    <QLatin1StringView>
    <QList>
    <QLoggingCategory>
    <QMap>
    <QMetaType>
    <QObject>
    <QPointer>
    <QRect>
    <QSize>
    <QString>
    <QStringList>
    <QTimer>
    <QVariant>
)

function(_kwin_collect_targets directory result)
    get_property(targets DIRECTORY ${directory} PROPERTY BUILDSYSTEM_TARGETS)
    get_property(subdirectories DIRECTORY ${directory} PROPERTY SUBDIRECTORIES)
    foreach(subdirectory ${subdirectories})
        _kwin_collect_targets(${subdirectory} subdirectory_targets)
        list(APPEND targets ${subdirectory_targets})
    endforeach()
    set(${result} ${targets} PARENT_SCOPE)
endfunction()

# The QT_ macros that the Qt headers test, so not the ones that only name a linked module.
function(_kwin_qt_macros target result)
    get_target_property(directory ${target} SOURCE_DIR)
    get_property(directory_definitions DIRECTORY ${directory} PROPERTY COMPILE_DEFINITIONS)
    get_target_property(target_definitions ${target} COMPILE_DEFINITIONS)
    set(macros)
    foreach(definition ${directory_definitions} ${target_definitions})
        if(definition MATCHES "^QT_" AND NOT definition MATCHES "^QT_[A-Z_]*_LIB$" AND NOT definition MATCHES "^QT_TESTCASE_")
            list(APPEND macros ${definition})
        endif()
    endforeach()
    list(REMOVE_DUPLICATES macros)
    list(SORT macros)
    set(${result} ${macros} PARENT_SCOPE)
endfunction()

# With ENABLE_PCH off, only the tests get the precompiled headers.
function(kwin_share_precompiled_headers)
    if(CMAKE_DISABLE_PRECOMPILE_HEADERS)
        return()
    endif()

    # ccache caches no compile that uses a precompiled header unless its sloppiness allows it.
    set(launcher "")
    if(CMAKE_CXX_COMPILER_LAUNCHER)
        list(GET CMAKE_CXX_COMPILER_LAUNCHER 0 launcher)
    endif()
    get_filename_component(compiler ${CMAKE_CXX_COMPILER} REALPATH)
    set(ccache "")
    if(launcher MATCHES "ccache")
        set(ccache ${launcher})
    elseif(compiler MATCHES "ccache$")
        set(ccache ${compiler})
    endif()
    if(ccache)
        execute_process(COMMAND ${ccache} -k sloppiness OUTPUT_VARIABLE sloppiness ERROR_QUIET)
        if(NOT sloppiness MATCHES "pch_defines" OR NOT sloppiness MATCHES "time_macros")
            message(STATUS "Precompiled headers: off, ccache sloppiness lacks pch_defines,time_macros")
            return()
        endif()
    endif()

    _kwin_collect_targets(${CMAKE_SOURCE_DIR} targets)
    get_property(top_definitions DIRECTORY ${CMAKE_SOURCE_DIR} PROPERTY COMPILE_DEFINITIONS)
    set(top_macros)
    foreach(definition ${top_definitions})
        if(definition MATCHES "^QT_")
            list(APPEND top_macros ${definition})
        endif()
    endforeach()

    set(families)
    foreach(target ${targets})
        get_target_property(type ${target} TYPE)
        if(NOT type MATCHES "^(STATIC_LIBRARY|SHARED_LIBRARY|MODULE_LIBRARY|OBJECT_LIBRARY|EXECUTABLE)$")
            continue()
        endif()
        get_target_property(sources ${target} SOURCES)
        if(NOT sources MATCHES "\\.cpp")
            continue()
        endif()

        get_target_property(directory ${target} SOURCE_DIR)
        file(RELATIVE_PATH relative_directory ${CMAKE_SOURCE_DIR} ${directory})
        if(NOT ENABLE_PCH AND NOT relative_directory MATCHES "^(autotests|tests)(/|$)")
            continue()
        endif()

        get_target_property(position_independent ${target} POSITION_INDEPENDENT_CODE)
        if(type MATCHES "^(SHARED_LIBRARY|MODULE_LIBRARY)$" OR position_independent)
            set(position_independent ON)
        else()
            set(position_independent OFF)
        endif()
        _kwin_qt_macros(${target} macros)
        string(SHA1 family "${position_independent};${macros}")
        string(SUBSTRING ${family} 0 8 family)
        set(host kwin_precompiled_headers_${family})

        if(NOT TARGET ${host})
            add_library(${host} OBJECT ${CMAKE_BINARY_DIR}/kwin_precompiled_headers.cpp)
            set_target_properties(${host} PROPERTIES POSITION_INDEPENDENT_CODE ${position_independent})
            target_link_libraries(${host} PRIVATE Qt6::Core)
            # The host is in the top folder, so it starts from the macros of that folder.
            foreach(macro ${top_macros})
                if(NOT macro IN_LIST macros)
                    string(REGEX REPLACE "=.*" "" name ${macro})
                    target_compile_options(${host} PRIVATE -U${name})
                endif()
            endforeach()
            foreach(macro ${macros})
                if(NOT macro IN_LIST top_macros)
                    target_compile_definitions(${host} PRIVATE ${macro})
                endif()
            endforeach()
            target_precompile_headers(${host} PRIVATE ${KWIN_PRECOMPILED_HEADERS})
            list(APPEND families ${host})
        endif()

        # The host only has a C++ precompiled header, which CMake would also give to the C sources.
        foreach(source ${sources})
            if(source MATCHES "\\.c$")
                get_filename_component(source ${source} ABSOLUTE BASE_DIR ${directory})
                set_source_files_properties(${source} TARGET_DIRECTORY ${target} PROPERTIES SKIP_PRECOMPILE_HEADERS ON)
            endif()
        endforeach()
        target_precompile_headers(${target} REUSE_FROM ${host})
    endforeach()

    list(LENGTH families count)
    message(STATUS "Precompiled headers: ${count} families")
endfunction()

file(CONFIGURE OUTPUT ${CMAKE_BINARY_DIR}/kwin_precompiled_headers.cpp CONTENT "")
