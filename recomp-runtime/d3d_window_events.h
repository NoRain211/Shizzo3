/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOA3_RECOMP_D3D_WINDOW_EVENTS_H
#define DOA3_RECOMP_D3D_WINDOW_EVENTS_H

#include <climits>
#include <cstdint>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

/* When the mouse pointer over the game's picture is hidden: immediately at
   startup in fullscreen until moved, and after kRestMs at rest in both
   windowed and fullscreen modes (so mouse-driven PC Settings remains usable
   when the player moves the mouse in fullscreen). Times are host milliseconds
   from any one clock. */
struct RecompCursorIdle {
    static constexpr uint64_t kRestMs = 2500u;

    uint64_t moved_ms = 0u; // 0 = no movement yet (hidden immediately in fullscreen)
    int x = INT_MIN, y = INT_MIN;
    bool hiding = false;    // the last answer applied (Direct3D 11's window)

    // The same point again is not movement: Windows repeats mouse messages when windows change.
    void moved(int new_x, int new_y, uint64_t now_ms)
    {
        if (new_x == x && new_y == y) return;
        x = new_x;
        y = new_y;
        moved_ms = now_ms;
    }

    // Records the first reported pointer position as a baseline without counting it
    // as movement (Windows WM_SETCURSOR and X11 focus-entry motion both report the
    // stationary startup position), and treats later changes as movement.
    void report(int new_x, int new_y, uint64_t now_ms)
    {
        if (x == INT_MIN && y == INT_MIN) {
            x = new_x;
            y = new_y;
            return;
        }
        moved(new_x, new_y, now_ms);
    }

    bool hidden(bool fullscreen, bool focused, uint64_t now_ms)
    {
        if (!focused) return false;
        if (moved_ms == 0u) {
            if (fullscreen) return true;
            moved_ms = now_ms;
            return false;
        }
        return now_ms - moved_ms >= kRestMs;
    }

    // Apply a visibility transition only when the pointer is over the client area;
    // a failed position query or outside pointer leaves hiding unchanged so later pumps retry.
    template <class OverClient, class Apply>
    bool applyRest(bool fullscreen, bool focused, uint64_t now_ms, OverClient &&over_client, Apply &&apply)
    {
        const bool hide = hidden(fullscreen, focused, now_ms);
        if (hide == hiding) return false;
        if (!over_client()) return false;
        apply(hide);
        hiding = hide;
        return true;
    }
};

#ifdef _WIN32
/* Windows runs its own message loop while the window is dragged or resized and
   while its title-bar menu is open; the presenter draws from a timer meanwhile. */
enum class RecompModalLoop { None, Enter, Exit };

inline RecompModalLoop recompModalLoop(UINT message)
{
    switch (message) {
    case WM_ENTERSIZEMOVE:
    case WM_ENTERMENULOOP: return RecompModalLoop::Enter;
    case WM_EXITSIZEMOVE:
    case WM_EXITMENULOOP: return RecompModalLoop::Exit;
    default: return RecompModalLoop::None;
    }
}

/* A tapped Alt, F10 or Alt+Space, which would open the title-bar menu. Alt+F4
   (SC_CLOSE) and the title bar's own clicks (SC_MOUSEMENU) are other commands. */
inline bool recompOpensKeyMenu(UINT message, WPARAM wparam)
{
    return message == WM_SYSCOMMAND && (wparam & 0xfff0u) == SC_KEYMENU;
}

/* WM_SETCURSOR: true when it hid the pointer, false to let DefWindowProc show
   the window class's arrow or a border's resize arrows. */
inline bool recompHideCursor(HWND window, LPARAM lparam, RecompCursorIdle &cursor, bool fullscreen)
{
    if (LOWORD(lparam) != HTCLIENT) return false;
    const uint64_t now = GetTickCount64();
    POINT at{};
    if (GetCursorPos(&at)) cursor.report(at.x, at.y, now);
    cursor.hiding = cursor.hidden(fullscreen, GetForegroundWindow() == window, now);
    if (cursor.hiding) SetCursor(nullptr);
    return cursor.hiding;
}

/* Windows asks for a cursor only when the mouse moves, so the pump hides one
   that has come to rest, and shows it again when the window loses the focus. */
inline void recompRestCursor(HWND window, RecompCursorIdle &cursor, bool fullscreen)
{
    cursor.applyRest(
        fullscreen, GetForegroundWindow() == window, GetTickCount64(),
        [&]() {
            POINT at{};
            RECT client{};
            return GetCursorPos(&at) && WindowFromPoint(at) == window && ScreenToClient(window, &at) &&
                GetClientRect(window, &client) && PtInRect(&client, at);
        },
        [](bool hide) { SetCursor(hide ? nullptr : LoadCursor(nullptr, IDC_ARROW)); });
}
#endif

#endif
