/*
 * Copyright (c) 2009-2026 Vadim Mikhailov
 *
 * Utility to turn USB port power on/off
 * for USB hubs that support per-port power switching.
 *
 * This file can be distributed under the terms and conditions of the
 * GNU General Public License version 2.
 *
 */

#define _XOPEN_SOURCE 600

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#ifndef UHUBCTL_LIBRARY
#include <getopt.h>
#endif
#include <limits.h>
#include <errno.h>
#include <ctype.h>
#include <fcntl.h>

#if defined(_WIN32)
#include <windows.h>
#include <io.h>
#include <process.h>
#define strcasecmp _stricmp
#define strncasecmp _strnicmp
#else
#include <unistd.h>
#endif

#include <libusb.h>

#ifdef UHUBCTL_LIBRARY
#include "uhubctl.h"
#endif

/* LIBUSBX_API_VERSION was first defined in libusb 1.0.13
  and renamed to LIBUSB_API_VERSION since libusb 1.0.16 */
#if defined(LIBUSBX_API_VERSION) && !defined(LIBUSB_API_VERSION)
#define LIBUSB_API_VERSION LIBUSBX_API_VERSION
#endif

/* FreeBSD's libusb does not define LIBUSB_DT_SUPERSPEED_HUB */
#if !defined(LIBUSB_DT_SUPERSPEED_HUB)
#define LIBUSB_DT_SUPERSPEED_HUB 0x2a
#endif

#if !defined(LIBUSB_API_VERSION)
#error "libusb-1.0 is required!"
#endif

#if _POSIX_C_SOURCE >= 199309L
#include <time.h>   /* for nanosleep */
#endif


/* cross-platform sleep function */

static void sleep_ms(int milliseconds)
{
    if (milliseconds <= 0)
        return;
#if defined(_WIN32)
    Sleep(milliseconds);
#elif _POSIX_C_SOURCE >= 199309L
    struct timespec ts;
    ts.tv_sec = milliseconds / 1000;
    ts.tv_nsec = (milliseconds % 1000) * 1000000;
    while (nanosleep(&ts, &ts) < 0 && errno == EINTR) {
    }
#else
    sleep(milliseconds / 1000);
    usleep((milliseconds % 1000) * 1000);
#endif
}

/* Max number of hub ports supported */
#define MAX_HUB_PORTS            14
#define ALL_HUB_PORTS            ((1 << MAX_HUB_PORTS) - 1) /* bitmask */

#define USB_CTRL_GET_TIMEOUT     5000

#define USB_PORT_FEAT_POWER      (1 << 3)

#define POWER_KEEP               (-1)
#define POWER_OFF                0
#define POWER_ON                 1
#define POWER_CYCLE              2
#define POWER_TOGGLE             3
#define POWER_FLASH              4

#define MAX_HUB_CHAIN            8  /* Per USB 3.0 spec max hub chain is 7 */
#define HUB_LOCATION_SIZE        (4 + 4 * MAX_HUB_CHAIN)

/* Partially borrowed from linux/usb/ch11.h */

#pragma pack(push,1)
struct usb_hub_descriptor {
    unsigned char bDescLength;
    unsigned char bDescriptorType;
    unsigned char bNbrPorts;
    unsigned char wHubCharacteristics[2];
    unsigned char bPwrOn2PwrGood;
    unsigned char bHubContrCurrent;
    unsigned char data[1]; /* use 1 to avoid zero-sized array warning */
};
#pragma pack(pop)

/*
 * Hub Status and Hub Change results
 * See USB 2.0 spec Table 11-19 and Table 11-20
 */
#pragma pack(push,1)
struct usb_port_status {
    int16_t wPortStatus;
    int16_t wPortChange;
};
#pragma pack(pop)

/*
 * wPortStatus bit field
 * See USB 2.0 spec Table 11-21
 */
#define USB_PORT_STAT_CONNECTION        0x0001
#define USB_PORT_STAT_ENABLE            0x0002
#define USB_PORT_STAT_SUSPEND           0x0004
#define USB_PORT_STAT_OVERCURRENT       0x0008
#define USB_PORT_STAT_RESET             0x0010
#define USB_PORT_STAT_L1                0x0020
/* bits 6 to 7 are reserved */
#define USB_PORT_STAT_POWER             0x0100
#define USB_PORT_STAT_LOW_SPEED         0x0200
#define USB_PORT_STAT_HIGH_SPEED        0x0400
#define USB_PORT_STAT_TEST              0x0800
#define USB_PORT_STAT_INDICATOR         0x1000
/* bits 13 to 15 are reserved */


#define USB_SS_BCD                      0x0300
/*
 * Additions to wPortStatus bit field from USB 3.0
 * See USB 3.0 spec Table 10-10
 */
#define USB_PORT_STAT_LINK_STATE        0x01e0
#define USB_SS_PORT_STAT_POWER          0x0200
#define USB_SS_PORT_STAT_SPEED          0x1c00
#define USB_PORT_STAT_SPEED_5GBPS       0x0000
/* Valid only if port is enabled */
/* Bits that are the same from USB 2.0 */
#define USB_SS_PORT_STAT_MASK (USB_PORT_STAT_CONNECTION  | \
                               USB_PORT_STAT_ENABLE      | \
                               USB_PORT_STAT_OVERCURRENT | \
                               USB_PORT_STAT_RESET)

/*
 * Definitions for PORT_LINK_STATE values
 * (bits 5-8) in wPortStatus
 */
#define USB_SS_PORT_LS_U0               0x0000
#define USB_SS_PORT_LS_U1               0x0020
#define USB_SS_PORT_LS_U2               0x0040
#define USB_SS_PORT_LS_U3               0x0060
#define USB_SS_PORT_LS_SS_DISABLED      0x0080
#define USB_SS_PORT_LS_RX_DETECT        0x00a0
#define USB_SS_PORT_LS_SS_INACTIVE      0x00c0
#define USB_SS_PORT_LS_POLLING          0x00e0
#define USB_SS_PORT_LS_RECOVERY         0x0100
#define USB_SS_PORT_LS_HOT_RESET        0x0120
#define USB_SS_PORT_LS_COMP_MOD         0x0140
#define USB_SS_PORT_LS_LOOPBACK         0x0160


/*
 * wHubCharacteristics (masks)
 * See USB 2.0 spec Table 11-13, offset 3
 */
#define HUB_CHAR_LPSM           0x0003 /* Logical Power Switching Mode mask */
#define HUB_CHAR_COMMON_LPSM    0x0000 /* All ports at once power switching */
#define HUB_CHAR_INDV_PORT_LPSM 0x0001 /* Per-port power switching */
#define HUB_CHAR_NO_LPSM        0x0002 /* No power switching */

#define HUB_CHAR_COMPOUND       0x0004 /* hub is part of a compound device */

#define HUB_CHAR_OCPM           0x0018 /* Over-Current Protection Mode mask */
#define HUB_CHAR_COMMON_OCPM    0x0000 /* All ports at once over-current protection */
#define HUB_CHAR_INDV_PORT_OCPM 0x0008 /* Per-port over-current protection */
#define HUB_CHAR_NO_OCPM        0x0010 /* No over-current protection support */

#define HUB_CHAR_TTTT           0x0060 /* TT Think Time mask */
#define HUB_CHAR_PORTIND        0x0080 /* per-port indicators (LEDs) */

struct descriptor_strings {
    char vendor[64];
    char product[64];
    char serial[64];
    char description[512];
};

