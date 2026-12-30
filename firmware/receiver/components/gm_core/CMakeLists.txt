# Portable core of receiver and transmitter: no ESP-IDF dependencies, also built by tests/host/Makefile.
idf_component_register(SRCS "gm_proto.c" "gm_jitterbuf.c" "gm_engine.c" "gm_netstat.c" "gm_plc.c" "gm_frame.c" "gm_txq.c" "gm_knob.c" INCLUDE_DIRS "include")
target_compile_options(${COMPONENT_LIB} PRIVATE -O2 -Wall -Wextra -Werror)
