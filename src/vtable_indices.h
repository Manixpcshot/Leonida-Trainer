// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// COM vtable slots hooked by Leonida Trainer. Verified at compile time against the SDK's own
// C vtable layouts in vtable_check.c, so a wrong index fails the build.
#define VC_VT_SWAPCHAIN_PRESENT          8   /* IDXGISwapChain::Present */
#define VC_VT_SWAPCHAIN_RESIZEBUFFERS    13  /* IDXGISwapChain::ResizeBuffers */
#define VC_VT_SWAPCHAIN1_PRESENT1        22  /* IDXGISwapChain1::Present1 */
#define VC_VT_SWAPCHAIN3_RESIZEBUFFERS1  39  /* IDXGISwapChain3::ResizeBuffers1 */
#define VC_VT_QUEUE_EXECUTECOMMANDLISTS  10  /* ID3D12CommandQueue::ExecuteCommandLists */
