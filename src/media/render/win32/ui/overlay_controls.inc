std::vector<int> visibleOverlayCommands(OverlayMode mode) {
    if (mode == OverlayMode::Debug) {
        return {
            kOverlayButtonOpenStreams,
            kOverlayButtonMute,
            kOverlayButtonMaxRestore,
            kOverlayButtonStop,
        };
    }
    return {
        kOverlayButtonMute,
        kOverlayButtonStop,
    };
}

RECT buttonRectForIndex(int index) {
    constexpr int kButtonSize = 58;
    constexpr int kButtonGap = 18;
    constexpr int kOverlayPadding = 12;
    const int x = kOverlayPadding;
    const int y = kOverlayPadding + index * (kButtonSize + kButtonGap);
    return RECT{x, y, x + kButtonSize, y + kButtonSize};
}

RECT buttonRectForCommand(OverlayMode mode, int commandId) {
    const auto commands = visibleOverlayCommands(mode);
    for (std::size_t index = 0; index < commands.size(); ++index) {
        if (commands[index] == commandId) {
            return buttonRectForIndex(static_cast<int>(index));
        }
    }
    return RECT{};
}

int commandForPoint(OverlayMode mode, POINT point) {
    for (const auto command : visibleOverlayCommands(mode)) {
        RECT rect = buttonRectForCommand(mode, command);
        if (PtInRect(&rect, point)) {
            return command;
        }
    }
    return 0;
}

void updateOverlayRegion(HWND hwnd, int width, int height, OverlayMode mode) {
    HRGN combined = CreateRectRgn(0, 0, 0, 0);
    if (combined == nullptr) {
        return;
    }
    for (const auto command : visibleOverlayCommands(mode)) {
        const RECT rect = buttonRectForCommand(mode, command);
        HRGN button = CreateEllipticRgn(rect.left, rect.top, rect.right + 1, rect.bottom + 1);
        if (button == nullptr) {
            continue;
        }
        CombineRgn(combined, combined, button, RGN_OR);
        DeleteObject(button);
    }
    if (SetWindowRgn(hwnd, combined, TRUE) == 0) {
        DeleteObject(combined);
    }
}

void drawButtonShell(HDC dc, const RECT& rect, bool hovered, bool pressed, bool danger) {
    COLORREF fill = RGB(18, 20, 23);
    COLORREF outline = RGB(66, 72, 80);
    if (hovered) {
        fill = danger ? RGB(58, 24, 26) : RGB(34, 38, 43);
        outline = danger ? RGB(220, 72, 72) : RGB(112, 122, 134);
    }
    if (pressed) {
        fill = danger ? RGB(88, 28, 30) : RGB(48, 54, 61);
        outline = danger ? RGB(245, 86, 86) : RGB(150, 162, 176);
    }
    ScopedGdiObject brush(CreateSolidBrush(fill));
    ScopedGdiObject pen(CreatePen(PS_SOLID, 2, outline));
    const auto oldBrush = SelectObject(dc, brush.object);
    const auto oldPen = SelectObject(dc, pen.object);
    Ellipse(dc, rect.left, rect.top, rect.right, rect.bottom);
    SelectObject(dc, oldPen);
    SelectObject(dc, oldBrush);
}

RECT iconRect(const RECT& rect, int inset) {
    return RECT{rect.left + inset, rect.top + inset, rect.right - inset, rect.bottom - inset};
}

int sx(const RECT& rect, int value, int viewBox) {
    return rect.left + MulDiv(value, rect.right - rect.left, viewBox);
}

int sy(const RECT& rect, int value, int viewBox) {
    return rect.top + MulDiv(value, rect.bottom - rect.top, viewBox);
}

void fillSvgRect(HDC dc, const RECT& icon, int x, int y, int width, int height, int viewBox) {
    RECT rect{
        sx(icon, x, viewBox),
        sy(icon, y, viewBox),
        sx(icon, x + width, viewBox),
        sy(icon, y + height, viewBox),
    };
    FillRect(dc, &rect, static_cast<HBRUSH>(GetCurrentObject(dc, OBJ_BRUSH)));
}

