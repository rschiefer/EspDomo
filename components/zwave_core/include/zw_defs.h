/* Z-Wave Serial API function IDs, command class IDs and protocol constants. */
#pragma once

/* ---- Serial API function IDs ---- */
#define FUNC_GET_INIT_DATA            0x02
#define FUNC_APPLICATION_COMMAND      0x04
#define FUNC_GET_CONTROLLER_CAPS      0x05
#define FUNC_GET_SERIAL_API_CAPS      0x07
#define FUNC_SOFT_RESET               0x08
#define FUNC_SERIAL_API_STARTED       0x0A
#define FUNC_SERIAL_API_SETUP         0x0B
#define FUNC_SET_RF_RECEIVE_MODE      0x10
#define FUNC_SEND_DATA                0x13
#define FUNC_GET_VERSION              0x15
#define FUNC_MEMORY_GET_ID            0x20
#define FUNC_NVM_BACKUP_RESTORE       0x2E
#define FUNC_GET_NODE_PROTOCOL_INFO   0x41
#define FUNC_SET_DEFAULT              0x42
#define FUNC_GET_BACKGROUND_RSSI      0x3B
#define FUNC_REQUEST_NEIGHBOR_UPDATE  0x48
#define FUNC_GET_ROUTING_INFO         0x80
#define NEIGHBOR_UPDATE_STARTED       0x21
#define NEIGHBOR_UPDATE_DONE          0x22
#define NEIGHBOR_UPDATE_FAILED        0x23
#define FUNC_APPLICATION_UPDATE       0x49
#define FUNC_ADD_NODE                 0x4A
#define FUNC_REMOVE_NODE              0x4B
#define FUNC_GET_SUC_NODE_ID          0x56
/* GetControllerCapabilities bits */
#define CTRL_CAPS_SECONDARY           0x01
#define CTRL_CAPS_SIS_PRESENT         0x04
#define CTRL_CAPS_SUC                 0x10
#define FUNC_REQUEST_NODE_INFO        0x60
#define FUNC_REMOVE_FAILED_NODE       0x61
#define FUNC_IS_FAILED_NODE           0x62
#define FUNC_BRIDGE_APPLICATION_CMD   0xA8
#define FUNC_GET_LR_NODES             0xDA

/* NVM backup/restore (0x2E) operations and statuses */
#define NVM_OP_OPEN                   0x00
#define NVM_OP_READ                   0x01
#define NVM_OP_WRITE                  0x02
#define NVM_OP_CLOSE                  0x03
#define NVM_STATUS_OK                 0x00
#define NVM_STATUS_EOF                0xFF

/* SerialApiSetup sub-commands */
#define SETUP_GET_SUPPORTED           0x01
#define SETUP_SET_TX_STATUS_REPORT    0x02
#define SETUP_GET_RF_REGION           0x20
#define SETUP_SET_RF_REGION           0x40
#define SETUP_SET_NODE_ID_TYPE        0x80

/* RF regions */
#define RF_REGION_EU                  0x00
#define RF_REGION_US                  0x01
#define RF_REGION_ANZ                 0x02
#define RF_REGION_HK                  0x03
#define RF_REGION_IN                  0x05
#define RF_REGION_IL                  0x06
#define RF_REGION_RU                  0x07
#define RF_REGION_CN                  0x08
#define RF_REGION_US_LR               0x09
#define RF_REGION_EU_LR               0x0B
#define RF_REGION_JP                  0x20
#define RF_REGION_KR                  0x21

/* AddNode / RemoveNode modes and statuses */
#define ADD_NODE_ANY                  0x01
#define ADD_NODE_STOP                 0x05
#define ADD_NODE_OPT_HIGH_POWER       0x80
#define ADD_NODE_OPT_NETWORK_WIDE     0x40
#define ADD_NODE_OPT_LONG_RANGE       0x20 /* SmartStart: include over Z-Wave Long Range */
#define ADD_NODE_SMART_START_DSK      0x08 /* include the SmartStart device with this NWI/auth home id */
#define ADD_NODE_SMART_START_LISTEN   0x09 /* listen for SmartStart requests (no callback) */

