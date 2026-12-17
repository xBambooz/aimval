find_package(Threads REQUIRED)
add_executable(aimval_loadbot main.cpp)
target_link_libraries(aimval_loadbot PRIVATE av_core av_sim av_net Threads::Threads)