void drawSpeakerBody(HDC dc, const RECT& icon, int viewBox) {
    POINT body[] = {
        {sx(icon, 3, viewBox), sy(icon, 12, viewBox)},
        {sx(icon, 10, viewBox), sy(icon, 12, viewBox)},
        {sx(icon, 18, viewBox), sy(icon, 5, viewBox)},
        {sx(icon, 18, viewBox), sy(icon, 27, viewBox)},
        {sx(icon, 10, viewBox), sy(icon, 20, viewBox)},
        {sx(icon, 3, viewBox), sy(icon, 20, viewBox)},
    };
    Polygon(dc, body, static_cast<int>(std::size(body)));
}

void drawVolumeIcon(HDC dc, const RECT& rect, bool muted) {
    const RECT icon = iconRect(rect, 13);
    constexpr int kViewBox = 32;
    ScopedGdiObject iconPen(CreatePen(PS_SOLID, 3, RGB(245, 248, 250)));
    ScopedGdiObject iconBrush(CreateSolidBrush(RGB(245, 248, 250)));
    const auto oldPen = SelectObject(dc, iconPen.object);
    const auto oldBrush = SelectObject(dc, iconBrush.object);

    drawSpeakerBody(dc, icon, kViewBox);
    if (muted) {
        MoveToEx(dc, sx(icon, 22, kViewBox), sy(icon, 11, kViewBox), nullptr);
        LineTo(dc, sx(icon, 31, kViewBox), sy(icon, 20, kViewBox));
        MoveToEx(dc, sx(icon, 31, kViewBox), sy(icon, 11, kViewBox), nullptr);
        LineTo(dc, sx(icon, 22, kViewBox), sy(icon, 20, kViewBox));
    } else {
        Arc(dc,
            sx(icon, 18, kViewBox),
            sy(icon, 10, kViewBox),
            sx(icon, 28, kViewBox),
            sy(icon, 22, kViewBox),
            sx(icon, 22, kViewBox),
            sy(icon, 10, kViewBox),
            sx(icon, 22, kViewBox),
            sy(icon, 22, kViewBox));
        Arc(dc,
            sx(icon, 19, kViewBox),
            sy(icon, 6, kViewBox),
            sx(icon, 34, kViewBox),
            sy(icon, 26, kViewBox),
            sx(icon, 26, kViewBox),
            sy(icon, 6, kViewBox),
            sx(icon, 26, kViewBox),
            sy(icon, 26, kViewBox));
    }
    SelectObject(dc, oldPen);
    SelectObject(dc, oldBrush);
}

void drawMaxRestoreIcon(HDC dc, const RECT& rect, bool maximized) {
    const RECT icon = iconRect(rect, 15);
    constexpr int kViewBox = 24;
    ScopedGdiObject pen(CreatePen(PS_SOLID, 1, RGB(245, 248, 250)));
    ScopedGdiObject brush(CreateSolidBrush(RGB(245, 248, 250)));
    const auto oldPen = SelectObject(dc, pen.object);
    const auto oldBrush = SelectObject(dc, brush.object);
    if (maximized) {
        fillSvgRect(dc, icon, 8, 4, 2, 6, kViewBox);
        fillSvgRect(dc, icon, 4, 8, 6, 2, kViewBox);
        fillSvgRect(dc, icon, 4, 14, 6, 2, kViewBox);
        fillSvgRect(dc, icon, 8, 14, 2, 6, kViewBox);
        fillSvgRect(dc, icon, 14, 14, 2, 6, kViewBox);
        fillSvgRect(dc, icon, 14, 14, 6, 2, kViewBox);
        fillSvgRect(dc, icon, 14, 4, 2, 6, kViewBox);
        fillSvgRect(dc, icon, 14, 8, 6, 2, kViewBox);
    } else {
        fillSvgRect(dc, icon, 2, 2, 2, 8, kViewBox);
        fillSvgRect(dc, icon, 2, 2, 8, 2, kViewBox);
        fillSvgRect(dc, icon, 2, 14, 2, 8, kViewBox);
        fillSvgRect(dc, icon, 2, 20, 8, 2, kViewBox);
        fillSvgRect(dc, icon, 20, 2, 2, 8, kViewBox);
        fillSvgRect(dc, icon, 14, 2, 8, 2, kViewBox);
        fillSvgRect(dc, icon, 20, 14, 2, 8, kViewBox);
        fillSvgRect(dc, icon, 14, 20, 8, 2, kViewBox);
    }
    SelectObject(dc, oldBrush);
    SelectObject(dc, oldPen);
}

