# Replays the probe's real program skeletons through larpvk::emit::Builder
# (tools/game-probe; docs/reports/m1-emitter-worklist.md §6).
add_executable(larpvk_skeleton_replay replay.cpp)
target_link_libraries(larpvk_skeleton_replay PRIVATE larpvk::emit)
larpvk_warnings(larpvk_skeleton_replay)