struct hub_info {
    struct libusb_device *dev;
    int bcd_usb;
    int super_speed; /* 1 if super speed hub, and 0 otherwise */
    int nports;
    int lpsm; /* logical power switching mode */
    int actionable; /* true if this hub is subject to action */
    char container_id[33]; /* container ID as hex string */
    char vendor[16];
    char location[HUB_LOCATION_SIZE];
    uint8_t bus;
    uint8_t port_numbers[MAX_HUB_CHAIN];
    int pn_len; /* length of port numbers */
    struct descriptor_strings ds;
};

#define MAX_HUBS 128

struct scan_state {
    libusb_context *usb;
    libusb_device **usb_devs;
    struct hub_info hubs[MAX_HUBS];
    int hub_count;
    int target_error;
    int cli;

    char opt_vendor[16];
    char opt_search[64];
    char opt_searchhub[64];
    char opt_location[HUB_LOCATION_SIZE];
    int opt_level;
    int opt_ports;
    int opt_repeat;
    int opt_wait;
    int opt_exact;
    int opt_force;
    int opt_nodesc;
    int opt_nosysfs;

    int is_rpi_4b;
    int is_rpi_5;
};

#ifndef UHUBCTL_LIBRARY
static const char short_options[] =
    "l:L:n:a:p:d:r:w:s:H:hvefRN"
#if defined(__linux__)
    "S"
#if (LIBUSB_API_VERSION >= 0x01000107) /* 1.0.23 */
    "y:"
#endif
#endif
;

static const struct option long_options[] = {
    { "location", required_argument, NULL, 'l' },
    { "vendor",   required_argument, NULL, 'n' },
    { "search",   required_argument, NULL, 's' },
    { "searchhub",required_argument, NULL, 'H' },
    { "level",    required_argument, NULL, 'L' },
    { "ports",    required_argument, NULL, 'p' },
    { "action",   required_argument, NULL, 'a' },
    { "delay",    required_argument, NULL, 'd' },
    { "repeat",   required_argument, NULL, 'r' },
    { "wait",     required_argument, NULL, 'w' },
    { "exact",    no_argument,       NULL, 'e' },
    { "force",    no_argument,       NULL, 'f' },
    { "nodesc",   no_argument,       NULL, 'N' },
#if defined(__linux__)
    { "nosysfs",  no_argument,       NULL, 'S' },
#if (LIBUSB_API_VERSION >= 0x01000107)
    { "sysdev",   required_argument, NULL, 'y' },
#endif
#endif
    { "reset",    no_argument,       NULL, 'R' },
    { "version",  no_argument,       NULL, 'v' },
    { "help",     no_argument,       NULL, 'h' },
    { 0,          0,                 NULL, 0   },
};


static int print_usage(const struct scan_state *state, double opt_delay)
{
    printf(
        "uhubctl: utility to control USB port power for smart hubs.\n"
        "Usage: uhubctl [options]\n"
        "Without options, show status for all smart hubs.\n"
        "\n"
        "Options [defaults in brackets]:\n"
        "--action,   -a - action to off/on/cycle/toggle/flash (0/1/2/3/4) for affected ports.\n"
        "--ports,    -p - ports to operate on    [all hub ports].\n"
        "--location, -l - limit hub by location  [all smart hubs].\n"
        "--level     -L - limit hub by location level (e.g. a-b.c is level 3).\n"
        "--vendor,   -n - limit hub by vendor id [%s] (partial ok).\n"
        "--searchhub,-H - limit hub by description.\n"
        "--search,   -s - limit hub by attached device description.\n"
        "--delay,    -d - delay for cycle/flash action [%g sec].\n"
        "--repeat,   -r - repeat power off count [%d] (some devices need it to turn off).\n"
        "--exact,    -e - exact location (no USB3 duality handling).\n"
        "--force,    -f - force operation even on unsupported hubs.\n"
        "--nodesc,   -N - do not query device description (helpful for unresponsive devices).\n"
#if defined(__linux__)
        "--nosysfs,  -S - do not use the Linux sysfs port disable interface.\n"
#if (LIBUSB_API_VERSION >= 0x01000107)
        "--sysdev,   -y - open system device node instead of scanning.\n"
#endif
#endif
        "--reset,    -R - reset hub after each power-on action, causing all devices to reassociate.\n"
        "--wait,     -w - wait before repeat power off [%d ms].\n"
        "--version,  -v - print program version.\n"
        "--help,     -h - print this text.\n"
        "\n"
        "Send bugs and requests to: https://github.com/mvp/uhubctl\n"
        "version: %s\n",
        strlen(state->opt_vendor) ? state->opt_vendor : "any",
        opt_delay,
        state->opt_repeat,
        state->opt_wait,
        PROGRAM_VERSION
    );
    return 0;
}


#endif

/* trim trailing spaces from a string */

static char* rtrim(char* str)
{
    int i;
    for (i = strlen(str)-1; i>=0 && isspace(str[i]); i--) {
        str[i] = 0;
    }
    return str;
}

#ifndef UHUBCTL_LIBRARY
/*
 * Convert port list into bitmap.
 * Following port list specifications are equivalent:
 *   1,3,4,5,11,12,13
 *   1,3-5,11-13
 * Returns: bitmap of specified ports, max port is MAX_HUB_PORTS.
 */

static int ports2bitmap(char* const portlist)
{
    int ports = 0;
    char* position = portlist;
    char* comma;
    char* dash;
    int len;
    int i;
    while (position) {
        char buf[8] = {0};
        comma = strchr(position, ',');
        len = sizeof(buf) - 1;
        if (comma) {
            if (len > comma - position)
                len = comma - position;
            strncpy(buf, position, len);
            position = comma + 1;
        } else {
            strncpy(buf, position, len);
            position = NULL;
        }
        /* Check if we have port range, e.g.: a-b */
        int a=0, b=0;
        a = atoi(buf);
        dash = strchr(buf, '-');
        if (dash) {
            b = atoi(dash+1);
        } else {
            b = a;
        }
        if (a > b) {
            fprintf(stderr, "Bad port spec %d-%d, first port must be less than last\n", a, b);
            exit(1);
        }
        if (a <= 0 || a > MAX_HUB_PORTS || b <= 0 || b > MAX_HUB_PORTS) {
            fprintf(stderr, "Bad port spec %d-%d, port numbers must be from 1 to %d\n", a, b, MAX_HUB_PORTS);
            exit(1);
        }
        for (i=a; i<=b; i++) {
            ports |= (1 << (i-1));
        }
    }
    return ports;
}

#endif

/*
 * Get model of the computer we are currently running on.
 * On success return 0 and fill model string (null terminated).
 * If model is not known or error occurred returns -1.
 *
 * Currently this can only return successfully on Linux,
 * but in the future we may need it on other operating systems too.
 */

static int get_computer_model(char *model, int len)
{
    int fd = open("/sys/firmware/devicetree/base/model", O_RDONLY);
    if (fd >= 0) {
        int bytes_read = read(fd, model, len-1);
        close(fd);
        if (bytes_read < 0) {
            return -1;
        }
        model[bytes_read] = 0;
    } else {
        // devicetree is not available, try parsing /proc/cpuinfo instead.
        // most Raspberry Pi have /proc/cpuinfo about 1KB, so 4KB buffer should be plenty:
        char buffer[4096] = {0}; // fill buffer with all zeros
        fd = open("/proc/cpuinfo", O_RDONLY);
        if (fd < 0) {
            return -1;
        }
        int bytes_read = read(fd, buffer, sizeof(buffer)-1);
        close(fd);
        if (bytes_read < 0) {
            return -1;
        }
        buffer[bytes_read] = 0;
        char* model_start = strstr(buffer, "Model\t\t: ");
        if (model_start == NULL) {
            return -1;
        }
        char* model_name = model_start + 9;
        char* newline_pos = strchr(model_name, '\n');
        if (newline_pos != NULL) {
            *newline_pos = 0;
        }
        strncpy(model, model_name, len);
        model[len-1] = 0;
    }
    return 0;
}