void drawStopIcon(HDC dc, const RECT& rect) {
    const int cx = (rect.left + rect.right) / 2;
    const int cy = (rect.top + rect.bottom) / 2;
    ScopedGdiObject redBrush(CreateSolidBrush(RGB(245, 74, 74)));
    ScopedGdiObject redPen(CreatePen(PS_SOLID, 5, RGB(245, 74, 74)));
    const auto oldPen = SelectObject(dc, redPen.object);
    const auto oldBrush = SelectObject(dc, GetStockObject(NULL_BRUSH));
    Arc(dc, cx - 17, cy - 14, cx + 17, cy + 20, cx + 11, cy - 10, cx - 12, cy - 10);
    MoveToEx(dc, cx, cy - 19, nullptr);
    LineTo(dc, cx, cy + 3);
    SelectObject(dc, oldBrush);
    const auto oldFilledBrush = SelectObject(dc, redBrush.object);
    Ellipse(dc, cx - 3, cy - 3, cx + 3, cy + 3);
    SelectObject(dc, oldFilledBrush);
    SelectObject(dc, oldPen);
}

void drawOpenStreamsIcon(HDC dc, const RECT& rect) {
    const int cx = (rect.left + rect.right) / 2;
    const int cy = (rect.top + rect.bottom) / 2;
    ScopedGdiObject greenBrush(CreateSolidBrush(RGB(87, 214, 132)));
    ScopedGdiObject greenPen(CreatePen(PS_SOLID, 3, RGB(87, 214, 132)));
    const auto oldBrush = SelectObject(dc, greenBrush.object);
    const auto oldPen = SelectObject(dc, greenPen.object);
    POINT triangle[] = {
        {cx - 10, cy - 18},
        {cx - 10, cy + 18},
        {cx + 18, cy},
    };
    Polygon(dc, triangle, static_cast<int>(std::size(triangle)));
    SelectObject(dc, oldPen);
    SelectObject(dc, oldBrush);
}

class OverlayControls {
public:
    bool create(HWND parent, HINSTANCE instance) {
        _parent = parent;
        const wchar_t className[] = L"NearCastOverlayControls";
        WNDCLASSEXW windowClass{};
        windowClass.cbSize = sizeof(windowClass);
        windowClass.lpfnWndProc = &OverlayControls::WindowProc;
        windowClass.hInstance = instance;
        windowClass.hCursor = LoadCursor(nullptr, IDC_ARROW);
        windowClass.hbrBackground = nullptr;
        windowClass.lpszClassName = className;
        const ATOM registered = RegisterClassExW(&windowClass);
        if (registered == 0 && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
            return false;
        }
        _hwnd = CreateWindowExW(0,
                                className,
                                L"",
                                WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS,
                                0,
                                0,
                                0,
                                0,
                                parent,
                                nullptr,
                                instance,
                                this);
        return _hwnd != nullptr;
    }

    void setMode(OverlayMode mode) {
        _mode = mode;
        _hoverCommand = 0;
        _pressedCommand = 0;
        invalidate();
    }

