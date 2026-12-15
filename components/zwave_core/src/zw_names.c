#include <ctype.h>
#include <stdio.h>
#include <string.h>

#include "zw_internal.h"

const char *zw_ctrl_state_str(zw_ctrl_state_t s)
{
    switch (s) {
    case ZW_CTRL_DISCONNECTED: return "disconnected";
    case ZW_CTRL_STARTING: return "starting";
    case ZW_CTRL_READY: return "ready";
    case ZW_CTRL_FAILED: return "failed";
    }
    return "?";
}

const char *zw_node_state_str(zw_node_state_t s)
{
    switch (s) {
    case ZW_NODE_NEW: return "new";
    case ZW_NODE_INTERVIEWING: return "interviewing";
    case ZW_NODE_READY: return "ready";
    }
    return "?";
}

const char *zw_node_status_str(zw_node_status_t s)
{
    switch (s) {
    case ZW_STATUS_UNKNOWN: return "unknown";
    case ZW_STATUS_ALIVE: return "alive";
    case ZW_STATUS_ASLEEP: return "asleep";
    case ZW_STATUS_AWAKE: return "awake";
    case ZW_STATUS_DEAD: return "dead";
    }
    return "?";
}

const char *zw_incl_state_str(zw_incl_state_t s)
{
    switch (s) {
    case ZW_INCL_IDLE: return "idle";
    case ZW_INCL_INCLUDING: return "including";
    case ZW_INCL_ADDING: return "adding";
    case ZW_INCL_EXCLUDING: return "excluding";
    case ZW_INCL_STOPPING: return "stopping";
    }
    return "?";
}

const char *zw_incl_result_str(zw_incl_result_t r)
{
    switch (r) {
    case ZW_INCL_RES_NONE: return "";
    case ZW_INCL_RES_ADDED: return "added";
    case ZW_INCL_RES_REMOVED: return "removed";
    case ZW_INCL_RES_STOPPED: return "stopped";
    case ZW_INCL_RES_TIMEOUT: return "timeout";
    case ZW_INCL_RES_FAILED: return "failed";
    case ZW_INCL_RES_NOT_PRIMARY: return "not_primary";
    }
    return "?";
}

const char *zw_cc_name(uint8_t cc)
{
    switch (cc) {
    case 0x00: return "No Operation";
    case CC_BASIC: return "Basic";
    case CC_SWITCH_BINARY: return "Binary Switch";
    case CC_SWITCH_MULTILEVEL: return "Multilevel Switch";
    case CC_SWITCH_ALL: return "All Switch";
    case CC_SENSOR_BINARY: return "Binary Sensor";
    case CC_SENSOR_MULTILEVEL: return "Multilevel Sensor";
    case CC_METER: return "Meter";
    case CC_THERMOSTAT_MODE: return "Thermostat Mode";
    case CC_THERMOSTAT_SETPOINT: return "Thermostat Setpoint";
    case CC_THERMOSTAT_OP_STATE: return "Thermostat Operating State";
    case CC_DOOR_LOCK: return "Door Lock";
    case CC_TRANSPORT_SERVICE: return "Transport Service";
    case CC_CRC16_ENCAP: return "CRC-16 Encapsulation";
    case CC_ASSOCIATION_GRP_INFO: return "Association Group Info";
    case CC_DEVICE_RESET_LOCALLY: return "Device Reset Locally";
    case CC_CENTRAL_SCENE: return "Central Scene";
    case CC_ZWAVEPLUS_INFO: return "Z-Wave Plus Info";
    case CC_MULTI_CHANNEL: return "Multi Channel";
    case CC_SUPERVISION: return "Supervision";
    case CC_CONFIGURATION: return "Configuration";
    case CC_NOTIFICATION: return "Notification";
    case CC_MANUFACTURER_SPECIFIC: return "Manufacturer Specific";
    case CC_POWERLEVEL: return "Powerlevel";
    case 0x7A: return "Firmware Update";
    case CC_BATTERY: return "Battery";
    case CC_WAKE_UP: return "Wake Up";
    case CC_ASSOCIATION: return "Association";
    case CC_VERSION: return "Version";
    case CC_INDICATOR: return "Indicator";
    case CC_MULTI_CHANNEL_ASSOCIATION: return "Multi Channel Association";
    case CC_MULTI_CMD: return "Multi Command";
    case CC_SECURITY: return "Security S0";
    case CC_SECURITY_2: return "Security S2";
    case 0x22: return "Application Status";
    case 0x2B: return "Scene Activation";
    case 0x2C: return "Scene Actuator Conf";
    case 0x33: return "Color Switch";
    case 0x44: return "Thermostat Fan Mode";
    case 0x45: return "Thermostat Fan State";
    case 0x4C: return "Door Lock Logging";
    case 0x63: return "User Code";
    case 0x66: return "Barrier Operator";
    case 0x6F: return "Entry Control";
    case 0x75: return "Protection";
    case 0x76: return "Lock";
    case 0x77: return "Node Naming";
    case 0x79: return "Sound Switch";
    case 0x81: return "Clock";
    case 0x8A: return "Time";
    case 0x8B: return "Time Parameters";
    case 0x9B: return "Association Command Configuration";
    case 0x9C: return "Alarm Sensor";
    default: return "Unknown";
    }
}

