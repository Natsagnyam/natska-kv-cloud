cmake_minimum_required(VERSION 3.22)
project(natska_kv_cloud LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
add_compile_options(-O3 -Wall -Wextra -Werror -march=native)

add_library(kv_core
  src/storage/wal.cpp
  src/storage/memtable.cpp
  src/storage/compactor.cpp
  src/net/raft_stub.cpp
)
target_include_directories(kv_core PUBLIC include)

add_executable(kv_node src/main.cpp)
target_link_libraries(kv_node PRIVATE kv_core pthread)

add_executable(kv_bug_tests tests/bug_fixes_test.cpp)
target_link_libraries(kv_bug_tests PRIVATE kv_core pthread)
enable_testing()
add_test(NAME kv_bug_tests COMMAND kv_bug_tests)

enable_testing()
add_executable(wal_replay_test tests/wal_replay_test.cpp)
target_compile_features(wal_replay_test PRIVATE cxx_std_20)
target_compile_options(wal_replay_test PRIVATE -Wall -Wextra -Werror)
add_test(NAME wal_replay_test COMMAND wal_replay_test)

add_executable(wal_gc_test tests/wal_gc_test.cpp)
target_compile_features(wal_gc_test PRIVATE cxx_std_20)
target_compile_options(wal_gc_test PRIVATE -Wall -Wextra -Werror)
add_test(NAME wal_gc_test COMMAND wal_gc_test)

add_executable(sstable_hdd_sim_test tests/sstable_hdd_sim_test.cpp)
target_compile_features(sstable_hdd_sim_test PRIVATE cxx_std_20)
target_compile_options(sstable_hdd_sim_test PRIVATE -Wall -Wextra -Werror)
add_test(NAME sstable_hdd_sim_test COMMAND sstable_hdd_sim_test)

add_executable(sharded_worker_gc_test tests/sharded_worker_gc_test.cpp)
target_compile_features(sharded_worker_gc_test PRIVATE cxx_std_20)
target_compile_options(sharded_worker_gc_test PRIVATE -Wall -Wextra -Werror -pthread)
target_link_libraries(sharded_worker_gc_test PRIVATE pthread)
add_test(NAME sharded_worker_gc_test COMMAND sharded_worker_gc_test)

add_executable(cache_concurrency_test tests/cache_concurrency_test.cpp)
target_compile_features(cache_concurrency_test PRIVATE cxx_std_20)
target_compile_options(cache_concurrency_test PRIVATE -Wall -Wextra -Werror -pthread)
target_link_libraries(cache_concurrency_test PRIVATE pthread)
add_test(NAME cache_concurrency_test COMMAND cache_concurrency_test)

add_executable(durability_recovery_test tests/durability_recovery_test.cpp)
target_compile_features(durability_recovery_test PRIVATE cxx_std_20)
target_compile_options(durability_recovery_test PRIVATE -Wall -Wextra -Werror)
add_test(NAME durability_recovery_test COMMAND durability_recovery_test)

add_executable(storage_physics_tail_test tests/storage_physics_tail_test.cpp)
target_compile_features(storage_physics_tail_test PRIVATE cxx_std_20)
target_compile_options(storage_physics_tail_test PRIVATE -Wall -Wextra -Werror)
add_test(NAME storage_physics_tail_test COMMAND storage_physics_tail_test)

add_executable(systems_diagnostics_test tests/systems_diagnostics_test.cpp)
target_compile_features(systems_diagnostics_test PRIVATE cxx_std_20)
target_compile_options(systems_diagnostics_test PRIVATE -Wall -Wextra -Werror)
add_test(NAME systems_diagnostics_test COMMAND systems_diagnostics_test)

add_executable(resurrection_gc_test tests/resurrection_gc_test.cpp)
target_compile_features(resurrection_gc_test PRIVATE cxx_std_20)
target_compile_options(resurrection_gc_test PRIVATE -Wall -Wextra -Werror)
add_test(NAME resurrection_gc_test COMMAND resurrection_gc_test)

add_executable(torn_extent_storm_test tests/torn_extent_storm_test.cpp)
target_compile_features(torn_extent_storm_test PRIVATE cxx_std_20)
target_compile_options(torn_extent_storm_test PRIVATE -Wall -Wextra -Werror)
add_test(NAME torn_extent_storm_test COMMAND torn_extent_storm_test)

add_executable(noisy_neighbor_shard_test tests/noisy_neighbor_shard_test.cpp)
target_compile_features(noisy_neighbor_shard_test PRIVATE cxx_std_20)
target_compile_options(noisy_neighbor_shard_test PRIVATE -Wall -Wextra -Werror -pthread)
target_link_libraries(noisy_neighbor_shard_test PRIVATE pthread)
add_test(NAME noisy_neighbor_shard_test COMMAND noisy_neighbor_shard_test)

add_executable(abi_drift_guard_test tests/abi_drift_guard_test.cpp)
target_compile_features(abi_drift_guard_test PRIVATE cxx_std_20)
target_compile_options(abi_drift_guard_test PRIVATE -Wall -Wextra -Werror)
add_test(NAME abi_drift_guard_test COMMAND abi_drift_guard_test)
