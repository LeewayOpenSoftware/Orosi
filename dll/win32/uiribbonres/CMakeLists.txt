# PROJECT:     Orosi uiribbonres.dll resources
# LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
# PURPOSE:     Orosi Forma resources for uiribbonres.dll

add_rc_deps(uiribbonres.rc
    ${CMAKE_CURRENT_SOURCE_DIR}/res/1450.bmp
    ${CMAKE_CURRENT_SOURCE_DIR}/res/1451.bmp
    ${CMAKE_CURRENT_SOURCE_DIR}/res/1452.bmp
    ${CMAKE_CURRENT_SOURCE_DIR}/res/1453.bmp
    ${CMAKE_CURRENT_SOURCE_DIR}/res/1454.bmp
    ${CMAKE_CURRENT_SOURCE_DIR}/res/1455.bmp
    ${CMAKE_CURRENT_SOURCE_DIR}/res/1456.bmp
    ${CMAKE_CURRENT_SOURCE_DIR}/res/1537.bmp
    ${CMAKE_CURRENT_SOURCE_DIR}/res/1538.bmp
    ${CMAKE_CURRENT_SOURCE_DIR}/res/1540.bmp
    ${CMAKE_CURRENT_SOURCE_DIR}/res/1541.bmp
    ${CMAKE_CURRENT_SOURCE_DIR}/res/1542.bmp
    ${CMAKE_CURRENT_SOURCE_DIR}/res/1543.bmp
    ${CMAKE_CURRENT_SOURCE_DIR}/res/1630.bmp
    ${CMAKE_CURRENT_SOURCE_DIR}/res/1631.bmp
    ${CMAKE_CURRENT_SOURCE_DIR}/res/1632.bmp
    ${CMAKE_CURRENT_SOURCE_DIR}/res/1633.bmp
    ${CMAKE_CURRENT_SOURCE_DIR}/res/1634.bmp
    ${CMAKE_CURRENT_SOURCE_DIR}/res/1635.bmp
    ${CMAKE_CURRENT_SOURCE_DIR}/res/1636.bmp
    ${CMAKE_CURRENT_SOURCE_DIR}/res/6004.bmp
    ${CMAKE_CURRENT_SOURCE_DIR}/res/6000.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/6001.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/6002.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/6003.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/6005.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/6007.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/6008.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/6009.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/6010.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/6011.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/6012.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/6013.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/6014.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/6015.png)

add_library(uiribbonres MODULE
    uiribbonres.rc)

set_target_properties(uiribbonres PROPERTIES LINKER_LANGUAGE C)
set_module_type(uiribbonres win32dll ENTRYPOINT 0 UNICODE)
add_dependencies(uiribbonres xdk)
add_cd_file(TARGET uiribbonres DESTINATION reactos/system32 FOR all)
