# PROJECT:     Orosi spwizimg.dll resources
# LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
# PURPOSE:     Orosi Forma resources for spwizimg.dll

add_rc_deps(spwizimg.rc
    ${CMAKE_CURRENT_SOURCE_DIR}/res/405.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/406.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/407.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/408.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/409.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/411.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/412.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/413.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/414.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/415.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/416.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/417.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/418.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/501.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/502.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/504.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/505.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/506.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/507.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/509.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/510.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/511.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/512.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/513.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/514.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/515.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/516.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/517.png)

add_library(spwizimg MODULE
    spwizimg.rc)

set_target_properties(spwizimg PROPERTIES LINKER_LANGUAGE C)
set_module_type(spwizimg win32dll ENTRYPOINT 0 UNICODE)
add_dependencies(spwizimg xdk)
add_cd_file(TARGET spwizimg DESTINATION reactos/system32 FOR all)
