/*
 * Copyright (c) 2009-2026 Vadim Mikhailov
 * Distributed under the GNU General Public License version 2.
 */

#ifndef UHUBCTL_H
#define UHUBCTL_H

#ifdef __cplusplus
extern "C" {
#endif

typedef struct uhubctl_hub_info {
    const char *location;
    const char *description;
    int port_count; /* Number of ports reported by the hub. */
    const char *parent_location; /* Immediate upstream hub, or NULL for a root hub. */
    int parent_port; /* 1-based port on the parent, or 0 for a root hub. */
} uhubctl_hub_info;

typedef void (*uhubctl_hub_callback)(void *userdata, const uhubctl_hub_info *hub);

/*
 * Call callback for each accessible hub with per-port power switching.
 * USB 2/3 companions are listed separately under their own locations.
 * The parent location can refer to a hub that is absent from the list.
 * The hub info and its strings are valid for the duration of the callback.
 *
 * Return 0 on success, including an empty list, or a negative libusb
 * error code. If discovery encounters an error and finds no compatible
 * hubs, return the first discovery error. callback must be non-NULL.
 */
int uhubctl_list_hubs(void *userdata, uhubctl_hub_callback callback);

typedef enum uhubctl_port_power {
    UHUBCTL_PORT_POWER_OFF = 0,
    UHUBCTL_PORT_POWER_ON = 1,
} uhubctl_port_power;

typedef struct uhubctl_port_status {
    uhubctl_port_power power;
    int connected; /* 1 when a USB connection is detected, otherwise 0. */
} uhubctl_port_status;

typedef struct uhubctl_port_info {
    uhubctl_port_status status;
    char device_description[512]; /* Empty if no attached device was identified. */
} uhubctl_port_info;

/*
 * Use the hub location printed by uhubctl (e.g. "1-2.3") and a port number
 * from 1 to 14. These calls require a hub with per-port power switching.
 * Errors are negative libusb error codes. Coordinate calls that can write
 * to the same physical port, including calls through either companion.
 */

/*
 * Read power at the named hub. Return 0 on success and write the state
 * to power, which must be non-NULL. On error, leave *power unchanged.
 */
int uhubctl_get_port_power(const char *location, int port, uhubctl_port_power *power);

/*
 * Read power and connection state at the named hub in one request.
 * Return 0 on success and write to status, which must be non-NULL.
 * On error, leave *status unchanged.
 */
int uhubctl_get_port_status(const char *location, int port, uhubctl_port_status *status);

/*
 * Read port status and, when available, the attached device's description.
 * Return 0 on success and write to info, which must be non-NULL.
 * On error, leave *info unchanged.
 */
int uhubctl_get_port_info(const char *location, int port, uhubctl_port_info *info);

typedef struct uhubctl_port_result {
    int result; /* 0 on success or a negative libusb error. */
    uhubctl_port_info info; /* Valid when result is 0. */
} uhubctl_port_result;

typedef void (*uhubctl_hub_ports_callback)(void *userdata, const uhubctl_hub_info *hub,
                                          const uhubctl_port_result *ports);

/*
 * List hubs and read their ports using a single USB discovery pass.
 * Each callback receives hub->port_count results in port order, starting
 * with port 1. The records and strings are valid during the callback.
 * A failed port read is reported in its result field.
 * Return 0 on success or a negative libusb error. callback must be non-NULL.
 */
int uhubctl_list_hubs_with_ports(void *userdata, uhubctl_hub_ports_callback callback);

/*
 * Set power to UHUBCTL_PORT_POWER_OFF or UHUBCTL_PORT_POWER_ON.
 * Apply the change to the matched USB 2/3 companion if the port exists
 * there. Return 0 on success.
 */
int uhubctl_set_port_power(const char *location, int port, uhubctl_port_power power);

/*
 * Turn power off, wait delay_ms (nonnegative), then turn power on.
 * Apply both changes to the matched companion as for set_port_power.
 * If powering off fails partway, still attempt to power on. Return 0 on
 * success or the first error encountered.
 */
int uhubctl_cycle_port_power(const char *location, int port, int delay_ms);

#ifdef __cplusplus
}
#endif

#endif /* UHUBCTL_H */
