idf_component_register(SRCS "src/hub_registry.c" "src/hub_auto.c" "src/hub_group.c" "src/hub_history.c" "src/hub_notify.c" "src/hub_sun.c" "src/hub_helper.c" "src/hub_scene.c" "src/hub_alarm.c" "src/hub_mqtt.c" "src/hub_stats.c" "src/hub_watch.c"
                       INCLUDE_DIRS "include"
                       REQUIRES json heap)
