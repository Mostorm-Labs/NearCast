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

class OverlayGdiplusSession {
public:
    OverlayGdiplusSession() {
        Gdiplus::GdiplusStartupInput input;
        _ok = Gdiplus::GdiplusStartup(&_token, &input, nullptr) == Gdiplus::Ok;
    }

    ~OverlayGdiplusSession() {
        if (_ok) {
            Gdiplus::GdiplusShutdown(_token);
        }
    }

    bool ok() const {
        return _ok;
    }

private:
    ULONG_PTR _token = 0;
    bool _ok = false;
};

bool ensureOverlayGdiplus() {
    static OverlayGdiplusSession session;
    return session.ok();
}

int overlayDpi(HWND hwnd) {
    const UINT dpi = GetDpiForWindow(hwnd);
    return dpi == 0 ? 96 : static_cast<int>(dpi);
}

int scaleOverlayPx(int value, int dpi) {
    return MulDiv(value, dpi, 96);
}

struct OverlayMetrics {
    int buttonSize = 36;
    int iconSize = 20;
    int gap = 8;
    int paddingX = 10;
    int paddingY = 6;
    int rightMargin = 18;
};

OverlayMetrics overlayMetrics(HWND hwnd) {
    const int dpi = overlayDpi(hwnd);
    return OverlayMetrics{
        scaleOverlayPx(36, dpi),
        scaleOverlayPx(20, dpi),
        scaleOverlayPx(8, dpi),
        scaleOverlayPx(10, dpi),
        scaleOverlayPx(6, dpi),
        scaleOverlayPx(18, dpi),
    };
}

Gdiplus::RectF toRectF(const RECT& rect) {
    return Gdiplus::RectF(static_cast<Gdiplus::REAL>(rect.left),
                          static_cast<Gdiplus::REAL>(rect.top),
                          static_cast<Gdiplus::REAL>(rect.right - rect.left),
                          static_cast<Gdiplus::REAL>(rect.bottom - rect.top));
}

Gdiplus::PointF pointF(const RECT& rect, float x, float y, float viewBox) {
    return Gdiplus::PointF(
        static_cast<Gdiplus::REAL>(rect.left + (rect.right - rect.left) * x / viewBox),
        static_cast<Gdiplus::REAL>(rect.top + (rect.bottom - rect.top) * y / viewBox));
}

void addRoundRect(Gdiplus::GraphicsPath& path, const Gdiplus::RectF& rect, float radius) {
    const float diameter = std::max(1.0f, radius * 2.0f);
    const float right = rect.X + rect.Width;
    const float bottom = rect.Y + rect.Height;
    path.AddArc(rect.X, rect.Y, diameter, diameter, 180.0f, 90.0f);
    path.AddArc(right - diameter, rect.Y, diameter, diameter, 270.0f, 90.0f);
    path.AddArc(right - diameter, bottom - diameter, diameter, diameter, 0.0f, 90.0f);
    path.AddArc(rect.X, bottom - diameter, diameter, diameter, 90.0f, 90.0f);
    path.CloseFigure();
}

RECT buttonRectForIndex(HWND hwnd, int index) {
    const auto metrics = overlayMetrics(hwnd);
    const int x = metrics.paddingX;
    const int y = metrics.paddingY + index * (metrics.buttonSize + metrics.gap);
    return RECT{x, y, x + metrics.buttonSize, y + metrics.buttonSize};
}

RECT buttonRectForCommand(HWND hwnd, OverlayMode mode, int commandId) {
    const auto commands = visibleOverlayCommands(mode);
    for (std::size_t index = 0; index < commands.size(); ++index) {
        if (commands[index] == commandId) {
            return buttonRectForIndex(hwnd, static_cast<int>(index));
        }
    }
    return RECT{};
}

int commandForPoint(HWND hwnd, OverlayMode mode, POINT point) {
    for (const auto command : visibleOverlayCommands(mode)) {
        RECT rect = buttonRectForCommand(hwnd, mode, command);
        if (PtInRect(&rect, point)) {
            return command;
        }
    }
    return 0;
}

void updateOverlayRegion(HWND hwnd, int width, int height) {
    HRGN region = CreateRoundRectRgn(0, 0, width + 1, height + 1, width, width);
    if (region != nullptr && SetWindowRgn(hwnd, region, TRUE) == 0) {
        DeleteObject(region);
    }
}

Gdiplus::Color iconColorForButton(bool danger, bool hovered, bool active) {
    if (danger && hovered) {
        return Gdiplus::Color(255, 248, 113, 113);
    }
    if (hovered || active) {
        return Gdiplus::Color(255, 255, 255, 255);
    }
    return Gdiplus::Color(230, 245, 247, 250);
}

