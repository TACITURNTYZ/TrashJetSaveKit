#pragma once
// Minimal stand-in for the Windows SDK <d3d10misc.h> (trimmed SDK used for this
// build omits it). The Direct3D 11 headers only need the driver-type enum.

#ifndef D3D10_DRIVER_TYPE_DEFINED
#define D3D10_DRIVER_TYPE_DEFINED

typedef enum D3D10_DRIVER_TYPE
{
    D3D10_DRIVER_TYPE_HARDWARE = 0,
    D3D10_DRIVER_TYPE_REFERENCE = 1,
    D3D10_DRIVER_TYPE_NULL = 2,
    D3D10_DRIVER_TYPE_SOFTWARE = 3,
    D3D10_DRIVER_TYPE_WARP = 5
} D3D10_DRIVER_TYPE;

#endif