/*
 * Check if we are running on given computer model using substring match.
 * Returns 1 if yes and 0 otherwise.
 */

static int check_computer_model(const char *target)
{
    char model[256] = "";
    if (get_computer_model(model, sizeof(model)) == 0) {
        if (strstr(model, target) != NULL) {
            return 1;
        }
    }
    return 0;
}


/*
 * Compatibility wrapper around libusb_get_port_numbers()
 */

static int get_port_numbers(libusb_context *usb, libusb_device *dev, uint8_t *buf, uint8_t bufsize)
{
    int pcount;
#if (LIBUSB_API_VERSION >= 0x01000102)
    /*
     * libusb_get_port_path is deprecated since libusb v1.0.16,
     * therefore use libusb_get_port_numbers when supported
     */
    (void)usb;
    pcount = libusb_get_port_numbers(dev, buf, bufsize);
#else
    pcount = libusb_get_port_path(usb, dev, buf, bufsize);
#endif
    return pcount;
}

static void format_hub_location(char location[HUB_LOCATION_SIZE], uint8_t bus,
                                const uint8_t *ports, int port_count)
{
    size_t len = snprintf(location, HUB_LOCATION_SIZE, "%d", bus);
    for (int i = 0; i < port_count; i++) {
        len += snprintf(location + len, HUB_LOCATION_SIZE - len,
                        "%c%d", i == 0 ? '-' : '.', ports[i]);
    }
}

/*
 * get USB hub properties.
 * most hub_info fields are filled, except for description.
 * returns 0 for success and error code for failure.
 */

