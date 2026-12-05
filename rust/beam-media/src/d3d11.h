#pragma once

#ifndef COBJMACROS
#define COBJMACROS
#endif
#include <d3d11_4.h>
#include <stdbool.h>

/* FFmpeg and SDL use the same immediate context. Both use this lock while
 * submitting related commands, including DXGI Present on the window thread. */
static inline ID3D11Multithread *beam_d3d11_lock(ID3D11Device *device)
{
    ID3D11DeviceContext *context = NULL;
    ID3D11Multithread *lock = NULL;
    static const GUID iid_multithread = {0x9b7e4e00, 0x342c, 0x4106, {0xa1, 0x9f, 0x4f, 0x27, 0x04, 0xf6, 0x89, 0xf0}};
    if (!device || (ID3D11Device_GetCreationFlags(device) & D3D11_CREATE_DEVICE_SINGLETHREADED)) return NULL;
    ID3D11Device_GetImmediateContext(device, &context);
    if (!context) return NULL;
    ID3D11DeviceContext_QueryInterface(context, &iid_multithread, (void **)&lock);
    ID3D11DeviceContext_Release(context);
    return lock;
}