#define ADD_STATUS_READY              0x01
#define ADD_STATUS_NODE_FOUND         0x02
#define ADD_STATUS_ADDING_END_NODE    0x03
#define ADD_STATUS_ADDING_CONTROLLER  0x04
#define ADD_STATUS_PROTOCOL_DONE      0x05
#define ADD_STATUS_DONE               0x06
#define ADD_STATUS_FAILED             0x07
#define ADD_STATUS_NOT_PRIMARY        0x23 /* stick may not include (secondary controller) */

#define REMOVE_STATUS_READY           0x01
#define REMOVE_STATUS_NODE_FOUND      0x02
#define REMOVE_STATUS_REMOVING_END    0x03
#define REMOVE_STATUS_REMOVING_CTRL   0x04
#define REMOVE_STATUS_DONE            0x06
#define REMOVE_STATUS_FAILED          0x07
#define REMOVE_STATUS_NOT_PRIMARY     0x23

/* ApplicationUpdate statuses */
#define UPDATE_NODE_INFO_RECEIVED     0x84
#define UPDATE_SMART_START_HOME_ID    0x85 /* a SmartStart device asks to join */
#define UPDATE_SMART_START_NIF        0x86 /* an included SmartStart device powered up */
#define UPDATE_SMART_START_LR_HOME_ID 0x87 /* the same, over Long Range */
#define UPDATE_NODE_INFO_REQ_DONE     0x82
#define UPDATE_NODE_INFO_REQ_FAILED   0x81
#define UPDATE_ROUTING_PENDING        0x80
#define UPDATE_NEW_ID_ASSIGNED        0x40
#define UPDATE_DELETE_DONE            0x20
#define UPDATE_SUC_ID                 0x10

/* RemoveFailedNode callback statuses */
#define FAILED_NODE_OK                0x00
#define FAILED_NODE_REMOVED           0x01
#define FAILED_NODE_NOT_REMOVED       0x02

/* SendData */
#define TX_OPT_ACK                    0x01
#define TX_OPT_LOW_POWER              0x02
#define TX_OPT_AUTO_ROUTE             0x04
#define TX_OPT_NO_ROUTE               0x10
#define TX_OPT_EXPLORE                0x20
#define TX_OPTIONS_DEFAULT            (TX_OPT_ACK | TX_OPT_AUTO_ROUTE | TX_OPT_EXPLORE)

#define TX_STATUS_OK                  0x00
#define TX_STATUS_NO_ACK              0x01
#define TX_STATUS_FAIL                0x02
#define TX_STATUS_NOT_IDLE            0x03
#define TX_STATUS_NO_ROUTE            0x04

#define SEND_DATA_CALLBACK_TIMEOUT_MS 65000

