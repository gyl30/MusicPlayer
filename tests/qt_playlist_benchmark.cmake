# 用 -DCMAKE_PROJECT_MusicPlayer_INCLUDE=/绝对路径/qt_playlist_benchmark.cmake 启用。
function(add_playlist_benchmark)
    add_executable(qt_playlist_benchmark tests/qt_playlist_benchmark.cpp)
    target_link_libraries(qt_playlist_benchmark PRIVATE musicplayer_core)
    target_include_directories(qt_playlist_benchmark PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
endfunction()
cmake_language(DEFER CALL add_playlist_benchmark)
