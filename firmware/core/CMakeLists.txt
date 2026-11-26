# Decision code: plain C++17 without ESP-IDF calls; tests/run_tests.sh builds the same
# sources for the PC.
idf_component_register(SRCS "awdl_frame.cpp" "awdl_sched.cpp" "awdl_sync.cpp" "link_codec.cpp"
                            "link_credit.cpp" "link_msg.cpp" "link_session.cpp" "mdns.cpp"
                       INCLUDE_DIRS ".")
target_compile_options(${COMPONENT_LIB} PRIVATE -std=gnu++17)
