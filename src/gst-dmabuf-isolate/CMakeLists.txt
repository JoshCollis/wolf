find_package(PkgConfig REQUIRED)
pkg_check_modules(DMABUF_ISOLATE REQUIRED IMPORTED_TARGET
        gstreamer-1.0 gstreamer-allocators-1.0 gstreamer-video-1.0)

add_library(gstdmabufisolate MODULE gstdmabufisolate.c)
target_link_libraries(gstdmabufisolate PRIVATE PkgConfig::DMABUF_ISOLATE)
set_target_properties(gstdmabufisolate PROPERTIES C_STANDARD 99 C_STANDARD_REQUIRED ON)

include(GNUInstallDirs)
install(TARGETS gstdmabufisolate LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}/gstreamer-1.0
        COMPONENT dmabufisolate)
install(FILES gstdmabufisolate.c dmabuf-isolate.h ACCEPTED-SOURCES.sha256 README.md
        DESTINATION ${CMAKE_INSTALL_DATADIR}/wolf/dmabufisolate COMPONENT dmabufisolate)
