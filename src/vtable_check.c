// SPDX-License-Identifier: GPL-3.0-or-later
/* Compile-time proof of the vtable slots in vtable_indices.h. C (not C++) because the
   SDK only declares the *Vtbl structs for C / CINTERFACE. Emits no code. */
#include <stddef.h>
#pragma warning(push)
#pragma warning(disable : 4201) /* SDK headers use nameless unions, standard only in C++ */
#include <d3d12.h>
#include <dxgi1_4.h>
#pragma warning(pop)

#include "vtable_indices.h"

#define VC_SLOT(vtbl, member) (offsetof(vtbl, member) / sizeof(void*))

_Static_assert(VC_SLOT(IDXGISwapChain3Vtbl, Present) == VC_VT_SWAPCHAIN_PRESENT, "Present");
_Static_assert(VC_SLOT(IDXGISwapChain3Vtbl, ResizeBuffers) == VC_VT_SWAPCHAIN_RESIZEBUFFERS, "ResizeBuffers");
_Static_assert(VC_SLOT(IDXGISwapChain3Vtbl, Present1) == VC_VT_SWAPCHAIN1_PRESENT1, "Present1");
_Static_assert(VC_SLOT(IDXGISwapChain3Vtbl, ResizeBuffers1) == VC_VT_SWAPCHAIN3_RESIZEBUFFERS1, "ResizeBuffers1");
_Static_assert(VC_SLOT(ID3D12CommandQueueVtbl, ExecuteCommandLists) == VC_VT_QUEUE_EXECUTECOMMANDLISTS, "ExecuteCommandLists");