const char *zw_region_str(uint8_t r)
{
    switch (r) {
    case RF_REGION_EU: return "Europe";
    case RF_REGION_US: return "USA";
    case RF_REGION_ANZ: return "Australia/NZ";
    case RF_REGION_HK: return "Hong Kong";
    case RF_REGION_IN: return "India";
    case RF_REGION_IL: return "Israel";
    case RF_REGION_RU: return "Russia";
    case RF_REGION_CN: return "China";
    case RF_REGION_US_LR: return "USA (Long Range)";
    case RF_REGION_EU_LR: return "Europe (Long Range)";
    case RF_REGION_JP: return "Japan";
    case RF_REGION_KR: return "Korea";
    case 0xFF: return "unknown";
    default: return "other";
    }
}

const char *zw_manufacturer_name(uint16_t id)
{
    switch (id) {
    case 0x0000: return "Silicon Labs";
    case 0x0002: return "Danfoss";
    case 0x000C: return "HomeSeer";
    case 0x001A: return "Eaton";
    case 0x001D: return "Leviton";
    case 0x0039: return "Honeywell";
    case 0x003B: return "Schlage";
    case 0x0060: return "Everspring";
    case 0x0063: return "GE / Jasco";
    case 0x0086: return "Aeotec";
    case 0x0090: return "Kwikset";
    case 0x0098: return "Radio Thermostat";
    case 0x0109: return "Vision Security";
    case 0x010F: return "Fibaro";
    case 0x0129: return "Yale";
    case 0x014A: return "Ecolink";
    case 0x014F: return "GoControl / Linear";
    case 0x0154: return "Popp";
    case 0x0159: return "Qubino";
    case 0x027A: return "Zooz";
    case 0x0312: return "Minoston";
    case 0x031E: return "Inovelli";
    case 0x0346: return "Ring";
    case 0x0371: return "Aeotec";
    default: return NULL;
    }
}

/* Product names for a few devices, NULL when not known. Aeotec (Aeon Labs) Gen5 devices use
 * the ZW catalogue number as their product id, so ZW089 is product id 89 (0x0059). */
const char *zw_product_name(uint16_t manufacturer_id, uint16_t product_id, char *buf, size_t len)
{
    if (manufacturer_id != 0x0086 || !product_id || product_id > 999) return NULL;
    static const struct { uint16_t id; const char *name; } aeotec[] = {
        {80, "Siren Gen5"},
        {89, "Recessed Door Sensor Gen5"},
        {100, "MultiSensor 6"},
    };
    const char *name = NULL;
    for (size_t i = 0; i < sizeof(aeotec) / sizeof(aeotec[0]); i++)
        if (aeotec[i].id == product_id) name = aeotec[i].name;
    if (name) snprintf(buf, len, "%s (ZW%03u)", name, product_id);
    else snprintf(buf, len, "ZW%03u", product_id);
    return buf;
}

bool zw_tz_valid(const char *tz)
{
    if (!tz) return false;
    const char *p = tz;
    size_t n = 0;
    /* std name: 3..10 letters, or <...> (newlib reads at most 10 characters) */
    if (*p == '<') {
        for (p++; *p && *p != '>'; p++, n++) {
            if (!isalnum((unsigned char)*p) && *p != '+' && *p != '-') return false;
        }
        if (*p++ != '>') return false;
    } else {
        while (isalpha((unsigned char)*p)) p++, n++;
    }
    if (n < 3 || n > 10) return false;
    /* then the offset is required */
    if (*p == '+' || *p == '-') p++;
    if (!isdigit((unsigned char)*p)) return false;
    /* rest: offsets, DST name and rules (M3.5.0/3) */
    for (; *p; p++) {
        if (!isalnum((unsigned char)*p) && !strchr("<>+-:,./", *p)) return false;
    }
    return true;
}
