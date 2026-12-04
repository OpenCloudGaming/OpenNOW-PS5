/*
 * OpenNOW PS5 - Mouse link stub.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Link-time declarations for system libSceMouse, which the payload SDK has
 * no stub for. These bodies are never packaged or executed; the native
 * module writer emits system imports. The app loads the module with
 * sceSysmoduleLoadModule(0x00a9) before calling it.
 */

#include <stdint.h>

int sceMouseInit(void) { return -1; }

int sceMouseOpen(int32_t user, int32_t type, int32_t index, const void *param)
{
    (void)user;
    (void)type;
    (void)index;
    (void)param;
    return -1;
}

int sceMouseRead(int32_t handle, void *records, int32_t count)
{
    (void)handle;
    (void)records;
    (void)count;
    return -1;
}

int sceMouseClose(int32_t handle)
{
    (void)handle;
    return -1;
}
