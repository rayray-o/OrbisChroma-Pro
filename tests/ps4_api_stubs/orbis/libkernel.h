#pragma once

#include <stddef.h>
#include <stdint.h>

#define VM_PROT_READ 0x01
#define VM_PROT_EXECUTE 0x04

#ifdef __cplusplus
extern "C" {
#endif

int32_t sceKernelDlsym(int32_t module, const char *symbol, void **address);
uint32_t sceKernelLoadStartModule(const char *path, size_t argsSize,
                                  const void *args, uint32_t flags,
                                  void *opt, void *result);
const char *sceKernelGetFsSandboxRandomWord(void);
uint64_t sceKernelGetProcessTimeCounter(void);
uint64_t sceKernelGetProcessTimeCounterFrequency(void);
int32_t sceKernelMprotect(const void *address, size_t length, int protection);
int32_t sceKernelMunmap(void *address, size_t length);
int32_t sceKernelQueryMemoryProtection(void *address, void **start,
                                       void **end, int32_t *protection);
int32_t sceKernelUsleep(uint32_t usec);
int32_t sceKernelSendNotificationRequest(int32_t device, void *request,
                                         size_t size, int32_t blocking);

#ifdef __cplusplus
}
#endif
