find_package(SDL3 CONFIG REQUIRED)
find_package(OpenGL REQUIRED)

add_executable(aimval main.cpp draw.cpp)
target_link_libraries(aimval PRIVATE av_sim av_core SDL3::SDL3 OpenGL::GL OpenGL::GLU)

add_custom_target(aimval_linux_data
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${PROJECT_SOURCE_DIR}/data/drills"
        "${CMAKE_CURRENT_BINARY_DIR}/data/drills"
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${PROJECT_SOURCE_DIR}/data/rulesets"
        "${CMAKE_CURRENT_BINARY_DIR}/data/rulesets"
    VERBATIM)
add_dependencies(aimval aimval_linux_data)
foreach(drill arena surge-tracking)
    add_test(NAME linux_${drill} COMMAND aimval --smoke ${drill})
    set_tests_properties(linux_${drill} PROPERTIES TIMEOUT 60
        ENVIRONMENT "SDL_VIDEO_DRIVER=offscreen;LIBGL_ALWAYS_SOFTWARE=1")
endforeach()