void drawToolbarBackground(Gdiplus::Graphics& graphics, const RECT& rect) {
    const auto bounds = toRectF(rect);
    Gdiplus::GraphicsPath fillPath;
    addRoundRect(fillPath, bounds, bounds.Width / 2.0f);
    Gdiplus::LinearGradientBrush brush(bounds,
                                       Gdiplus::Color(255, 24, 26, 30),
                                       Gdiplus::Color(255, 6, 7, 9),
                                       Gdiplus::LinearGradientModeHorizontal);
    Gdiplus::Pen border(Gdiplus::Color(255, 34, 38, 44), 1.0f);
    graphics.FillPath(&brush, &fillPath);

    auto borderBounds = bounds;
    borderBounds.Inflate(-0.75f, -0.75f);
    Gdiplus::GraphicsPath borderPath;
    addRoundRect(borderPath, borderBounds, borderBounds.Width / 2.0f);
    graphics.DrawPath(&border, &borderPath);
}

void drawButtonShell(Gdiplus::Graphics& graphics,
                     const RECT& rect,
                     bool hovered,
                     bool pressed,
                     bool active,
                     bool danger) {
    auto bounds = toRectF(rect);
    if (pressed) {
        bounds.Inflate(-1.0f, -1.0f);
    }

    Gdiplus::Color fill(255, 0, 0, 0);
    Gdiplus::Color border(255, 62, 66, 74);
    if (active) {
        fill = Gdiplus::Color(255, 36, 40, 46);
        border = Gdiplus::Color(255, 112, 118, 128);
    }
    if (hovered) {
        fill = danger ? Gdiplus::Color(255, 54, 23, 26) : Gdiplus::Color(255, 42, 46, 52);
        border = danger ? Gdiplus::Color(255, 164, 64, 70)
                        : Gdiplus::Color(255, 96, 102, 112);
    }
    if (pressed) {
        fill = danger ? Gdiplus::Color(255, 74, 28, 32) : Gdiplus::Color(255, 52, 58, 65);
    }

    Gdiplus::SolidBrush brush(fill);
    Gdiplus::Pen pen(border, 1.0f);
    graphics.FillEllipse(&brush, bounds);
    graphics.DrawEllipse(&pen, bounds);
}

RECT iconRect(const RECT& rect, HWND hwnd) {
    const auto metrics = overlayMetrics(hwnd);
    const int inset = std::max(0, (metrics.buttonSize - metrics.iconSize) / 2);
    return RECT{rect.left + inset, rect.top + inset, rect.right - inset, rect.bottom - inset};
}

void drawVolumeIcon(Gdiplus::Graphics& graphics,
                    const RECT& rect,
                    HWND hwnd,
                    bool muted,
                    const Gdiplus::Color& color) {
    const RECT icon = iconRect(rect, hwnd);
    Gdiplus::SolidBrush brush(color);
    Gdiplus::Pen pen(color, 2.0f);
    pen.SetStartCap(Gdiplus::LineCapRound);
    pen.SetEndCap(Gdiplus::LineCapRound);
    pen.SetLineJoin(Gdiplus::LineJoinRound);

    Gdiplus::PointF body[] = {
        pointF(icon, 4.0f, 9.0f, 24.0f),
        pointF(icon, 8.0f, 9.0f, 24.0f),
        pointF(icon, 13.0f, 5.0f, 24.0f),
        pointF(icon, 13.0f, 19.0f, 24.0f),
        pointF(icon, 8.0f, 15.0f, 24.0f),
        pointF(icon, 4.0f, 15.0f, 24.0f),
    };
    graphics.FillPolygon(&brush, body, static_cast<INT>(std::size(body)));

    if (muted) {
        graphics.DrawLine(&pen, pointF(icon, 17.0f, 9.0f, 24.0f), pointF(icon, 22.0f, 14.0f, 24.0f));
        graphics.DrawLine(&pen, pointF(icon, 22.0f, 9.0f, 24.0f), pointF(icon, 17.0f, 14.0f, 24.0f));
        return;
    }

    const auto inner = toRectF(RECT{icon.left + (icon.right - icon.left) * 12 / 24,
                                   icon.top + (icon.bottom - icon.top) * 7 / 24,
                                   icon.left + (icon.right - icon.left) * 20 / 24,
                                   icon.top + (icon.bottom - icon.top) * 17 / 24});
    const auto outer = toRectF(RECT{icon.left + (icon.right - icon.left) * 13 / 24,
                                   icon.top + (icon.bottom - icon.top) * 4 / 24,
                                   icon.left + (icon.right - icon.left) * 24 / 24,
                                   icon.top + (icon.bottom - icon.top) * 20 / 24});
    graphics.DrawArc(&pen, inner, -45.0f, 90.0f);
    graphics.DrawArc(&pen, outer, -45.0f, 90.0f);
}

