set(mockDRM_SRCS
    mock_drm.cpp
    ../../src/wayland/drmlease_v1.cpp
)

include_directories(${Libdrm_INCLUDE_DIRS})

add_library(DrmLeaseServerProtocol OBJECT)
set_property(TARGET DrmLeaseServerProtocol PROPERTY POSITION_INDEPENDENT_CODE ON)
target_link_libraries(DrmLeaseServerProtocol Qt::Core Wayland::Server)
ecm_add_qtwayland_server_protocol_kde(DrmLeaseServerProtocol
    PRIVATE_CODE
    FILES
        ${WaylandProtocols_DATADIR}/staging/drm-lease/drm-lease-v1.xml
)

add_library(LibDrmTest STATIC ${mockDRM_SRCS})
target_sources(LibDrmTest PRIVATE $<TARGET_OBJECTS:DrmLeaseServerProtocol>)
target_link_libraries(LibDrmTest
    Qt::Gui
    Qt::Widgets
    KF6::ConfigCore
    KF6::WindowSystem
    KF6::CoreAddons
    KF6::I18n
    PkgConfig::Libxcvt
    gbm::gbm
    Libdrm::Libdrm
    kwin
)
target_include_directories(LibDrmTest
    PUBLIC
        ../../src
        ../../src/backends/drm/
)

########################################################
# Tests
########################################################
add_executable(testMockDrm mockDrmTest.cpp)
target_link_libraries(testMockDrm LibDrmTest Qt::Test)
add_test(NAME kwin-testMockDrm COMMAND testMockDrm)
ecm_mark_as_test(testMockDrm)
