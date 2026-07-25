# OpenMV library
add_library("openmv-lib", "$(OMV_LIB_DIR)")

# Drivers
require("lsm6dsox")
# Sarama: no frozen sdcard — ".frozen" precedes /rom/lib, and the app ships its own
# sdcard.py (AE3 P11/P10 SD power cycling) in the OTA romfs.
freeze ("$(OMV_LIB_DIR)/", "ssd1351.py")
freeze ("$(OMV_LIB_DIR)/", "pca9674a.py")
freeze ("$(OMV_LIB_DIR)/", "vl53l1x.py")
freeze ("$(OMV_LIB_DIR)/", "machine.py")
freeze ("$(OMV_LIB_DIR)/", "display.py")
freeze ("$(OMV_LIB_DIR)/", "sensor.py")

# Bluetooth
require("aioble")

# Networking
require("ssl")
require("ntptime")
require("webrepl")
freeze ("$(OMV_LIB_DIR)/", "rtsp.py")
freeze ("$(OMV_LIB_DIR)/", "mqtt.py")
freeze ("$(OMV_LIB_DIR)/", "requests.py")
require("microdot-lib")

# Utils
require("time")
require("senml")
require("logging")
require("collections-defaultdict")
require("types")
freeze("$(OMV_LIB_DIR)/", "romfs.py")

# Libraries
require("ml", library="openmv-lib")
require("protocol", library="openmv-lib")
include("$(MPY_DIR)/extmod/asyncio")
freeze("$(OMV_LIB_DIR)/", "openamp.py")

# The Sarama collar app is NOT frozen here — it ships in the OTA romfs
# (firmware/ota_firmware/app/) so it can be updated over the air. Freezing it
# would mean a DFU reflash for every app change.

# Boot script.
freeze("$(OMV_LIB_DIR)/alif/$(MCU_CORE)", "_boot.py")