void drawMaxRestoreIcon(Gdiplus::Graphics& graphics,
                        const RECT& rect,
                        HWND hwnd,
                        bool maximized,
                        const Gdiplus::Color& color) {
    const RECT icon = iconRect(rect, hwnd);
    Gdiplus::Pen pen(color, 2.0f);
    pen.SetStartCap(Gdiplus::LineCapRound);
    pen.SetEndCap(Gdiplus::LineCapRound);
    pen.SetLineJoin(Gdiplus::LineJoinRound);

    if (maximized) {
        graphics.DrawLine(&pen, pointF(icon, 9, 4, 24), pointF(icon, 4, 4, 24));
        graphics.DrawLine(&pen, pointF(icon, 4, 4, 24), pointF(icon, 4, 9, 24));
        graphics.DrawLine(&pen, pointF(icon, 15, 4, 24), pointF(icon, 20, 4, 24));
        graphics.DrawLine(&pen, pointF(icon, 20, 4, 24), pointF(icon, 20, 9, 24));
        graphics.DrawLine(&pen, pointF(icon, 20, 15, 24), pointF(icon, 20, 20, 24));
        graphics.DrawLine(&pen, pointF(icon, 20, 20, 24), pointF(icon, 15, 20, 24));
        graphics.DrawLine(&pen, pointF(icon, 4, 15, 24), pointF(icon, 4, 20, 24));
        graphics.DrawLine(&pen, pointF(icon, 4, 20, 24), pointF(icon, 9, 20, 24));
    } else {
        graphics.DrawLine(&pen, pointF(icon, 8, 4, 24), pointF(icon, 4, 4, 24));
        graphics.DrawLine(&pen, pointF(icon, 4, 4, 24), pointF(icon, 4, 8, 24));
        graphics.DrawLine(&pen, pointF(icon, 16, 4, 24), pointF(icon, 20, 4, 24));
        graphics.DrawLine(&pen, pointF(icon, 20, 4, 24), pointF(icon, 20, 8, 24));
        graphics.DrawLine(&pen, pointF(icon, 20, 16, 24), pointF(icon, 20, 20, 24));
        graphics.DrawLine(&pen, pointF(icon, 20, 20, 24), pointF(icon, 16, 20, 24));
        graphics.DrawLine(&pen, pointF(icon, 4, 16, 24), pointF(icon, 4, 20, 24));
        graphics.DrawLine(&pen, pointF(icon, 4, 20, 24), pointF(icon, 8, 20, 24));
    }
}

void drawStopIcon(Gdiplus::Graphics& graphics,
                  const RECT& rect,
                  HWND hwnd,
                  const Gdiplus::Color& color) {
    const RECT icon = iconRect(rect, hwnd);
    Gdiplus::Pen pen(color, 2.2f);
    pen.SetStartCap(Gdiplus::LineCapRound);
    pen.SetEndCap(Gdiplus::LineCapRound);
    graphics.DrawLine(&pen, pointF(icon, 6.0f, 6.0f, 24.0f), pointF(icon, 18.0f, 18.0f, 24.0f));
    graphics.DrawLine(&pen, pointF(icon, 18.0f, 6.0f, 24.0f), pointF(icon, 6.0f, 18.0f, 24.0f));
}

void drawOpenStreamsIcon(Gdiplus::Graphics& graphics,
                         const RECT& rect,
                         HWND hwnd,
                         const Gdiplus::Color& color) {
    const RECT icon = iconRect(rect, hwnd);
    Gdiplus::SolidBrush brush(color);
    Gdiplus::PointF triangle[] = {
        pointF(icon, 8.0f, 5.0f, 24.0f),
        pointF(icon, 8.0f, 19.0f, 24.0f),
        pointF(icon, 19.0f, 12.0f, 24.0f),
    };
    graphics.FillPolygon(&brush, triangle, static_cast<INT>(std::size(triangle)));
}

