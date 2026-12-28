/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Copyright (c) 2026, UniXNU contributors. All rights reserved. */
/* NX729J/24A446 adaptation of UniXNU-Pagani-Drivers/drivers/PaganiTorch/ios/TorchPlugin.h: same shared names; the build script checks
 * they match TorchIos.h. */
#ifndef PAGANI_TORCH_PLUGIN_H
#define PAGANI_TORCH_PLUGIN_H
#include <stdint.h>

#define PGT_PLUGIN_SERVICE     "AppleH6CamIn"
#define PGT_PLUGIN_PROCESS     "mediaserverd"       /* older iOS/iPadOS capture host, kept for the shared ABI and the 21H461 path */
/* 24A446 iOS 27.0.1 and iPadOS 27.0.1 no longer ship /usr/libexec/mediaserverd: launchd com.apple.cameracaptured hosts the
 * com.apple.coremedia.flashlight service (FigFlashlightLocal) in /usr/libexec/cameracaptured. */
#define PGT_PLUGIN_PROCESS_IOS27 "cameracaptured"
#define PGT_PLUGIN_SELECTOR    0u
#ifndef PGT_PLUGIN_KEY_SYMBOL
#define PGT_PLUGIN_KEY_SYMBOL  "kFigCaptureStreamProperty_TorchLevel"    /* exported by CMCapture */
#endif
enum { PGT_PLUGIN_UNSUPPORTED = -12787, PGT_PLUGIN_FAILED = -12780 };   /* kCMBaseObjectError_ValueNotAvailable family: any nonzero fails the call */

/* FigFlashlight's level, 0.0 to 1.0, as the kernel's 0..1000: anything above 0 is at least 1. */
uint32_t pgt_plugin_level(float value);
/* Replaces the vendor's six methods, all or none. 0, or negative: nothing replaced. */
int pgt_plugin_install(void);
/* The kernel's user client (the host test provides its own). 0, or negative. */
int pgt_plugin_kernel_set(uint32_t level);
#endif