    void layout(const RECT& parentClient) {
        if (_hwnd == nullptr) {
            return;
        }
        constexpr int kButtonSize = 58;
        constexpr int kButtonGap = 18;
        constexpr int kOverlayPadding = 12;
        constexpr int kRightMargin = 18;
        const auto commands = visibleOverlayCommands(_mode);
        const int width = kButtonSize + kOverlayPadding * 2;
        const int gapCount = std::max<int>(0, static_cast<int>(commands.size()) - 1);
        const int height = kButtonSize * static_cast<int>(commands.size()) +
                           kButtonGap * gapCount +
                           kOverlayPadding * 2;
        const int parentWidth = parentClient.right - parentClient.left;
        const int parentHeight = parentClient.bottom - parentClient.top;
        const int x = std::max(0, parentWidth - width - kRightMargin);
        const int y = std::max(0, (parentHeight - height) / 2);
        MoveWindow(_hwnd, x, y, width, height, TRUE);
        updateOverlayRegion(_hwnd, width, height, _mode);
        SetWindowPos(_hwnd, HWND_TOP, x, y, width, height, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    }

    void updateMuted(bool muted) {
        _muted = muted;
        invalidate();
    }

    void updateMaximized(bool maximized) {
        _maximized = maximized;
        invalidate();
    }

private:
    static LRESULT CALLBACK WindowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
        OverlayControls* self = nullptr;
        if (message == WM_NCCREATE) {
            const auto* create = reinterpret_cast<CREATESTRUCTW*>(lParam);
            self = reinterpret_cast<OverlayControls*>(create->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        } else {
            self = reinterpret_cast<OverlayControls*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        }
        if (self == nullptr) {
            return DefWindowProcW(hwnd, message, wParam, lParam);
        }
        return self->handleMessage(hwnd, message, wParam, lParam);
    }

    LRESULT handleMessage(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
        switch (message) {
        case WM_MOUSEMOVE: {
            POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            updateHover(point);
            if (!_trackingMouse) {
                TRACKMOUSEEVENT track{};
                track.cbSize = sizeof(track);
                track.dwFlags = TME_LEAVE;
                track.hwndTrack = hwnd;
                _trackingMouse = TrackMouseEvent(&track) != FALSE;
            }
            return 0;
        }
        case WM_MOUSELEAVE:
            _trackingMouse = false;
            _hoverCommand = 0;
            invalidate();
            return 0;
        case WM_LBUTTONDOWN: {
            POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            RECT client{};
            GetClientRect(hwnd, &client);
            _pressedCommand = commandForPoint(_mode, point);
            if (_pressedCommand != 0) {
                SetCapture(hwnd);
                invalidate();
            }
            return 0;
        }
        case WM_LBUTTONUP: {
            POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            RECT client{};
            GetClientRect(hwnd, &client);
            const auto command = commandForPoint(_mode, point);
            const auto pressed = _pressedCommand;
            _pressedCommand = 0;
            if (GetCapture() == hwnd) {
                ReleaseCapture();
            }
            invalidate();
            if (pressed != 0 && pressed == command && _parent != nullptr) {
                PostMessageW(_parent, WM_COMMAND, MAKEWPARAM(command, BN_CLICKED), 0);
            }
            return 0;
        }
        case WM_PAINT:
            paint(hwnd);
            return 0;
        default:
            return DefWindowProcW(hwnd, message, wParam, lParam);
        }
    }

    void updateHover(POINT point) {
        RECT client{};
        GetClientRect(_hwnd, &client);
        const auto command = commandForPoint(_mode, point);
        if (command != _hoverCommand) {
            _hoverCommand = command;
            invalidate();
        }
    }

    void paint(HWND hwnd) {
        PAINTSTRUCT paintStruct{};
        HDC dc = BeginPaint(hwnd, &paintStruct);
        for (const auto command : visibleOverlayCommands(_mode)) {
            const RECT rect = buttonRectForCommand(_mode, command);
            const bool danger = command == kOverlayButtonStop;
            drawButtonShell(dc, rect, _hoverCommand == command, _pressedCommand == command, danger);
            switch (command) {
            case kOverlayButtonOpenStreams:
                drawOpenStreamsIcon(dc, rect);
                break;
            case kOverlayButtonMute:
                drawVolumeIcon(dc, rect, _muted);
                break;
            case kOverlayButtonMaxRestore:
                drawMaxRestoreIcon(dc, rect, _maximized);
                break;
            case kOverlayButtonStop:
                drawStopIcon(dc, rect);
                break;
            default:
                break;
            }
        }
        EndPaint(hwnd, &paintStruct);
    }

    void invalidate() {
        if (_hwnd != nullptr) {
            InvalidateRect(_hwnd, nullptr, TRUE);
        }
    }

    HWND _parent = nullptr;
    HWND _hwnd = nullptr;
    OverlayMode _mode = OverlayMode::Product;
    bool _muted = false;
    bool _maximized = false;
    bool _trackingMouse = false;
    int _hoverCommand = 0;
    int _pressedCommand = 0;
};

class StatsOverlay {
public:
    bool create(HWND parent, HINSTANCE instance) {
        const wchar_t className[] = L"NearCastStatsOverlay";
        WNDCLASSEXW windowClass{};
        windowClass.cbSize = sizeof(windowClass);
        windowClass.lpfnWndProc = &StatsOverlay::WindowProc;
        windowClass.hInstance = instance;
        windowClass.hCursor = LoadCursor(nullptr, IDC_ARROW);
        windowClass.hbrBackground = nullptr;
        windowClass.lpszClassName = className;
        const ATOM registered = RegisterClassExW(&windowClass);
        if (registered == 0 && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
            return false;
        }
        _hwnd = CreateWindowExW(0,
                                className,
                                L"",
                                WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS,
                                16,
                                16,
                                132,
                                42,
                                parent,
                                nullptr,
                                instance,
                                this);
        return _hwnd != nullptr;
    }

