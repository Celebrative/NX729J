/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Copyright (c) 2026, UniXNU contributors. All rights reserved.
 * kern.nx_* controls for NX729J board peripherals: back LED effect, fan override, side-switch function and ring/silent state.
 * The button driver (ButtonProbe.cpp / Nx729jFanProbe.cpp.inc / Nx729jLedProbe.cpp.inc) implements nx_control_get/set. */
#include <sys/param.h>
#include <sys/errno.h>
#include <sys/sysctl.h>

enum { NxCtlLed = 0, NxCtlFan = 1, NxCtlSwitchMode = 2, NxCtlRinger = 3 };
extern int nx_control_get(int id, int *value);
extern int nx_control_set(int id, int value);

static int nx_sysctl_common(int id, struct sysctl_oid *oidp __unused, void *arg1 __unused,
                            int arg2 __unused, struct sysctl_req *req)
{
    int value = 0, changed = 0;
    const int rc = nx_control_get(id, &value);
    if (rc) return EINVAL;
    const int error = sysctl_io_number(req, value, sizeof value, &value, &changed);
    if (error || !changed) return error;
    const int set = nx_control_set(id, value);
    return set == 0 ? 0 : set == -22 ? EINVAL : set == -19 ? ENODEV : EIO;
}

static int sysctl_nx_led SYSCTL_HANDLER_ARGS { return nx_sysctl_common(NxCtlLed, oidp, arg1, arg2, req); }
static int sysctl_nx_fan SYSCTL_HANDLER_ARGS { return nx_sysctl_common(NxCtlFan, oidp, arg1, arg2, req); }
static int sysctl_nx_switch SYSCTL_HANDLER_ARGS { return nx_sysctl_common(NxCtlSwitchMode, oidp, arg1, arg2, req); }
static int sysctl_nx_ringer SYSCTL_HANDLER_ARGS { return nx_sysctl_common(NxCtlRinger, oidp, arg1, arg2, req); }

SYSCTL_OID_MANUAL(_kern, OID_AUTO, nx_led, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, 0, 0, sysctl_nx_led, "I",
                  "NX back LED effect (0 off, 1 fan RGB on, 2 fan RGB off, 4 red on, 5 red off, 6 blue on, 7 blue off, 8 red+blue)");
SYSCTL_OID_MANUAL(_kern, OID_AUTO, nx_fan, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, 0, 0, sysctl_nx_fan, "I",
                  "NX fan override (-1 follow switch, 0..4 manual level)");
SYSCTL_OID_MANUAL(_kern, OID_AUTO, nx_switch_mode, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, 0, 0, sysctl_nx_switch, "I",
                  "NX side-switch function (0 fan, 1 iOS ring/silent)");
SYSCTL_OID_MANUAL(_kern, OID_AUTO, nx_ringer, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, 0, 0, sysctl_nx_ringer, "I",
                  "NX HID ring/silent state (1 ring, 0 silent)");

void nx_control_sysctl_register(void);
void nx_control_sysctl_register(void)
{
    static int done;
    if (__atomic_exchange_n(&done, 1, __ATOMIC_ACQ_REL)) return;
    sysctl_register_oid(&sysctl__kern_nx_led);
    sysctl_register_oid(&sysctl__kern_nx_fan);
    sysctl_register_oid(&sysctl__kern_nx_switch_mode);
    sysctl_register_oid(&sysctl__kern_nx_ringer);
}
