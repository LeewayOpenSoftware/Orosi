# PROJECT:     Orosi qedwipes.dll resources
# LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
# PURPOSE:     Orosi Forma resources for qedwipes.dll

add_rc_deps(qedwipes.rc
    ${CMAKE_CURRENT_SOURCE_DIR}/res/MASK1.jpg
    ${CMAKE_CURRENT_SOURCE_DIR}/res/MASK2.jpg
    ${CMAKE_CURRENT_SOURCE_DIR}/res/MASK21.jpg
    ${CMAKE_CURRENT_SOURCE_DIR}/res/MASK3.jpg
    ${CMAKE_CURRENT_SOURCE_DIR}/res/MASK41.jpg)

add_library(qedwipes MODULE
    qedwipes.rc)

set_target_properties(qedwipes PROPERTIES LINKER_LANGUAGE C)
set_module_type(qedwipes win32dll ENTRYPOINT 0 UNICODE)
add_dependencies(qedwipes xdk)
add_cd_file(TARGET qedwipes DESTINATION reactos/system32 FOR all)
