#pragma once

// Sends an EWMH _NET_WM_STATE_FULLSCREEN request for the given X11 window
// handle (the void* returned by ComponentPeer::getNativeHandle() on Linux).
//
// The implementation lives in X11Fullscreen.cpp, a translation unit that does
// NOT include any JUCE header. Xlib's Font/Time/Drawable typedefs clash with
// JUCE's own types when both are included in the same file, so the Xlib code
// is isolated here. On non-Linux builds this is a no-op.
void jaibaSetX11Fullscreen (void* nativeWindowHandle, bool fullscreen);
