# Share exactly the same Windows image reader and resolver between the
# retail ASI, the native adapters, the launcher and the offline inspector.
set(discovery_root "${CMAKE_CURRENT_LIST_DIR}/..")
add_library(MmlDiscovery STATIC
    "${discovery_root}/host/discovery/image.cpp"
    "${discovery_root}/host/discovery/match.cpp"
    "${discovery_root}/host/discovery/retail.cpp")
target_include_directories(MmlDiscovery PUBLIC "${discovery_root}/host")
target_link_libraries(MmlDiscovery PUBLIC bcrypt)
add_executable(MmlResolve "${discovery_root}/ports/resolve.cpp")
target_include_directories(MmlResolve PRIVATE "${discovery_root}/third_party/json")
target_link_libraries(MmlResolve PRIVATE MmlDiscovery)
if(BUILD_TESTING OR DEFINED MML_OUT)
    add_executable(MmlDiscoveryTest "${discovery_root}/tests/harness/discovery.cpp")
    target_link_libraries(MmlDiscoveryTest PRIVATE MmlDiscovery)
endif()
unset(discovery_root)
