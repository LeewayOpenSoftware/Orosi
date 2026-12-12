# PROJECT:     Orosi dataexchange.dll resources
# LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
# PURPOSE:     Orosi Forma resources for dataexchange.dll

add_rc_deps(dataexchange.rc
    ${CMAKE_CURRENT_SOURCE_DIR}/res/1000.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/1001.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/1002.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/1003.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/1004.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/1005.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/1006.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/1007.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/1008.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/1009.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/1010.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/1011.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/1012.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/1013.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/1014.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/1015.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/1016.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/1017.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/1018.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/1019.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/1020.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/1021.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/1022.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/1023.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/1024.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/1025.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/1026.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/1027.png)

add_library(dataexchange MODULE
    dataexchange.rc)

set_target_properties(dataexchange PROPERTIES LINKER_LANGUAGE C)
set_module_type(dataexchange win32dll ENTRYPOINT 0 UNICODE)
add_dependencies(dataexchange xdk)
add_cd_file(TARGET dataexchange DESTINATION reactos/system32 FOR all)
