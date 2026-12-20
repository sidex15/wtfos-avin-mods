/* Shared between the avin-guard daemon and the hook in DJI's glasses service. */
#ifndef AVIN_MODS_H
#define AVIN_MODS_H

#define SHARED_STATUS 0xfffc10c0u /* SRAM shared by the RTOS and the service      */
#define AVIN_RUNNING  0x3b        /* offset in SHARED_STATUS: "AV-in is running"  */

/* avin-guard holds an exclusive flock() on this file while detection is frozen. */
#define LOCK_FILE     "/tmp/avin-mods.lock"
#define HOOK_LIB      "libavin_mods.so"

/* How long the hook raises AVIN_RUNNING around a record start/stop command. */
#define PULSE_US      30000

#endif
