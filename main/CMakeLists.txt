# CONFIGURE_DEPENDS 只在生成器模式有意义，且 IDF 的 component_get_requirements 以
# script 模式包含本文件，那里 GLOB 不允许该关键字
if(CMAKE_SCRIPT_MODE_FILE)
  set(ups_glob_opts "")
else()
  set(ups_glob_opts CONFIGURE_DEPENDS)
endif()
file(GLOB_RECURSE ups_sources ${ups_glob_opts} "${CMAKE_CURRENT_LIST_DIR}/*.cpp" "${CMAKE_CURRENT_LIST_DIR}/*.c")
set(ups_dirs ".")
foreach(src IN LISTS ups_sources)
    get_filename_component(dir "${src}" DIRECTORY)
    list(APPEND ups_dirs "${dir}")
endforeach()
list(REMOVE_DUPLICATES ups_dirs)
idf_component_register(SRCS ${ups_sources} INCLUDE_DIRS ${ups_dirs})
set(ui "${CMAKE_CURRENT_LIST_DIR}/../ui")
add_custom_command(OUTPUT "${CMAKE_CURRENT_LIST_DIR}/http/ui_assets.h"
    COMMAND "${PYTHON}" "${ui}/build.py"
    DEPENDS "${ui}/build.py" "${ui}/index.html" "${ui}/app.js" "${ui}/app.css" VERBATIM)
add_custom_target(ups_ui DEPENDS "${CMAKE_CURRENT_LIST_DIR}/http/ui_assets.h")
add_dependencies(${COMPONENT_LIB} ups_ui)
