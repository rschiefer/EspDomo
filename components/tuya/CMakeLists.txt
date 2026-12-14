idf_component_register(SRCS "src/tuya_proto.c" "src/tuya_aes.c" "src/tuya_model.c"
                       INCLUDE_DIRS "include"
                       REQUIRES hub json)
