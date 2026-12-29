cmake_minimum_required(VERSION 3.22)
project(re3_gameactivity_host C CXX)

find_package(game-activity REQUIRED CONFIG)

add_library(ndkhost SHARED ../game_activity_host.cpp)
target_compile_features(ndkhost PRIVATE cxx_std_17)
target_compile_options(ndkhost PRIVATE -O2 -fvisibility=hidden)
target_link_options(ndkhost PRIVATE "-Wl,-u,Java_com_google_androidgamesdk_GameActivity_initializeNativeCode")
target_link_libraries(ndkhost PRIVATE game-activity::game-activity_static android log)
set_target_properties(ndkhost PROPERTIES OUTPUT_NAME "ndkhost")
