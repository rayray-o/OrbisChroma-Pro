#pragma once

#include <stdint.h>
#include <stddef.h>

// Stable PS4 notification-request ABI used by sceKernelSendNotificationRequest.
// Keep this local instead of relying on OrbisNotificationRequest being exposed
// by every OpenOrbis toolchain revision. Field order and offsets match the
// OpenOrbis kernel.h definition; the compiler pads the structure to 0xC30.
struct OrbisChromaNotificationRequest {
    int32_t type;
    int32_t reqId;
    int32_t priority;
    int32_t msgId;
    int32_t targetId;
    int32_t userId;
    int32_t unk1;
    int32_t unk2;
    int32_t appId;
    int32_t errorNum;
    int32_t unk3;
    uint8_t useIconImageUri;
    char message[1024];
    char iconUri[1024];
    char unk[1024];
};

// OrbisNotificationRequestType::NotificationRequest in OpenOrbis.
static constexpr int32_t ORBIS_CHROMA_NOTIFICATION_REQUEST = 0;

static_assert(offsetof(OrbisChromaNotificationRequest, type) == 0x00,
              "PS4 notification type offset changed");
static_assert(offsetof(OrbisChromaNotificationRequest, useIconImageUri) == 0x2C,
              "PS4 notification icon flag offset changed");
static_assert(offsetof(OrbisChromaNotificationRequest, message) == 0x2D,
              "PS4 notification message offset changed");
static_assert(sizeof(OrbisChromaNotificationRequest) == 0xC30,
              "PS4 notification request size changed");