void drawOverlayControls(Gdiplus::Graphics& graphics,
                         HWND hwnd,
                         const RECT& client,
                         OverlayMode mode,
                         bool muted,
                         bool maximized,
                         int hoverCommand,
                         int pressedCommand) {
    graphics.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    graphics.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHighQuality);
    drawToolbarBackground(graphics, client);
    for (const auto command : visibleOverlayCommands(mode)) {
        const RECT rect = buttonRectForCommand(hwnd, mode, command);
        const bool danger = command == kOverlayButtonStop;
        const bool active =
            command == kOverlayButtonMute ? muted
                                          : (command == kOverlayButtonMaxRestore && maximized);
        const bool hovered = hoverCommand == command;
        const auto iconColor = iconColorForButton(danger, hovered, active);
        drawButtonShell(graphics, rect, hovered, pressedCommand == command, active, danger);
        switch (command) {
        case kOverlayButtonOpenStreams:
            drawOpenStreamsIcon(graphics, rect, hwnd, iconColor);
            break;
        case kOverlayButtonMute:
            drawVolumeIcon(graphics, rect, hwnd, muted, iconColor);
            break;
        case kOverlayButtonMaxRestore:
            drawMaxRestoreIcon(graphics, rect, hwnd, maximized, iconColor);
            break;
        case kOverlayButtonStop:
            drawStopIcon(graphics, rect, hwnd, iconColor);
            break;
        default:
            break;
        }
    }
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
                                WS_CHILD | WS_CLIPSIBLINGS,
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
        const auto metrics = overlayMetrics(_hwnd);
        const auto commands = visibleOverlayCommands(_mode);
        const int width = metrics.buttonSize + metrics.paddingX * 2;
        const int gapCount = std::max<int>(0, static_cast<int>(commands.size()) - 1);
        const int height = metrics.buttonSize * static_cast<int>(commands.size()) +
                           metrics.gap * gapCount + metrics.paddingY * 2;
        const int parentWidth = parentClient.right - parentClient.left;
        const int parentHeight = parentClient.bottom - parentClient.top;
        const int x = std::max(0, parentWidth - width - metrics.rightMargin);
        const int y = std::max(0, (parentHeight - height) / 2);
        MoveWindow(_hwnd, x, y, width, height, TRUE);
        updateOverlayRegion(_hwnd, width, height);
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
        case WM_ERASEBKGND:
            return 1;
        case WM_NCHITTEST: {
            POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            ScreenToClient(hwnd, &point);
            return commandForPoint(hwnd, _mode, point) != 0 ? HTCLIENT : HTTRANSPARENT;
        }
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
            _pressedCommand = commandForPoint(hwnd, _mode, point);
            if (_pressedCommand != 0) {
                SetCapture(hwnd);
                invalidate();
            }
            return 0;
        }
        case WM_LBUTTONUP: {
            POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            const auto command = commandForPoint(hwnd, _mode, point);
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
        const auto command = commandForPoint(_hwnd, _mode, point);
        if (command != _hoverCommand) {
            _hoverCommand = command;
            invalidate();
        }
    }

    void paint(HWND hwnd) {
        PAINTSTRUCT paintStruct{};
        HDC dc = BeginPaint(hwnd, &paintStruct);
        RECT client{};
        GetClientRect(hwnd, &client);
        if (!ensureOverlayGdiplus()) {
            EndPaint(hwnd, &paintStruct);
            return;
        }
        Gdiplus::Graphics graphics(dc);
        drawOverlayControls(
            graphics, hwnd, client, _mode, _muted, _maximized, _hoverCommand, _pressedCommand);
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
                                440,
                                220,
                                parent,
                                nullptr,
                                instance,
                                this);
        return _hwnd != nullptr;
    }

    void setVisible(bool visible) {
        _visible = visible;
        if (_hwnd != nullptr) {
            ShowWindow(_hwnd, visible ? SW_SHOWNA : SW_HIDE);
        }
    }

    bool visible() const {
        return _visible;
    }

    void layout() {
        if (_hwnd != nullptr) {
            const int dpi = overlayDpi(_hwnd);
            const int targetWidth = scaleOverlayPx(440, dpi);
            const int minimumWidth = scaleOverlayPx(360, dpi);
            const int margin = scaleOverlayPx(16, dpi);
            RECT parentClient{};
            const HWND parent = GetParent(_hwnd);
            int availableHeight = scaleOverlayPx(760, dpi);
            if (parent != nullptr && GetClientRect(parent, &parentClient)) {
                availableHeight = std::max(
                    scaleOverlayPx(56, dpi),
                    static_cast<int>(parentClient.bottom - parentClient.top) - margin * 2);
            }
            chooseFontSize(availableHeight, dpi);
            const int desiredHeight = scaleOverlayPx(preferredHeightPx(), dpi);
            int width = targetWidth;
            if (parent != nullptr && GetClientRect(parent, &parentClient)) {
                const int availableWidth = std::max(
                    scaleOverlayPx(160, dpi),
                    static_cast<int>(parentClient.right - parentClient.left) - margin * 2);
                // Keep the normal panel in the 360..440 logical-pixel range;
                // for a genuinely narrow host, use all available width rather
                // than allowing the overlay to cover or extend past the HWND.
                width = availableWidth >= minimumWidth
                    ? std::min(targetWidth, availableWidth)
                    : availableWidth;
            }
            const int height = std::min(desiredHeight, availableHeight);
            SetWindowPos(_hwnd,
                         HWND_TOP,
                         margin,
                         margin,
                         width,
                         height,
                         SWP_NOACTIVATE | (_visible ? SWP_SHOWWINDOW : SWP_HIDEWINDOW));
        }
    }

    void setText(std::string text) {
        if (_text == text) {
            return;
        }
        _text = std::move(text);
        if (_hwnd != nullptr) {
            layout();
            InvalidateRect(_hwnd, nullptr, TRUE);
        }
    }

    void setFps(double fps, std::uint64_t frames) {
        std::ostringstream text;
        text << "present " << std::fixed << std::setprecision(1) << fps << " fps";
        text << "\nframes  " << frames;
        _text = text.str();
        if (_hwnd != nullptr) {
            layout();
            InvalidateRect(_hwnd, nullptr, TRUE);
        }
    }

