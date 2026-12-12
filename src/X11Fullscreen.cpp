#include "X11Fullscreen.h"

#if defined(__linux__)

#include <X11/Xlib.h>
#include <cstdint>

// JUCE's ResizableWindow::setFullScreen() only *maximises* a native-titlebar
// window on Linux (it sends _NET_WM_STATE_MAXIMIZED_*, never
// _NET_WM_STATE_FULLSCREEN), which leaves the GNOME top bar visible. Send the
// real EWMH fullscreen request so the compositor hides its panel and gives the
// sampler the whole screen.
void jaibaSetX11Fullscreen (void* nativeWindowHandle, bool fullscreen)
{
    if (nativeWindowHandle == nullptr)
        return;

    Display* display = XOpenDisplay (nullptr);
    if (display == nullptr)
        return;

    const Atom wmState      = XInternAtom (display, "_NET_WM_STATE", False);
    const Atom wmFullscreen = XInternAtom (display, "_NET_WM_STATE_FULLSCREEN", False);

    XEvent event {};
    event.xclient.type         = ClientMessage;
    event.xclient.serial       = 0;
    event.xclient.send_event   = True;
    event.xclient.display      = display;
    event.xclient.window       = static_cast<Window> (reinterpret_cast<uintptr_t> (nativeWindowHandle));
    event.xclient.message_type = wmState;
    event.xclient.format       = 32;
    event.xclient.data.l[0]    = fullscreen ? 1 : 0;  // 1 = add, 0 = remove
    event.xclient.data.l[1]    = static_cast<long> (wmFullscreen);
    event.xclient.data.l[2]    = 0;
    event.xclient.data.l[3]    = 1;                    // source: normal application
    event.xclient.data.l[4]    = 0;

    XSendEvent (display, DefaultRootWindow (display), False,
                SubstructureRedirectMask | SubstructureNotifyMask, &event);
    XFlush (display);
    XCloseDisplay (display);
}

#else

void jaibaSetX11Fullscreen (void*, bool)
{
}

#endif
