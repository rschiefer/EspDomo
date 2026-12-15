# Pure-C Z-Wave host stack (also built on the host by test/host/Makefile)
idf_component_register(
    SRCS "src/zw_frame.c" "src/zw_serialapi.c" "src/zw_ctrl.c" "src/zw_node.c"
         "src/zw_interview.c" "src/zw_cc.c" "src/zw_names.c" "src/zw_api.c" "src/zw_nvm.c" "src/zw_rules.c" "src/zw_mqtt.c"
         "src/zw_backup.c" "src/zw_fullbackup.c" "src/zw_entity.c"
         "src/zw_crypto.c" "src/zw_s2.c" "src/zw_secure.c"
    INCLUDE_DIRS "include"
    PRIV_INCLUDE_DIRS "src"
    REQUIRES json hub
    PRIV_REQUIRES heap
)
