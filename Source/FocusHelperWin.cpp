// Windows: hand the keyboard focus back to the host window after a click in the web view.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

namespace sm
{
void returnKeyboardFocusToHost (void* nativeHandle)
{
    auto hwnd = static_cast<HWND> (nativeHandle);
    if (hwnd == nullptr) return;
    if (auto parent = GetParent (hwnd))
        SetFocus (parent);
}
}
