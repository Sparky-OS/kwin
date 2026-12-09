set(mockDRM_SRCS
    mock_drm.cpp
    ../../src/backends/drm/drm_abstract_output.cpp
    ../../src/backends/drm/drm_backend.cpp
    ../../src/backends/drm/drm_blob.cpp
    ../../src/backends/drm/drm_buffer.cpp
    ../../src/backends/drm/drm_colorop.cpp
    ../../src/backends/drm/drm_commit.cpp
    ../../src/backends/drm/drm_commit_thread.cpp
    ../../src/backends/drm/drm_connector.cpp
    ../../src/backends/drm/drm_crtc.cpp
    ../../src/backends/drm/drm_egl_backend.cpp
    ../../src/backends/drm/drm_egl_layer.cpp
    ../../src/backends/drm/drm_egl_layer_surface.cpp
    ../../src/backends/drm/drm_gpu.cpp
    ../../src/backends/drm/drm_layer.cpp
    ../../src/backends/drm/drm_logging.cpp
    ../../src/backends/drm/drm_object.cpp
    ../../src/backends/drm/drm_output.cpp
    ../../src/backends/drm/drm_pipeline.cpp
    ../../src/backends/drm/drm_pipeline_legacy.cpp
    ../../src/backends/drm/drm_plane.cpp
    ../../src/backends/drm/drm_property.cpp
    ../../src/backends/drm/drm_qpainter_backend.cpp
    ../../src/backends/drm/drm_qpainter_layer.cpp
    ../../src/backends/drm/drm_virtual_egl_layer.cpp
    ../../src/backends/drm/drm_virtual_output.cpp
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

add_executable(testMockDrmFrameSequential mockFrameSequentialTest.cpp)
target_link_libraries(testMockDrmFrameSequential LibDrmTest Qt::Test)
add_test(NAME kwin-testMockDrmFrameSequential COMMAND testMockDrmFrameSequential)
ecm_mark_as_test(testMockDrmFrameSequential)

add_executable(testMockDrmDisplayPortSequential mockDisplayPortSequentialTest.cpp)
target_link_libraries(testMockDrmDisplayPortSequential LibDrmTest Qt::Test)
add_test(NAME kwin-testMockDrmDisplayPortSequential COMMAND testMockDrmDisplayPortSequential)
ecm_mark_as_test(testMockDrmDisplayPortSequential)

add_executable(testDrmCommitThread drmCommitThreadTest.cpp)
target_link_libraries(testDrmCommitThread LibDrmTest Qt::Test)
add_test(NAME kwin-testDrmCommitThread COMMAND testDrmCommitThread)
ecm_mark_as_test(testDrmCommitThread)

add_executable(testVirtualStereo virtualStereoTest.cpp)
target_link_libraries(testVirtualStereo LibDrmTest Qt::Test)
add_test(NAME kwin-testVirtualStereo COMMAND testVirtualStereo)
ecm_mark_as_test(testVirtualStereo)

add_executable(testStereoPair stereoPairTest.cpp)
target_link_libraries(testStereoPair LibDrmTest Qt::Test)
add_test(NAME kwin-testStereoPair COMMAND testStereoPair)
ecm_mark_as_test(testStereoPair)

add_executable(testMockDrmStereoPair mockStereoPairTest.cpp)
target_link_libraries(testMockDrmStereoPair LibDrmTest Qt::Test)
add_test(NAME kwin-testMockDrmStereoPair COMMAND testMockDrmStereoPair)
ecm_mark_as_test(testMockDrmStereoPair)

add_executable(testMockDrmDepthStructures mockDepthStructuresTest.cpp)
target_link_libraries(testMockDrmDepthStructures LibDrmTest Qt::Test)
add_test(NAME kwin-testMockDrmDepthStructures COMMAND testMockDrmDepthStructures)
ecm_mark_as_test(testMockDrmDepthStructures)

add_executable(testMockDrmGlasses mockGlassesTest.cpp)
target_link_libraries(testMockDrmGlasses LibDrmTest Qt::Test)
add_test(NAME kwin-testMockDrmGlasses COMMAND testMockDrmGlasses)
ecm_mark_as_test(testMockDrmGlasses)

add_executable(testMockDrmColourProfile mockColourProfileTest.cpp)
target_link_libraries(testMockDrmColourProfile LibDrmTest Qt::Test)
add_test(NAME kwin-testMockDrmColourProfile COMMAND testMockDrmColourProfile)
ecm_mark_as_test(testMockDrmColourProfile)

add_executable(testMockDrmEyeOrder mockEyeOrderTest.cpp)
target_link_libraries(testMockDrmEyeOrder LibDrmTest Qt::Test)
add_test(NAME kwin-testMockDrmEyeOrder COMMAND testMockDrmEyeOrder)
ecm_mark_as_test(testMockDrmEyeOrder)

add_executable(testFrameSequential frameSequentialTest.cpp)
target_link_libraries(testFrameSequential LibDrmTest Qt::Test)
add_test(NAME kwin-testFrameSequential COMMAND testFrameSequential)
ecm_mark_as_test(testFrameSequential)