private:
    void chooseFontSize(int availableHeight, int dpi) {
        const int logicalHeight = std::max(
            56, MulDiv(availableHeight, 96, std::max(96, dpi)));
        const auto lineCount = static_cast<int>(
            std::count(_text.begin(), _text.end(), '\n')) + 1;
        constexpr int kPaddingPx = 20;
        int fontSize = 12;
        while (fontSize > 9 &&
               kPaddingPx + lineCount * (fontSize + 2) > logicalHeight) {
            --fontSize;
        }
        _fontLogicalPx = fontSize;
    }

    int preferredHeightPx() const {
        const auto lineCount = static_cast<int>(std::count(_text.begin(), _text.end(), '\n')) + 1;
        constexpr int kPaddingPx = 20;
        constexpr int kMinHeightPx = 56;
        constexpr int kMaxHeightPx = 760;
        const int lineHeight = std::max(11, _fontLogicalPx + 2);
        return std::clamp(kPaddingPx + lineCount * lineHeight, kMinHeightPx, kMaxHeightPx);
    }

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
        if (message == WM_NCHITTEST) {
            return HTTRANSPARENT;
        }
        if (message == WM_DPICHANGED) {
            self->layout();
            InvalidateRect(hwnd, nullptr, TRUE);
            return 0;
        }
        if (message == WM_ERASEBKGND) {
            return 1;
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
        ScopedGdiObject brush(CreateSolidBrush(RGB(11, 13, 16)));
        ScopedGdiObject pen(CreatePen(PS_SOLID, 1, RGB(58, 64, 72)));
        const auto oldBrush = SelectObject(dc, brush.object);
        const auto oldPen = SelectObject(dc, pen.object);
        RoundRect(dc, client.left, client.top, client.right, client.bottom, 14, 14);
        SelectObject(dc, oldPen);
        SelectObject(dc, oldBrush);

        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(236, 241, 246));
        const int dpi = overlayDpi(hwnd);
        ScopedGdiObject font(CreateFontW(-scaleOverlayPx(_fontLogicalPx, dpi),
                                         0,
                                         0,
                                         0,
                                         FW_MEDIUM,
                                         FALSE,
                                         FALSE,
                                         FALSE,
                                         DEFAULT_CHARSET,
                                         OUT_DEFAULT_PRECIS,
                                         CLIP_DEFAULT_PRECIS,
                                         CLEARTYPE_QUALITY,
                                         DEFAULT_PITCH | FF_DONTCARE,
                                         L"Consolas"));
        const auto oldFont = SelectObject(dc, font.object);
        RECT textRect = client;
        textRect.left += scaleOverlayPx(12, dpi);
        textRect.top += scaleOverlayPx(9, dpi);
        textRect.right -= scaleOverlayPx(12, dpi);
        textRect.bottom -= scaleOverlayPx(8, dpi);
        const auto wide = widen(_text.empty() ? std::string_view("present 0.0 fps") : std::string_view(_text));
        DrawTextW(dc, wide.c_str(), -1, &textRect, DT_LEFT | DT_TOP | DT_NOPREFIX | DT_EDITCONTROL);
        SelectObject(dc, oldFont);
        EndPaint(hwnd, &paintStruct);
    }

    HWND _hwnd = nullptr;
    bool _visible = false;
    int _fontLogicalPx = 12;
    std::string _text = "present 0.0 fps";
};
