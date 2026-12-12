
add_definitions(
    -DCOM_NO_WINDOWS_H
    -Dstrcasecmp=_stricmp
    -Dstrncasecmp=_strnicmp
)

add_idl_headers(mshtml_iface_headers nsiface.idl mshtml_private_iface.idl)
add_typelib(mshtml_private_iface.idl)
spec2def(mshtml.dll mshtml.spec ADD_IMPORTLIB)

list(APPEND SOURCE
    conpoint.c
    dispex.c
    domexception.c
    editor.c
    htmlanchor.c
    htmlarea.c
    htmlattr.c
    htmlbody.c
    htmlcurstyle.c
    htmldoc.c
    htmlelem.c
    htmlelemcol.c
    htmlevent.c
    htmlform.c
    htmlframe.c
    htmlframeset.c
    htmlgeneric.c
    htmlhead.c
    htmlimg.c
    htmlinput.c
    htmllink.c
    htmllist.c
    htmllocation.c
    htmlnode.c
    htmlobject.c
    htmlscript.c
    htmlselect.c
    htmlstorage.c
    htmlstyle.c
    htmlstyleelem.c
    htmlstylesheet.c
    htmltable.c
    htmltextarea.c
    htmltextelem.c
    htmltextnode.c
    htmlwindow.c
    loadopts.c
    main.c
    mutation.c
    navigate.c
    npplugin.c
    nsembed.c
    nsevents.c
    nsio.c
    nsservice.c
    olecmd.c
    oleobj.c
    omnavigator.c
    persist.c
    pluginhost.c
    protocol.c
    range.c
    script.c
    secmgr.c
    selection.c
    service.c
    svg.c
    task.c
    view.c
    xmlhttprequest.c)

set_source_files_properties(nsembed.c PROPERTIES COMPILE_DEFINITIONS "INSTALL_DATADIR=\"\"")

if(MSVC AND NOT ARCH STREQUAL "arm64")
    add_asm_files(mshtml_asm msvc.S)
endif()

add_arm64ec_x64_source(MSHTML_IFACEWRAP_SOURCE ifacewrap.c)

list(APPEND PCH_SKIP_SOURCE
    ${MSHTML_IFACEWRAP_SOURCE}
    ${CMAKE_CURRENT_BINARY_DIR}/mshtml_stubs.c)

add_library(mshtml MODULE
    ${SOURCE}
    ${mshtml_asm}
    ${PCH_SKIP_SOURCE}
    rsrc.rc
    ${CMAKE_CURRENT_BINARY_DIR}/mshtml.def)

list(APPEND mshtml_rc_deps
    ${CMAKE_CURRENT_BINARY_DIR}/mshtml_private_iface.tlb
    ${CMAKE_CURRENT_SOURCE_DIR}/blank.htm
    ${CMAKE_CURRENT_SOURCE_DIR}/mshtml.inf
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/2033.bmp
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/2034.bmp
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/2035.bmp
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/2502.bmp
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/2503.bmp
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/2505.bmp
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/en-US/ABOUT-COMPAT-ICONS.SVG
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/en-US/ICON-SEARCH.SVG
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/2030.bmp
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/2031.bmp
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/2032.bmp
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/2041.bmp
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/2042.bmp
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/2043.bmp
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/2044.bmp
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/2045.bmp
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/2046.bmp
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/2047.bmp
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/2048.bmp
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/2049.bmp
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/2050.bmp
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/2051.bmp
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/2052.bmp
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/2053.bmp
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4000.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4001.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4002.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4003.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4004.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4005.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4006.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4007.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4008.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4009.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4010.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4011.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4012.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4013.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4014.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4015.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4016.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4017.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4018.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4019.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4020.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4021.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4022.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4023.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4024.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4025.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4026.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4027.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4028.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4029.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4030.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4031.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4032.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4033.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4034.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4035.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4036.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4037.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4038.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4039.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4040.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4041.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4042.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4043.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4044.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4045.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4046.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4047.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4048.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4049.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4050.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4051.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4052.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4053.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4054.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4055.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4056.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4057.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4058.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4059.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4060.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4061.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4062.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4063.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4064.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4065.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4066.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4067.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4068.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4069.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4070.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4071.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4072.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4073.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4074.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4075.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4076.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4077.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4078.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4079.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4080.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4081.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4082.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4083.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4084.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4085.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4086.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4087.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4088.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4089.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4090.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4091.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4092.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4093.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4094.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4095.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4096.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4097.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4098.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4099.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4100.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4101.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4102.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4103.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4104.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4105.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4106.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4107.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4108.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4109.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4110.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4111.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4112.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4113.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4114.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4115.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4116.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4117.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4118.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/4119.png
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/es-MX/ABOUT-COMPAT-ICONS.SVG
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/es-MX/ICON-SEARCH.SVG
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/es-ES/ABOUT-COMPAT-ICONS.SVG
    ${CMAKE_CURRENT_SOURCE_DIR}/res/forma/es-ES/ICON-SEARCH.SVG)

set_source_files_properties(rsrc.rc PROPERTIES OBJECT_DEPENDS "${mshtml_rc_deps}")
set_module_type(mshtml win32dll)
add_idl_reg_scripts(mshtml registry mshtml_classes.idl)
target_link_libraries(mshtml uuid wine wine_dll_canunload strmiids oldnames)
add_delay_importlibs(mshtml wininet inetcomm)
add_importlibs(mshtml urlmon shlwapi shell32 ole32 oleaut32 user32 gdi32 advapi32 msvcrt kernel32 ntdll)
add_dependencies(mshtml mshtml_iface_headers jscript_jsdisp_header stdole2)
add_cd_file(TARGET mshtml DESTINATION reactos/system32 FOR all)
set_wine_module_FIXME(mshtml) # CORE-5743: No CONST_VTABLE