static int get_hub_info(const struct scan_state *state, libusb_device *dev, struct hub_info *info)
{
    int rc = 0;
    int len = 0;
    struct libusb_device_handle *devh = NULL;
    unsigned char buf[LIBUSB_DT_HUB_NONVAR_SIZE + 2 + 3] = {0};
    struct usb_hub_descriptor *uhd = (struct usb_hub_descriptor *)buf;
    int minlen = LIBUSB_DT_HUB_NONVAR_SIZE + 2;

    /* Find the location before opening the hub so access errors can be attributed to it. */
    info->bus = libusb_get_bus_number(dev);
    info->pn_len = get_port_numbers(state->usb, dev, info->port_numbers, sizeof(info->port_numbers));
    if (info->pn_len < 0)
        return info->pn_len;
    format_hub_location(info->location, info->bus, info->port_numbers, info->pn_len);

    struct libusb_device_descriptor desc;
    rc = libusb_get_device_descriptor(dev, &desc);
    if (rc)
        return rc;
    if (desc.bDeviceClass != LIBUSB_CLASS_HUB)
        return LIBUSB_ERROR_INVALID_PARAM;
    int bcd_usb = desc.bcdUSB;
    int desc_type = bcd_usb >= USB_SS_BCD ? LIBUSB_DT_SUPERSPEED_HUB
                                          : LIBUSB_DT_HUB;
    rc = libusb_open(dev, &devh);
    if (rc == 0) {
        len = libusb_control_transfer(devh,
            LIBUSB_ENDPOINT_IN | LIBUSB_REQUEST_TYPE_CLASS
                               | LIBUSB_RECIPIENT_DEVICE, /* hub status */
            LIBUSB_REQUEST_GET_DESCRIPTOR,
            desc_type << 8,
            0,
            buf, sizeof(buf),
            USB_CTRL_GET_TIMEOUT
        );

        if (len >= minlen) {
            info->dev     = dev;
            info->bcd_usb = bcd_usb;
            info->super_speed = (bcd_usb >= USB_SS_BCD);
            info->nports  = uhd->bNbrPorts;
            snprintf(
                info->vendor, sizeof(info->vendor),
                "%04x:%04x",
                desc.idVendor,
                desc.idProduct
            );

            /* Get container_id: */
            memset(info->container_id, 0, sizeof(info->container_id));
            struct libusb_bos_descriptor *bos;
            rc = libusb_get_bos_descriptor(devh, &bos);
            if (rc == 0) {
                int cap;
#ifdef __FreeBSD__
                for (cap=0; cap < bos->bNumDeviceCapabilities; cap++) {
#else
                for (cap=0; cap < bos->bNumDeviceCaps; cap++) {
#endif
                    if (bos->dev_capability[cap]->bDevCapabilityType == LIBUSB_BT_CONTAINER_ID) {
                        struct libusb_container_id_descriptor *container_id;
                        rc = libusb_get_container_id_descriptor(state->usb, bos->dev_capability[cap], &container_id);
                        if (rc == 0) {
                            int i;
                            for (i=0; i<16; i++) {
                                sprintf(info->container_id+i*2, "%02x", container_id->ContainerID[i]);
                            }
                            info->container_id[i*2] = 0;
                            libusb_free_container_id_descriptor(container_id);
                        }
                    }
                }
                libusb_free_bos_descriptor(bos);

                /* Raspberry Pi 4B hack for USB3 root hub: */
                if (state->is_rpi_4b &&
                    strlen(info->container_id)==0 &&
                    strcasecmp(info->vendor, "1d6b:0003")==0 &&
                    info->pn_len==0 &&
                    info->nports==4 &&
                    bcd_usb==USB_SS_BCD)
                {
                    strcpy(info->container_id, "5cf3ee30d5074925b001802d79434c30");
                }
            }

            /* Logical Power Switching Mode */
            int lpsm = uhd->wHubCharacteristics[0] & HUB_CHAR_LPSM;
            if (lpsm == HUB_CHAR_COMMON_LPSM && info->nports == 1) {
                /* For 1 port hubs, ganged power switching is the same as per-port: */
                lpsm = HUB_CHAR_INDV_PORT_LPSM;
            }
            /* Raspberry Pi 4B reports inconsistent descriptors, override: */
            if (state->is_rpi_4b && lpsm == HUB_CHAR_COMMON_LPSM && strcasecmp(info->vendor, "2109:3431")==0) {
                lpsm = HUB_CHAR_INDV_PORT_LPSM;
            }
            info->lpsm = lpsm;

            /* Raspberry Pi 5 hack */
            if (state->is_rpi_5 &&
                strlen(info->container_id)==0 &&
                info->lpsm==HUB_CHAR_INDV_PORT_LPSM &&
                info->pn_len==0)
            {
                /* USB2 */
                if (strcasecmp(info->vendor, "1d6b:0002")==0 &&
                    info->nports==2 &&
                    !info->super_speed)
                {
                    strcpy(info->container_id, "Raspberry Pi 5 Fake Container Id");
                }
                /* USB3 */
                if (strcasecmp(info->vendor, "1d6b:0003")==0 &&
                    info->nports==1 &&
                    info->super_speed)
                {
                    strcpy(info->container_id, "Raspberry Pi 5 Fake Container Id");
                }
            }
            rc = 0;
        } else {
            rc = len < 0 ? len : LIBUSB_ERROR_IO;
        }
        libusb_close(devh);
    }
    return rc;
}


/*
 * Assuming that devh is opened device handle for USB hub,
 * return state for given hub port.
 * In case of error, returns a negative libusb error code.
 */

static int get_port_status(struct libusb_device_handle *devh, int port)
{
    int rc;
    struct usb_port_status ust;
    if (devh == NULL)
        return LIBUSB_ERROR_INVALID_PARAM;

    rc = libusb_control_transfer(devh,
        LIBUSB_ENDPOINT_IN | LIBUSB_REQUEST_TYPE_CLASS
                           | LIBUSB_RECIPIENT_OTHER, /* port status */
        LIBUSB_REQUEST_GET_STATUS, 0,
        port, (unsigned char*)&ust, sizeof(ust),
        USB_CTRL_GET_TIMEOUT
    );

    if (rc < 0) {
        return rc;
    }
    if (rc != sizeof(ust))
        return LIBUSB_ERROR_IO;
    return libusb_le16_to_cpu(ust.wPortStatus);
}

static int port_is_powered(const struct hub_info *hub, int status)
{
    int mask = hub->super_speed ? USB_SS_PORT_STAT_POWER : USB_PORT_STAT_POWER;
    return (status & mask) != 0;
}


#if defined(__linux__)
/*
 * Try to use the Linux sysfs interface to power a port off/on.
 * Returns 0 on success.
 */

static int set_port_status_linux(const struct scan_state *state, libusb_device_handle *devh,
                                 const struct hub_info *hub, int port, int on)
{
    int configuration = 0;
    char disable_path[PATH_MAX];

    int rc = libusb_get_configuration(devh, &configuration);
    if (rc < 0) {
        return rc;
    }

    /*
     * The "disable" sysfs interface is available only starting with kernel version 6.0.
     * For earlier kernel versions the open() call will fail and we fall back to using libusb.
     */
    if (hub->pn_len == 0) {
      snprintf(disable_path, PATH_MAX,
          "/sys/bus/usb/devices/%s-0:%d.0/usb%s-port%i/disable",
          hub->location, configuration, hub->location, port
      );
    } else {
      snprintf(disable_path, PATH_MAX,
          "/sys/bus/usb/devices/%s:%d.0/%s-port%i/disable",
          hub->location, configuration, hub->location, port
      );
    }

    int disable_fd = open(disable_path, O_WRONLY);
    int error = errno;
    if (disable_fd >= 0) {
        rc = write(disable_fd, on ? "0" : "1", 1);
        error = rc < 0 ? errno : EIO;
        close(disable_fd);
        if (rc == 1)
            return 0;
    }

    /* ENOENT is expected on kernels without the sysfs disable interface. */
    if (state->cli && error != ENOENT) {
        fprintf(stderr,
            "Failed to set port status by writing to %s (%s).\n"
            "Follow https://git.io/JIB2Z to make sure that udev is set up correctly.\n"
            "Falling back to libusb based port control.\n"
            "Use -S to skip trying the sysfs interface and printing this message.\n",
            disable_path, strerror(error)
        );
    }

    return -1;
}
#endif


/*
 * Use a control transfer via libusb to turn a port off/on.
 * Returns >= 0 on success.
 */

static int set_port_status_libusb(const struct scan_state *state,
                                 libusb_device_handle *devh, int port, int on)
{
    int rc = 0;
    int request = on ? LIBUSB_REQUEST_SET_FEATURE
                     : LIBUSB_REQUEST_CLEAR_FEATURE;
    int repeat = on ? 1 : state->opt_repeat;

    while (repeat-- > 0) {
        rc = libusb_control_transfer(devh,
            LIBUSB_REQUEST_TYPE_CLASS | LIBUSB_RECIPIENT_OTHER,
            request, USB_PORT_FEAT_POWER,
            port, NULL, 0, USB_CTRL_GET_TIMEOUT
        );
        if (state->cli && rc < 0) {
            perror("Failed to control port power!\n");
        }
        if (repeat > 0) {
            sleep_ms(state->opt_wait);
        }
    }

    return rc;
}


/*
 * Try different methods to power a port off/on.
 * Return >= 0 on success.
 */

static int set_port_status(const struct scan_state *state, libusb_device_handle *devh,
                           const struct hub_info *hub, int port, int on)
{
#if defined(__linux__)
    if (!state->opt_nosysfs) {
        if (set_port_status_linux(state, devh, hub, port, on) == 0) {
            return 0;
        }
    }
#else
    (void)hub;
#endif

    return set_port_status_libusb(state, devh, port, on);
}


/*
 * Get USB device descriptor strings and summary description.
 *
 * Summary will use following format:
 *
 *    "<vid:pid> <vendor> <product> <serial>, <USB x.yz, N ports>"
 *
 * vid:pid will be always present, but vendor, product or serial
 * may be skipped if they are empty or not enough permissions to read them.
 * <USB x.yz, N ports> will be present only for USB hubs.
 *
 * Returns 0 for success and error code for failure.
 * In case of failure return buffer is not altered.
 */

static int get_device_description(const struct scan_state *state, libusb_device *dev,
                                  struct descriptor_strings *ds)
{
    int rc;
    int id_vendor  = 0;
    int id_product = 0;
    char hub_specific[64] = "";
    struct libusb_device_descriptor desc;
    struct libusb_device_handle *devh = NULL;
    rc = libusb_get_device_descriptor(dev, &desc);
    if (rc)
        return rc;
    memset(ds, 0, sizeof(*ds));
    id_vendor  = desc.idVendor;
    id_product = desc.idProduct;
    rc = libusb_open(dev, &devh);
    if (rc == 0) {
        if (!state->opt_nodesc) {
            if (desc.iManufacturer) {
                rc = libusb_get_string_descriptor_ascii(devh,
                    desc.iManufacturer, (unsigned char*)ds->vendor, sizeof(ds->vendor));
                rtrim(ds->vendor);
            }
            if (rc >= 0 && desc.iProduct) {
                rc = libusb_get_string_descriptor_ascii(devh,
                    desc.iProduct, (unsigned char*)ds->product, sizeof(ds->product));
                rtrim(ds->product);
            }
            if (rc >= 0 && desc.iSerialNumber) {
                rc = libusb_get_string_descriptor_ascii(devh,
                    desc.iSerialNumber, (unsigned char*)ds->serial, sizeof(ds->serial));
                rtrim(ds->serial);
            }
        }
        if (desc.bDeviceClass == LIBUSB_CLASS_HUB) {
            struct hub_info info;
            memset(&info, 0, sizeof(info));
            rc = get_hub_info(state, dev, &info);
            if (rc == 0) {
                const char * lpsm_type;
                if (info.lpsm == HUB_CHAR_INDV_PORT_LPSM) {
                    lpsm_type = "ppps";
                } else if (info.lpsm == HUB_CHAR_COMMON_LPSM) {
                    lpsm_type = "ganged";
                } else {
                    lpsm_type = "nops";
                }
                snprintf(hub_specific, sizeof(hub_specific), ", USB %x.%02x, %d ports, %s",
                   info.bcd_usb >> 8, info.bcd_usb & 0xFF, info.nports, lpsm_type);
            }
        }
        libusb_close(devh);
    }
    snprintf(ds->description, sizeof(ds->description),
        "%04x:%04x%s%s%s%s%s%s%s",
        id_vendor, id_product,
        ds->vendor[0]  ? " " : "", ds->vendor,
        ds->product[0] ? " " : "", ds->product,
        ds->serial[0]  ? " " : "", ds->serial,
        hub_specific
    );
    return 0;
}

static void get_port_device_description(const struct scan_state *state, const struct hub_info *hub,
                                        int port, struct descriptor_strings *ds)
{
    for (int i = 0; state->usb_devs[i]; i++) {
        libusb_device *dev = state->usb_devs[i];
        if (libusb_get_bus_number(dev) != hub->bus)
            continue;

        uint8_t path[MAX_HUB_CHAIN];
        int depth = get_port_numbers(state->usb, dev, path, sizeof(path));
        if (depth == hub->pn_len + 1 && path[depth - 1] == port &&
            memcmp(hub->port_numbers, path, hub->pn_len) == 0 &&
            get_device_description(state, dev, ds) == 0)
            return;
    }
}


#ifndef UHUBCTL_LIBRARY
/*
 * show status for hub ports
 * portmask is bitmap of ports to display
 * if portmask is 0, show all ports
 */

static int print_port_status(const struct scan_state *state, struct hub_info *hub, int portmask)
{
    int port_status;
    struct libusb_device_handle * devh = NULL;
    int rc = 0;
    struct libusb_device *dev = hub->dev;
    rc = libusb_open(dev, &devh);
    if (rc == 0) {
        int port;
        for (port = 1; port <= hub->nports; port++) {
            if (portmask > 0 && (portmask & (1 << (port-1))) == 0) continue;

            port_status = get_port_status(devh, port);
            if (port_status < 0) {
                fprintf(stderr,
                    "cannot read port %d status (%d)\n", port, port_status);
                break;
            }

            printf("  Port %d: %04x", port, port_status);

            if (!hub->super_speed) {
                if (port_status == 0) {
                    printf(" off");
                } else {
                    if (port_status & USB_PORT_STAT_POWER)        printf(" power");
                    if (port_status & USB_PORT_STAT_INDICATOR)    printf(" indicator");
                    if (port_status & USB_PORT_STAT_TEST)         printf(" test");
                    if (port_status & USB_PORT_STAT_HIGH_SPEED)   printf(" highspeed");
                    if (port_status & USB_PORT_STAT_LOW_SPEED)    printf(" lowspeed");
                    if (port_status & USB_PORT_STAT_SUSPEND)      printf(" suspend");
                }
            } else {
                if (!(port_status & USB_SS_PORT_STAT_POWER)) {
                    printf(" off");
                } else {
                    int link_state = port_status & USB_PORT_STAT_LINK_STATE;
                    if (port_status & USB_SS_PORT_STAT_POWER)     printf(" power");
                    if ((port_status & USB_SS_PORT_STAT_SPEED)
                         == USB_PORT_STAT_SPEED_5GBPS)
                    {
                        printf(" 5gbps");
                    }
                    if (link_state == USB_SS_PORT_LS_U0)          printf(" U0");
                    if (link_state == USB_SS_PORT_LS_U1)          printf(" U1");
                    if (link_state == USB_SS_PORT_LS_U2)          printf(" U2");
                    if (link_state == USB_SS_PORT_LS_U3)          printf(" U3");
                    if (link_state == USB_SS_PORT_LS_SS_DISABLED) printf(" SS.Disabled");
                    if (link_state == USB_SS_PORT_LS_RX_DETECT)   printf(" Rx.Detect");
                    if (link_state == USB_SS_PORT_LS_SS_INACTIVE) printf(" SS.Inactive");
                    if (link_state == USB_SS_PORT_LS_POLLING)     printf(" Polling");
                    if (link_state == USB_SS_PORT_LS_RECOVERY)    printf(" Recovery");
                    if (link_state == USB_SS_PORT_LS_HOT_RESET)   printf(" HotReset");
                    if (link_state == USB_SS_PORT_LS_COMP_MOD)    printf(" Compliance");
                    if (link_state == USB_SS_PORT_LS_LOOPBACK)    printf(" Loopback");
                }
            }
            if (port_status & USB_PORT_STAT_RESET)       printf(" reset");
            if (port_status & USB_PORT_STAT_OVERCURRENT) printf(" oc");
            if (port_status & USB_PORT_STAT_ENABLE)      printf(" enable");
            if (port_status & USB_PORT_STAT_CONNECTION)  printf(" connect");

            if (port_status & USB_PORT_STAT_CONNECTION) {
                struct descriptor_strings ds = {0};
                get_port_device_description(state, hub, port, &ds);
                printf(" [%s]", ds.description);
            }

            printf("\n");
        }
        libusb_close(devh);
    }
    return 0;
}


#endif

/*
 *  Find all USB hubs and fill hubs[] array.
 *  Set actionable to 1 on all hubs that we are going to operate on
 *  (this applies possible constraints like location or vendor).
 *  Returns count of found actionable physical hubs
 *  (USB3 hubs are counted once despite having USB2 dual partner).
 *  In case of error returns negative error code.
 */

static int usb_find_hubs(struct scan_state *state)
{
    struct libusb_device *dev;
    struct hub_info *hubs = state->hubs;
    int scan_error = 0;
    int rc = 0;
    int i = 0;
    int j = 0;
    state->is_rpi_4b = check_computer_model("Raspberry Pi 4 Model B");
    state->is_rpi_5  = check_computer_model("Raspberry Pi 5");

    while ((dev = state->usb_devs[i++]) != NULL) {
        struct libusb_device_descriptor desc;
        rc = libusb_get_device_descriptor(dev, &desc);
        /* only scan for hubs: */
        if (rc == 0 && desc.bDeviceClass != LIBUSB_CLASS_HUB)
            continue;
        struct hub_info info;
        memset(&info, 0, sizeof(info));
        rc = get_hub_info(state, dev, &info);
        int target = !state->cli && strcmp(state->opt_location, info.location) == 0;
        if (rc) {
            if (target)
                state->target_error = rc;
            if (scan_error == 0)
                scan_error = rc;
            continue;
        }
        if (info.lpsm != HUB_CHAR_INDV_PORT_LPSM && !state->opt_force) {
            if (target)
                state->target_error = LIBUSB_ERROR_NOT_SUPPORTED;
            continue;
        }
        get_device_description(state, dev, &info.ds);
        info.actionable = 1;
        if (strlen(state->opt_search) > 0) {
            /* Search by attached device description */
            info.actionable = 0;
            struct libusb_device * udev;
            int k = 0;
            while ((udev = state->usb_devs[k++]) != NULL) {
                uint8_t dev_pn[MAX_HUB_CHAIN];
                uint8_t dev_bus = libusb_get_bus_number(udev);
                /* only match devices on the same bus: */
                if (dev_bus != info.bus) continue;
                int dev_plen = get_port_numbers(state->usb, udev, dev_pn, sizeof(dev_pn));
                if ((dev_plen == info.pn_len + 1) &&
                    (memcmp(info.port_numbers, dev_pn, info.pn_len) == 0))
                {
                    struct descriptor_strings ds;
                    memset(&ds, 0, sizeof(ds));
                    rc = get_device_description(state, udev, &ds);
                    if (rc != 0)
                        break;
                    if (strstr(ds.description, state->opt_search)) {
                        info.actionable = 1;
                        state->opt_ports &= 1 << (dev_pn[dev_plen-1] - 1);
                        break;
                    }
                }
            }
        }
        if (strlen(state->opt_searchhub) > 0) {
            /* Search by hub description */
            if (strstr(info.ds.description, state->opt_searchhub) == NULL) {
                info.actionable = 0;
            }
        }
        if (strlen(state->opt_location) > 0) {
            if (strcasecmp(state->opt_location, info.location)) {
                info.actionable = 0;
            }
        }
        if (state->opt_level > 0) {
            if (state->opt_level != info.pn_len + 1) {
                info.actionable = 0;
            }
        }
        if (strlen(state->opt_vendor) > 0) {
            if (strncasecmp(state->opt_vendor, info.vendor, strlen(state->opt_vendor))) {
                info.actionable = 0;
            }
        }
        if (state->hub_count == MAX_HUBS) {
            if (!state->cli)
                return LIBUSB_ERROR_OVERFLOW;
            fprintf(stderr, "Too many hubs!");
            break;
        }
        hubs[state->hub_count++] = info;
    }
    if (!state->opt_exact) {
        /* Handle USB2/3 duality: */
        for (i=0; i<state->hub_count; i++) {
            /* Check only actionable hubs: */
            if (hubs[i].actionable != 1)
                continue;
            /* Must have non empty container ID: */
            if (strlen(hubs[i].container_id) == 0)
                continue;
            int best_match = -1;
            int best_score = -1;
            for (j=0; j<state->hub_count; j++) {
                if (i==j)
                    continue;

                /* Find hub which is USB2/3 dual to the hub above */

                /* Hub and its dual must be different types: one USB2, another USB3: */
                if (hubs[i].super_speed == hubs[j].super_speed)
                    continue;

                /* Must have non empty container ID: */
                if (strlen(hubs[j].container_id) == 0)
                    continue;

                /* Per USB 3.0 spec chapter 11.2, container IDs must match: */
                if (strcmp(hubs[i].container_id, hubs[j].container_id) != 0)
                    continue;

                /* At this point, it should be enough to claim a match.
                 * However, some devices use hardcoded non-unique container ID.
                 * We should do few more checks below if multiple such devices are present.
                 */

                /* Hubs should have the same number of ports */
                if (hubs[i].nports != hubs[j].nports) {
                    /* Except for some weird hubs like Apple mini-dock (has 2 usb2 + 1 usb3 ports) */
                    if (hubs[i].nports + hubs[j].nports > 3) {
                        continue;
                    }
                }

                /* If serial numbers are both present, they must match: */
                if ((strlen(hubs[i].ds.serial) > 0 && strlen(hubs[j].ds.serial) > 0) &&
                    strcmp(hubs[i].ds.serial, hubs[j].ds.serial) != 0)
                {
                    continue;
                }

                /* We have first possible candidate, but need to keep looking for better one */

                if (best_score < 1) {
                    best_score = 1;
                    best_match = j;
                }

                /* Checks for various levels of USB2 vs USB3 path similarity... */

                uint8_t* p1 = hubs[i].port_numbers;
                uint8_t* p2 = hubs[j].port_numbers;
                int l1 = hubs[i].pn_len;
                int l2 = hubs[j].pn_len;
                int s1 = hubs[i].super_speed;
                int s2 = hubs[j].super_speed;

                /* Check if port path is the same after removing top level (needed for M1 Macs): */
                if (l1 >= 1 && l1 == l2 && memcmp(p1 + 1, p2 + 1, l1 - 1)==0) {
                    if (best_score < 2) {
                        best_score = 2;
                        best_match = j;
                    }
                }

                /* Raspberry Pi 4B hack (USB2 hub is one level deeper than USB3): */
                if (state->is_rpi_4b && l1 + s1 == l2 + s2 && l1 >= s2 && memcmp(p1 + s2, p2 + s1, l1 - s2)==0) {
                    if (best_score < 3) {
                        best_score = 3;
                        best_match = j;
                    }
                }
                /* Check if port path is exactly the same: */
                if (l1 == l2 && memcmp(p1, p2, l1)==0) {
                    if (best_score < 4) {
                        best_score = 4;
                        best_match = j;
                    }
                    /* Give even higher priority if `usb2bus + 1 == usb3bus` (Linux specific): */
                    if (hubs[i].bus - s1 == hubs[j].bus - s2) {
                        if (best_score < 5) {
                            best_score = 5;
                            best_match = j;
                        }
                    }
                }
            }
            if (best_match >= 0) {
                if (!hubs[best_match].actionable) {
                    /* Use 2 to signify that this is derived dual device */
                    hubs[best_match].actionable = 2;
                }
            }
        }
    }
    int hub_phys_count = 0;
    for (i=0; i<state->hub_count; i++) {
        if (!hubs[i].actionable)
            continue;
        if (!hubs[i].super_speed || state->opt_exact) {
            hub_phys_count++;
        }
    }
    if (scan_error && hub_phys_count == 0) {
        if (!state->cli)
            return state->opt_location[0] ? 0 : scan_error;
#if defined(__linux__)
        if (geteuid() != 0) {
            fprintf(stderr,
                "There were permission problems while accessing USB.\n"
                "Follow https://git.io/JIB2Z for a fix!\n"
            );
        }
#endif
        return LIBUSB_ERROR_ACCESS;
    }
    return hub_phys_count;
}


#ifndef UHUBCTL_LIBRARY
int main(int argc, char *argv[])
{
    struct scan_state scan = {
        .cli = 1,
        .opt_ports = ALL_HUB_PORTS,
        .opt_repeat = 1,
        .opt_wait = 20,
    };
    struct scan_state *state = &scan;
    int opt_action = POWER_KEEP;
    double opt_delay = 2;
    int opt_reset = 0;
    int rc;
    int c = 0;
    int option_index = 0;
#if defined(__linux__) && (LIBUSB_API_VERSION >= 0x01000107)
    const char *opt_sysdev = NULL;
    int sys_fd = -1;
    libusb_device_handle *sys_devh = NULL;
#endif

    for (;;) {
        c = getopt_long(argc, argv, short_options, long_options, &option_index);
        if (c == -1)
            break;  /* no more options left */
        switch (c) {
        case 0:
            /* If this option set a flag, do nothing else now. */
            if (long_options[option_index].flag != 0)
                break;
            printf("option %s", long_options[option_index].name);
            if (optarg)
                printf(" with arg %s", optarg);
            printf("\n");
            break;
        case 'l':
            snprintf(state->opt_location, sizeof(state->opt_location), "%s", optarg);
            break;
        case 'L':
            state->opt_level = atoi(optarg);
            break;
        case 'n':
            snprintf(state->opt_vendor, sizeof(state->opt_vendor), "%s", optarg);
            break;
        case 's':
            snprintf(state->opt_search, sizeof(state->opt_search), "%s", optarg);
            break;
        case 'H':
            snprintf(state->opt_searchhub, sizeof(state->opt_searchhub), "%s", optarg);
            break;
        case 'p':
            if (!strcasecmp(optarg, "all")) { /* all ports is the default */
                break;
            }
            if (strlen(optarg)) {
                state->opt_ports = ports2bitmap(optarg);
            }
            break;
        case 'a':
            if (!strcasecmp(optarg, "off")   || !strcasecmp(optarg, "0")) {
                opt_action = POWER_OFF;
            }
            if (!strcasecmp(optarg, "on")    || !strcasecmp(optarg, "1")) {
                opt_action = POWER_ON;
            }
            if (!strcasecmp(optarg, "cycle") || !strcasecmp(optarg, "2")) {
                opt_action = POWER_CYCLE;
            }
            if (!strcasecmp(optarg, "toggle") || !strcasecmp(optarg, "3")) {
                opt_action = POWER_TOGGLE;
            }
            if (!strcasecmp(optarg, "flash") || !strcasecmp(optarg, "4")) {
                opt_action = POWER_FLASH;
            }
            break;
        case 'd':
            opt_delay = atof(optarg);
            break;
        case 'r':
            state->opt_repeat = atoi(optarg);
            break;
        case 'f':
            state->opt_force = 1;
            break;
        case 'N':
            state->opt_nodesc = 1;
            break;
#if defined(__linux__)
        case 'S':
            state->opt_nosysfs = 1;
            break;
#if (LIBUSB_API_VERSION >= 0x01000107)
        case 'y':
            opt_sysdev = optarg;
            break;
#endif
#endif
        case 'e':
            state->opt_exact = 1;
            break;
        case 'R':
            opt_reset = 1;
            break;
        case 'w':
            state->opt_wait = atoi(optarg);
            break;
        case 'v':
            printf("%s\n", PROGRAM_VERSION);
            exit(0);
            break;
        case 'h':
            print_usage(state, opt_delay);
            exit(1);
            break;
        case '?':
            /* getopt_long has already printed an error message here */
            fprintf(stderr, "Run with -h to get usage info.\n");
            exit(1);
            break;
        default:
            abort();
        }
    }
    if (optind < argc) {
        /* non-option parameters are found? */
        fprintf(stderr, "Invalid command line syntax!\n");
        fprintf(stderr, "Run with -h to get usage info.\n");
        exit(1);
    }

    rc = libusb_init(&state->usb);
    if (rc < 0) {
        fprintf(stderr,
            "Error initializing USB!\n"
        );
        exit(1);
    }

#if defined(__linux__) && (LIBUSB_API_VERSION >= 0x01000107)
    if (opt_sysdev) {
        sys_fd = open(opt_sysdev, O_RDWR);
        if (sys_fd < 0) {
            fprintf(stderr, "Cannot open system node!\n");
            rc = 1;
            goto cleanup;
        }
        rc = libusb_wrap_sys_device(state->usb, sys_fd, &sys_devh);
        if (rc != 0) {
            fprintf(stderr,
                    "Cannot use %s as USB hub device, failed to wrap system node!\n",
                    opt_sysdev);
            rc = 1;
            goto cleanup;
        }
        state->usb_devs = calloc(2, sizeof *state->usb_devs);
        if (!state->usb_devs) {
            fprintf(stderr, "Out of memory\n");
            rc = 1;
            goto cleanup;
        }
        state->usb_devs[0] = libusb_get_device(sys_devh);
    } else {
        rc = libusb_get_device_list(state->usb, &state->usb_devs);
    }
#else
    rc = libusb_get_device_list(state->usb, &state->usb_devs);
#endif
    if (rc < 0) {
        fprintf(stderr,
            "Cannot enumerate USB devices!\n"
        );
        rc = 1;
        goto cleanup;
    }

    rc = usb_find_hubs(state);
    if (rc <= 0) {
        fprintf(stderr,
            "No compatible devices detected%s%s!\n"
            "Run with -h to get usage info.\n",
            strlen(state->opt_location) ? " at location " : "",
            state->opt_location
        );
        rc = 1;
        goto cleanup;
    }

    if (rc > 1 && opt_action >= 0) {
        fprintf(stderr,
            "Error: changing port state for multiple hubs at once is not supported.\n"
            "Use -l to limit operation to one hub!\n"
        );
        rc = 1;
        goto cleanup;
    }
    int k; /* k=0 for power OFF, k=1 for power ON */
    for (k=0; k<2; k++) { /* up to 2 power actions - off/on */
        if (k == 0 && opt_action == POWER_ON )
            continue;
        if (k == 1 && opt_action == POWER_OFF)
            continue;
        if (k == 1 && opt_action == POWER_KEEP)
            continue;
        /* if toggle requested, do it only once when `k == 0` */
        if (k == 1 && opt_action == POWER_TOGGLE)
            continue;
        int i;
        for (i=0; i<state->hub_count; i++) {
            struct hub_info *hub = &state->hubs[i];
            if (hub->actionable == 0)
                continue;
            printf("Current status for hub %s [%s]\n",
                hub->location, hub->ds.description
            );
            print_port_status(state, hub, state->opt_ports);
            if (opt_action == POWER_KEEP) { /* no action, show status */
                continue;
            }
            struct libusb_device_handle * devh = NULL;
            rc = libusb_open(hub->dev, &devh);
            if (rc == 0) {
                /* will operate on these ports */
                int ports = ((1 << hub->nports) - 1) & state->opt_ports;
                int should_be_on = k;
                if (opt_action == POWER_FLASH) {
                    should_be_on = !should_be_on;
                }

                int port;
                for (port=1; port <= hub->nports; port++) {
                    if ((1 << (port-1)) & ports) {
                        int status = get_port_status(devh, port);
                        if (status < 0) {
                            fprintf(stderr, "cannot read port %d status (%d)\n", port, status);
                            continue;
                        }
                        int is_on = port_is_powered(hub, status);

                        if (opt_action == POWER_TOGGLE) {
                            should_be_on = !is_on;
                        }

                        if (is_on != should_be_on) {
                            rc = set_port_status(state, devh, hub, port, should_be_on);
                        }
                    }
                }
                /* USB3 hubs need extra delay to actually turn off: */
                if (k==0 && hub->super_speed)
                    sleep_ms(150);
                printf("Sent power %s request\n", should_be_on ? "on" : "off");
                printf("New status for hub %s [%s]\n",
                    hub->location, hub->ds.description
                );
                print_port_status(state, hub, state->opt_ports);

                if (k == 1 && opt_reset == 1) {
                    printf("Resetting hub...\n");
                    rc = libusb_reset_device(devh);
                    if (rc < 0) {
                        perror("Reset failed!\n");
                    } else {
                        printf("Reset successful!\n");
                    }
                }
            }
            libusb_close(devh);
        }
        if (k == 0 && (opt_action == POWER_CYCLE || opt_action == POWER_FLASH))
            sleep_ms((int)(opt_delay * 1000));
    }
    rc = 0;
cleanup:
#if defined(__linux__) && (LIBUSB_API_VERSION >= 0x01000107)
    if (opt_sysdev && sys_fd >= 0) {
        if (sys_devh)
            libusb_close(sys_devh);
        close(sys_fd);
        free(state->usb_devs);
    } else if (state->usb_devs)
        libusb_free_device_list(state->usb_devs, 1);
#else
    if (state->usb_devs)
        libusb_free_device_list(state->usb_devs, 1);
#endif
    libusb_exit(state->usb);
    return rc;
}
#else

static int scan_usb(struct scan_state *state)
{
    int rc = libusb_init(&state->usb);
    if (rc < 0)
        return rc;
    rc = libusb_get_device_list(state->usb, &state->usb_devs);
    if (rc < 0)
        return rc;
    return usb_find_hubs(state);
}

static void free_scan(struct scan_state *state)
{
    if (state->usb_devs)
        libusb_free_device_list(state->usb_devs, 1);
    if (state->usb)
        libusb_exit(state->usb);
    free(state);
}

static int read_port_info(const struct scan_state *state, const struct hub_info *hub,
                          libusb_device_handle *handle, int port, uhubctl_port_info *info,
                          int describe_device)
{
    int status = get_port_status(handle, port);
    if (status < 0)
        return status;

    info->status.power = port_is_powered(hub, status) ? UHUBCTL_PORT_POWER_ON : UHUBCTL_PORT_POWER_OFF;
    info->status.connected = (status & USB_PORT_STAT_CONNECTION) != 0;
    info->device_description[0] = '\0';
    if (describe_device && info->status.connected) {
        struct descriptor_strings ds = {0};
        get_port_device_description(state, hub, port, &ds);
        snprintf(info->device_description, sizeof(info->device_description), "%s", ds.description);
    }
    return 0;
}

static int visit_hub_ports(const struct scan_state *state, const struct hub_info *hub,
                           const uhubctl_hub_info *info, void *userdata,
                           uhubctl_hub_ports_callback callback)
{
    if (hub->nports == 0) {
        callback(userdata, info, NULL);
        return 0;
    }

    uhubctl_port_result *ports = calloc(hub->nports, sizeof(*ports));
    if (!ports)
        return LIBUSB_ERROR_NO_MEM;

    libusb_device_handle *handle = NULL;
    int rc = libusb_open(hub->dev, &handle);
    for (int i = 0; i < hub->nports; i++) {
        ports[i].result = rc < 0 ? rc : read_port_info(state, hub, handle, i + 1, &ports[i].info, 1);
    }
    if (handle)
        libusb_close(handle);
    callback(userdata, info, ports);
    free(ports);
    return 0;
}

static int list_hubs(void *userdata, uhubctl_hub_callback callback,
                     uhubctl_hub_ports_callback ports_callback)
{
    struct scan_state *state = calloc(1, sizeof(*state));
    if (!state)
        return LIBUSB_ERROR_NO_MEM;
    state->opt_exact = 1;

    int rc = scan_usb(state);
    if (rc >= 0) {
        for (int i = 0; i < state->hub_count; i++) {
            const struct hub_info *hub = &state->hubs[i];
            char parent_location[HUB_LOCATION_SIZE];
            uhubctl_hub_info info = {
                .location = hub->location,
                .description = hub->ds.description,
                .port_count = hub->nports,
            };
            if (hub->pn_len > 0) {
                int parent_depth = hub->pn_len - 1;
                format_hub_location(parent_location, hub->bus, hub->port_numbers, parent_depth);
                info.parent_location = parent_location;
                info.parent_port = hub->port_numbers[parent_depth];
            }
            if (ports_callback) {
                rc = visit_hub_ports(state, hub, &info, userdata, ports_callback);
                if (rc < 0)
                    break;
            } else {
                callback(userdata, &info);
            }
        }
    }
    free_scan(state);
    return rc < 0 ? rc : 0;
}

int uhubctl_list_hubs(void *userdata, uhubctl_hub_callback callback)
{
    if (!callback)
        return LIBUSB_ERROR_INVALID_PARAM;
    return list_hubs(userdata, callback, NULL);
}

int uhubctl_list_hubs_with_ports(void *userdata, uhubctl_hub_ports_callback callback)
{
    if (!callback)
        return LIBUSB_ERROR_INVALID_PARAM;
    return list_hubs(userdata, NULL, callback);
}

struct port_target {
    const struct hub_info *hub;
    libusb_device_handle *handle;
};

static int set_target_power(const struct scan_state *state, const struct port_target *targets,
                            int count, int port, int on)
{
    int result = 0;
    int superspeed = 0;
    for (int i = 0; i < count; i++) {
        int rc = set_port_status(state, targets[i].handle, targets[i].hub, port, on);
        if (rc < 0 && result == 0)
            result = rc;
        superspeed |= targets[i].hub->super_speed;
    }
    if (!on && superspeed)
        sleep_ms(150);
    return result;
}

static int operate_on_port(const char *location, int port, int action, int delay_ms,
                           uhubctl_port_info *info, int describe_device)
{
    if (!location || !*location || strlen(location) >= HUB_LOCATION_SIZE ||
        port < 1 || port > MAX_HUB_PORTS)
        return LIBUSB_ERROR_INVALID_PARAM;

    struct scan_state *state = calloc(1, sizeof(*state));
    if (!state)
        return LIBUSB_ERROR_NO_MEM;
    strcpy(state->opt_location, location);
    state->opt_exact = action == POWER_KEEP;
    state->opt_repeat = 1;
    state->target_error = LIBUSB_ERROR_NOT_FOUND;

    struct port_target targets[2] = {0};
    int count = 0;
    int rc = scan_usb(state);
    if (rc < 0)
        goto cleanup;

    const struct hub_info *hub = NULL;
    const struct hub_info *companion = NULL;
    for (int i = 0; i < state->hub_count; i++) {
        if (state->hubs[i].actionable == 1)
            hub = &state->hubs[i];
        if (state->hubs[i].actionable == 2)
            companion = &state->hubs[i];
    }
    if (!hub) {
        rc = state->target_error;
        goto cleanup;
    }
    if (port > hub->nports) {
        rc = LIBUSB_ERROR_INVALID_PARAM;
        goto cleanup;
    }

    targets[count++].hub = hub;
    if (companion && port <= companion->nports)
        targets[count++].hub = companion;
    for (int i = 0; i < count; i++) {
        rc = libusb_open(targets[i].hub->dev, &targets[i].handle);
        if (rc < 0)
            goto cleanup;
    }

    if (action == POWER_KEEP) {
        rc = read_port_info(state, hub, targets[0].handle, port, info, describe_device);
    } else if (action == POWER_CYCLE) {
        rc = set_target_power(state, targets, count, port, POWER_OFF);
        if (rc == 0)
            sleep_ms(delay_ms);
        int on_rc = set_target_power(state, targets, count, port, POWER_ON);
        if (rc == 0)
            rc = on_rc;
    } else {
        rc = set_target_power(state, targets, count, port, action);
    }

cleanup:
    for (int i = 0; i < count; i++) {
        if (targets[i].handle)
            libusb_close(targets[i].handle);
    }
    free_scan(state);
    return rc;
}

int uhubctl_get_port_power(const char *location, int port, uhubctl_port_power *power)
{
    if (!power)
        return LIBUSB_ERROR_INVALID_PARAM;

    uhubctl_port_status status;
    int rc = uhubctl_get_port_status(location, port, &status);
    if (rc == 0)
        *power = status.power;
    return rc;
}

int uhubctl_get_port_status(const char *location, int port, uhubctl_port_status *status)
{
    if (!status)
        return LIBUSB_ERROR_INVALID_PARAM;

    uhubctl_port_info info;
    int rc = operate_on_port(location, port, POWER_KEEP, 0, &info, 0);
    if (rc == 0)
        *status = info.status;
    return rc;
}

int uhubctl_get_port_info(const char *location, int port, uhubctl_port_info *info)
{
    if (!info)
        return LIBUSB_ERROR_INVALID_PARAM;
    return operate_on_port(location, port, POWER_KEEP, 0, info, 1);
}

int uhubctl_set_port_power(const char *location, int port, uhubctl_port_power power)
{
    if (power != UHUBCTL_PORT_POWER_OFF && power != UHUBCTL_PORT_POWER_ON)
        return LIBUSB_ERROR_INVALID_PARAM;
    return operate_on_port(location, port, power == UHUBCTL_PORT_POWER_ON ? POWER_ON : POWER_OFF, 0, NULL, 0);
}

int uhubctl_cycle_port_power(const char *location, int port, int delay_ms)
{
    if (delay_ms < 0)
        return LIBUSB_ERROR_INVALID_PARAM;
    return operate_on_port(location, port, POWER_CYCLE, delay_ms, NULL, 0);
}
#endif
