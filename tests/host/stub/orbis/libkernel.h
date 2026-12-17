#pragma once
// Host-test stand-in for the OpenOrbis header: just what custommaps.h's inline custommaps_find needs to compile.
// The host test never calls it.
#include <stddef.h>
#include <stdint.h>
typedef int32_t OrbisKernelModule;
typedef struct OrbisKernelModuleInfo {
    size_t size;
    char name[256];
} OrbisKernelModuleInfo;
int sceKernelGetModuleInfo(OrbisKernelModule handle, OrbisKernelModuleInfo *info);
int sceKernelDlsym(int32_t handle, const char *symbol, void **address);
