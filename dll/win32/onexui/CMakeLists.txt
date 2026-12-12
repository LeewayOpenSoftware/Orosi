# PROJECT:     Orosi onexui.dll resources
# LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
# PURPOSE:     Orosi Forma resources for onexui.dll

add_rc_deps(onexui.rc
    ${CMAKE_CURRENT_SOURCE_DIR}/res/11114.bmp
    ${CMAKE_CURRENT_SOURCE_DIR}/res/11119.bmp
    ${CMAKE_CURRENT_SOURCE_DIR}/res/11120.bmp
    ${CMAKE_CURRENT_SOURCE_DIR}/res/11121.bmp
    ${CMAKE_CURRENT_SOURCE_DIR}/res/11122.bmp
    ${CMAKE_CURRENT_SOURCE_DIR}/res/11123.bmp
    ${CMAKE_CURRENT_SOURCE_DIR}/res/11124.bmp
    ${CMAKE_CURRENT_SOURCE_DIR}/res/11125.bmp
    ${CMAKE_CURRENT_SOURCE_DIR}/res/11126.bmp
    ${CMAKE_CURRENT_SOURCE_DIR}/res/11127.bmp
    ${CMAKE_CURRENT_SOURCE_DIR}/res/11128.bmp
    ${CMAKE_CURRENT_SOURCE_DIR}/res/11129.bmp
    ${CMAKE_CURRENT_SOURCE_DIR}/res/11130.bmp
    ${CMAKE_CURRENT_SOURCE_DIR}/res/11131.bmp
    ${CMAKE_CURRENT_SOURCE_DIR}/res/11132.bmp
    ${CMAKE_CURRENT_SOURCE_DIR}/res/11133.bmp
    ${CMAKE_CURRENT_SOURCE_DIR}/res/11250.jpg
    ${CMAKE_CURRENT_SOURCE_DIR}/res/11251.jpg
    ${CMAKE_CURRENT_SOURCE_DIR}/res/11252.jpg
    ${CMAKE_CURRENT_SOURCE_DIR}/res/11253.jpg
    ${CMAKE_CURRENT_SOURCE_DIR}/res/11254.jpg
    ${CMAKE_CURRENT_SOURCE_DIR}/res/11255.jpg
    ${CMAKE_CURRENT_SOURCE_DIR}/res/11256.jpg
    ${CMAKE_CURRENT_SOURCE_DIR}/res/11257.jpg
    ${CMAKE_CURRENT_SOURCE_DIR}/res/11258.jpg
    ${CMAKE_CURRENT_SOURCE_DIR}/res/11259.jpg
    ${CMAKE_CURRENT_SOURCE_DIR}/res/11260.jpg
    ${CMAKE_CURRENT_SOURCE_DIR}/res/11261.jpg
    ${CMAKE_CURRENT_SOURCE_DIR}/res/11262.jpg)

add_library(onexui MODULE
    onexui.rc)

set_target_properties(onexui PROPERTIES LINKER_LANGUAGE C)
set_module_type(onexui win32dll ENTRYPOINT 0 UNICODE)
add_dependencies(onexui xdk)
add_cd_file(TARGET onexui DESTINATION reactos/system32 FOR all)
