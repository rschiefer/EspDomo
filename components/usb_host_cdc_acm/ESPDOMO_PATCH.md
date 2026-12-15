# EspDomo patch

A copy of espressif/usb_host_cdc_acm 2.4.1 (Apache-2.0, see LICENSE), used through
`override_path` in main/idf_component.yml. One change: `cdc_acm_host_set_skip_notif()` opens
devices without their notification endpoint, so the USB hub, the Z-Wave stick and the ESP32-C6
radio fit in the ESP32-S3's 8 USB host channels. Search for `s_skip_notif` to see it.

Second change: `cdc_acm_host_close()` logs a failed endpoint halt or interface release instead of
aborting (`ESP_ERROR_CHECK_WITHOUT_ABORT`): closing a busy device must not restart the whole hub.