/* ---- Command classes ---- */
#define CC_BASIC                      0x20
#define CC_SWITCH_BINARY              0x25
#define CC_SWITCH_MULTILEVEL          0x26
#define CC_SWITCH_ALL                 0x27
#define CC_SENSOR_BINARY              0x30
#define CC_SENSOR_MULTILEVEL          0x31
#define CC_METER                      0x32
#define CC_SCENE_ACTIVATION           0x2B
#define SCENE_ACTIVATION_SET          0x01
#define CC_COLOR_SWITCH               0x33
#define COLOR_SUPPORTED_GET           0x01
#define COLOR_SUPPORTED_REPORT        0x02
#define COLOR_GET                     0x03
#define COLOR_REPORT                  0x04
#define COLOR_SET                     0x05
#define COLOR_RGB                     0xFF  /* value prop: set red/green/blue at once, 0xRRGGBB */
#define CC_THERMOSTAT_MODE            0x40
#define CC_THERMOSTAT_SETPOINT        0x43
#define CC_THERMOSTAT_OP_STATE        0x42
#define CC_THERMOSTAT_FAN_MODE        0x44
#define CC_THERMOSTAT_FAN_STATE       0x45
#define THERMO_SUPPORTED_GET          0x04  /* Thermostat Mode / Fan Mode Supported Get */
#define THERMO_SUPPORTED_REPORT       0x05
#define THERMO_PROP_SUPPORTED         0xFF  /* value prop: the modes a device supports, bit n = mode n */
#define CC_DOOR_LOCK                  0x62
#define CC_CRC16_ENCAP                0x56
#define CC_ASSOCIATION_GRP_INFO       0x59
#define CC_DEVICE_RESET_LOCALLY       0x5A
#define CC_CENTRAL_SCENE              0x5B
#define CC_ZWAVEPLUS_INFO             0x5E
#define CC_MULTI_CHANNEL              0x60
#define CC_SUPERVISION                0x6C
#define CC_CONFIGURATION              0x70
#define CC_NOTIFICATION               0x71
#define CC_MANUFACTURER_SPECIFIC      0x72
#define CC_POWERLEVEL                 0x73
#define CC_BATTERY                    0x80
#define CC_WAKE_UP                    0x84
#define CC_ASSOCIATION                0x85
#define CC_VERSION                    0x86
#define CC_INDICATOR                  0x87
#define CC_MULTI_CHANNEL_ASSOCIATION  0x8E
#define CC_MULTI_CMD                  0x8F
#define CC_SECURITY                   0x98
#define CC_SECURITY_2                 0x9F
#define CC_TRANSPORT_SERVICE          0x55
#define CC_MARK                       0xEF

/* Common command numbers */
#define CMD_SET                       0x01
#define CMD_GET                       0x02
#define CMD_REPORT                    0x03

#define SENSOR_ML_GET                 0x04
#define SENSOR_ML_REPORT              0x05
#define METER_GET                     0x01
#define METER_REPORT                  0x02
#define NOTIFICATION_GET              0x04
#define NOTIFICATION_REPORT           0x05
#define MANUF_GET                     0x04
#define MANUF_REPORT                  0x05
#define VERSION_GET                   0x11
#define VERSION_REPORT                0x12
#define VERSION_CC_GET                0x13
#define VERSION_CC_REPORT             0x14
#define ZWPLUS_GET                    0x01
#define ZWPLUS_REPORT                 0x02
#define MC_EP_GET                     0x07
#define MC_EP_REPORT                  0x08
#define MC_CAP_GET                    0x09
#define MC_CAP_REPORT                 0x0A
#define MC_CMD_ENCAP                  0x0D
#define WAKEUP_INTERVAL_SET           0x04
#define WAKEUP_INTERVAL_GET           0x05
#define WAKEUP_INTERVAL_REPORT        0x06
#define WAKEUP_NOTIFICATION           0x07
#define WAKEUP_NO_MORE_INFO           0x08
#define WAKEUP_CAPS_GET               0x09
#define WAKEUP_CAPS_REPORT            0x0A
#define ASSOC_SET                     0x01
#define ASSOC_GET                     0x02
#define ASSOC_REPORT                  0x03
#define ASSOC_REMOVE                  0x04
#define ASSOC_GROUPINGS_GET           0x05
#define ASSOC_GROUPINGS_REPORT        0x06
#define AGI_NAME_GET                  0x01
#define AGI_NAME_REPORT               0x02
#define SUPERVISION_GET               0x01
#define SUPERVISION_REPORT            0x02
#define CENTRAL_SCENE_NOTIFICATION    0x03
#define CONFIG_SET                    0x04
#define CONFIG_GET                    0x05
#define CONFIG_REPORT                 0x06
#define DEVICE_RESET_LOCALLY_NOTIF    0x01
#define CRC16_ENCAP                   0x01
#define MULTI_CMD_ENCAP               0x01