    void layout() {
        if (_hwnd != nullptr) {
            SetWindowPos(_hwnd,
                         HWND_TOP,
                         16,
                         16,
                         132,
                         42,
                         SWP_NOACTIVATE | SWP_SHOWWINDOW);
        }
    }

    void setFps(double fps, std::uint64_t frames) {
        std::ostringstream text;
        text << std::fixed << std::setprecision(1) << fps << " FPS";
        if (frames > 0) {
            text << "\nframes " << frames;
        }
        _text = text.str();
        if (_hwnd != nullptr) {
            InvalidateRect(_hwnd, nullptr, TRUE);
        }
    }

private:
    static LRESULT CALLBACK WindowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
        StatsOverlay* self = nullptr;
        if (message == WM_NCCREATE) {
            const auto* create = reinterpret_cast<CREATESTRUCTW*>(lParam);
            self = reinterpret_cast<StatsOverlay*>(create->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        } else {
            self = reinterpret_cast<StatsOverlay*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        }
        if (self == nullptr) {
            return DefWindowProcW(hwnd, message, wParam, lParam);
        }
        if (message == WM_PAINT) {
            self->paint(hwnd);
            return 0;
        }
        return DefWindowProcW(hwnd, message, wParam, lParam);
    }

    void paint(HWND hwnd) {
        PAINTSTRUCT paintStruct{};
        HDC dc = BeginPaint(hwnd, &paintStruct);
        RECT client{};
        GetClientRect(hwnd, &client);
        ScopedGdiObject brush(CreateSolidBrush(RGB(16, 18, 20)));
        ScopedGdiObject pen(CreatePen(PS_SOLID, 1, RGB(74, 80, 88)));
        const auto oldBrush = SelectObject(dc, brush.object);
        const auto oldPen = SelectObject(dc, pen.object);
        RoundRect(dc, client.left, client.top, client.right, client.bottom, 12, 12);
        SelectObject(dc, oldPen);
        SelectObject(dc, oldBrush);

        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(235, 240, 245));
        RECT textRect = client;
        textRect.left += 10;
        textRect.top += 7;
        textRect.right -= 10;
        const auto wide = widen(_text.empty() ? std::string_view("0.0 FPS") : std::string_view(_text));
        DrawTextW(dc, wide.c_str(), -1, &textRect, DT_LEFT | DT_TOP | DT_NOPREFIX);
        EndPaint(hwnd, &paintStruct);
    }

    HWND _hwnd = nullptr;
    std::string _text = "0.0 FPS";
};
