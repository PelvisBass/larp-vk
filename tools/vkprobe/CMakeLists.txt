add_executable(vkprobe vkprobe.cpp)
target_link_libraries(vkprobe PRIVATE larpvk::volk)
