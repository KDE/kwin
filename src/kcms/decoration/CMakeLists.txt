# KI18N Translation Domain for this library
add_definitions(-DTRANSLATION_DOMAIN=\"kcm_kwindecoration\")

add_subdirectory(declarative-plugin)

set(kwindecoration_common_SRCS
    decorationmodel.cpp
    utils.cpp
)
kconfig_add_kcfg_files(kwindecoration_common_SRCS kwindecorationsettings.kcfgc GENERATE_MOC)
add_library(kwindecoration_common STATIC ${kwindecoration_common_SRCS})
set_property(TARGET kwindecoration_common PROPERTY POSITION_INDEPENDENT_CODE ON)
target_link_libraries(kwindecoration_common PUBLIC
    KDecoration3::KDecoration
    KF6::I18n
    KF6::KCMUtils
    Qt::DBus
)

set(kcmkwindecoration_SRCS
    declarative-plugin/buttonsmodel.cpp
    kcm.cpp
)

kcmutils_generate_module_data(
    kcmkwindecoration_SRCS
    MODULE_DATA_HEADER kwindecorationdata.h
    MODULE_DATA_CLASS_NAME KWinDecorationData
    SETTINGS_HEADERS kwindecorationsettings.h
    SETTINGS_CLASSES KWinDecorationSettings
)

kcmutils_add_qml_kcm(kcm_kwindecoration SOURCES ${kcmkwindecoration_SRCS})

target_link_libraries(kcm_kwindecoration PRIVATE
    kwindecoration_common
    KDecoration3::KDecoration
    KF6::I18n
    KF6::KCMUtils
    KF6::KCMUtilsQuick
    Qt::Quick
    Qt::DBus
)

add_executable(kwin-applywindowdecoration kwin-applywindowdecoration.cpp)

target_link_libraries(kwin-applywindowdecoration
    kwindecoration_common
    KDecoration3::KDecoration
    Qt::DBus
    KF6::I18n
    KF6::KCMUtils
)

configure_file(window-decorations.knsrc.cmake ${CMAKE_CURRENT_BINARY_DIR}/window-decorations.knsrc)

install(FILES kwindecorationsettings.kcfg DESTINATION ${KDE_INSTALL_KCFGDIR})
install(FILES ${CMAKE_CURRENT_BINARY_DIR}/window-decorations.knsrc DESTINATION ${KDE_INSTALL_KNSRCDIR})
install(TARGETS kwin-applywindowdecoration DESTINATION ${KDE_INSTALL_LIBEXECDIR})
