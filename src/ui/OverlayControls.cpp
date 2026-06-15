#include "ui/OverlayControls.h"

#include "HResult.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cctype>
#include <cstdlib>
#include <objidl.h>
#include <propidl.h>
#include <gdiplus.h>
#include <windowsx.h>

namespace {

constexpr wchar_t kOverlayControlsClassName[] = L"UsbCastReceiverOverlayControls";
constexpr int kButtonSize = 64;
constexpr int kButtonGap = 20;
constexpr int kOverlayPadding = 14;
constexpr int kOverlayRightMargin = 18;
constexpr double kPi = 3.14159265358979323846;

struct ScopedPen {
    explicit ScopedPen(HPEN value) : pen(value) {}
    ~ScopedPen() { if (pen != nullptr) { DeleteObject(pen); } }
    HPEN pen = nullptr;
};

struct ScopedBrush {
    explicit ScopedBrush(HBRUSH value) : brush(value) {}
    ~ScopedBrush() { if (brush != nullptr) { DeleteObject(brush); } }
    HBRUSH brush = nullptr;
};

RECT ButtonRectForIndex(const RECT& client, int index)
{
    const int height = client.bottom - client.top;
    const int totalHeight = kButtonSize * 3 + kButtonGap * 2;
    const int x = client.left + ((client.right - client.left) - kButtonSize) / 2;
    const int yStart = std::max(0, (height - totalHeight) / 2);
    const int y = yStart + index * (kButtonSize + kButtonGap);
    return RECT { x, y, x + kButtonSize, y + kButtonSize };
}

RECT ButtonRectForCommand(const RECT& client, int commandId)
{
    switch (commandId) {
    case ID_BTN_MUTE:
        return ButtonRectForIndex(client, 0);
    case ID_BTN_MAX_RESTORE:
        return ButtonRectForIndex(client, 1);
    case ID_BTN_STOP:
        return ButtonRectForIndex(client, 2);
    default:
        return RECT {};
    }
}

int CommandForPoint(const RECT& client, POINT point)
{
    const int commands[] = {
        ID_BTN_MUTE,
        ID_BTN_MAX_RESTORE,
        ID_BTN_STOP,
    };

    for (int commandId : commands) {
        RECT rect = ButtonRectForCommand(client, commandId);
        if (PtInRect(&rect, point)) {
            return commandId;
        }
    }

    return 0;
}

void DrawButtonShell(HDC dc, const RECT& rect, bool hovered, bool pressed, bool danger)
{
    COLORREF fill = RGB(24, 24, 24);
    COLORREF outline = RGB(86, 86, 86);
    if (hovered) {
        fill = danger ? RGB(46, 22, 22) : RGB(42, 42, 42);
        outline = danger ? RGB(170, 58, 58) : RGB(112, 112, 112);
    }
    if (pressed) {
        fill = danger ? RGB(68, 26, 26) : RGB(58, 58, 58);
        outline = danger ? RGB(230, 72, 72) : RGB(150, 150, 150);
    }

    ScopedBrush brush(CreateSolidBrush(fill));
    ScopedPen pen(CreatePen(PS_SOLID, 2, outline));
    HGDIOBJ oldBrush = SelectObject(dc, brush.brush);
    HGDIOBJ oldPen = SelectObject(dc, pen.pen);
    Ellipse(dc, rect.left, rect.top, rect.right, rect.bottom);
    SelectObject(dc, oldPen);
    SelectObject(dc, oldBrush);
}

int ScaleForButton(const RECT& rect, int value)
{
    const int size = std::max(1, static_cast<int>(rect.right - rect.left));
    return std::max(1, MulDiv(value, size, 46));
}

struct SvgPathPart {
    const char* data;
    bool fill;
    bool stroke;
    float strokeWidth;
    Gdiplus::LineCap lineCap;
};

struct SvgIcon {
    float viewBoxWidth;
    float viewBoxHeight;
    const SvgPathPart* parts;
    size_t partCount;
};

class GdiplusSession {
public:
    GdiplusSession()
    {
        Gdiplus::GdiplusStartupInput input;
        ok_ = Gdiplus::GdiplusStartup(&token_, &input, nullptr) == Gdiplus::Ok;
    }

    ~GdiplusSession()
    {
        if (ok_) {
            Gdiplus::GdiplusShutdown(token_);
        }
    }

    bool Ok() const { return ok_; }

private:
    ULONG_PTR token_ = 0;
    bool ok_ = false;
};

bool EnsureGdiplus()
{
    static GdiplusSession session;
    return session.Ok();
}

bool IsPathCommand(char ch)
{
    switch (ch) {
    case 'M':
    case 'm':
    case 'L':
    case 'l':
    case 'H':
    case 'h':
    case 'V':
    case 'v':
    case 'C':
    case 'c':
    case 'S':
    case 's':
    case 'Q':
    case 'q':
    case 'T':
    case 't':
    case 'A':
    case 'a':
    case 'Z':
    case 'z':
        return true;
    default:
        return false;
    }
}

double VectorAngle(double ux, double uy, double vx, double vy)
{
    const double dot = ux * vx + uy * vy;
    const double length = std::sqrt((ux * ux + uy * uy) * (vx * vx + vy * vy));
    if (length == 0.0) {
        return 0.0;
    }

    double value = std::max(-1.0, std::min(1.0, dot / length));
    double angle = std::acos(value);
    if (ux * vy - uy * vx < 0.0) {
        angle = -angle;
    }
    return angle;
}

class SvgPathParser {
public:
    SvgPathParser(const char* data, Gdiplus::GraphicsPath& path)
        : cursor_(data), path_(path)
    {
    }

    bool Parse()
    {
        char command = 0;
        while (true) {
            SkipSeparators();
            if (*cursor_ == '\0') {
                return true;
            }
            if (IsPathCommand(*cursor_)) {
                command = *cursor_++;
            }
            if (command == 0) {
                return false;
            }

            if (!ParseCommand(command)) {
                return false;
            }
        }
    }

private:
    void SkipSeparators()
    {
        while (*cursor_ != '\0') {
            const unsigned char ch = static_cast<unsigned char>(*cursor_);
            if (!std::isspace(ch) && *cursor_ != ',') {
                break;
            }
            ++cursor_;
        }
    }

    bool HasNumber()
    {
        SkipSeparators();
        return *cursor_ != '\0' && !IsPathCommand(*cursor_);
    }

    bool ReadNumber(double& value)
    {
        SkipSeparators();
        char* end = nullptr;
        value = std::strtod(cursor_, &end);
        if (end == cursor_) {
            return false;
        }
        cursor_ = end;
        return true;
    }

    bool ReadPoint(double& x, double& y)
    {
        return ReadNumber(x) && ReadNumber(y);
    }

    static Gdiplus::PointF Point(double x, double y)
    {
        return Gdiplus::PointF(static_cast<Gdiplus::REAL>(x), static_cast<Gdiplus::REAL>(y));
    }

    void MoveTo(double x, double y)
    {
        path_.StartFigure();
        currentX_ = startX_ = x;
        currentY_ = startY_ = y;
        ResetControls();
    }

    void LineTo(double x, double y)
    {
        path_.AddLine(Point(currentX_, currentY_), Point(x, y));
        currentX_ = x;
        currentY_ = y;
        ResetControls();
    }

    void CubicTo(double c1x, double c1y, double c2x, double c2y, double x, double y)
    {
        path_.AddBezier(Point(currentX_, currentY_), Point(c1x, c1y), Point(c2x, c2y), Point(x, y));
        currentX_ = x;
        currentY_ = y;
        lastCubicX_ = c2x;
        lastCubicY_ = c2y;
        hasLastCubic_ = true;
        hasLastQuadratic_ = false;
    }

    void QuadraticTo(double cx, double cy, double x, double y)
    {
        const double c1x = currentX_ + (2.0 / 3.0) * (cx - currentX_);
        const double c1y = currentY_ + (2.0 / 3.0) * (cy - currentY_);
        const double c2x = x + (2.0 / 3.0) * (cx - x);
        const double c2y = y + (2.0 / 3.0) * (cy - y);
        path_.AddBezier(Point(currentX_, currentY_), Point(c1x, c1y), Point(c2x, c2y), Point(x, y));
        currentX_ = x;
        currentY_ = y;
        lastQuadraticX_ = cx;
        lastQuadraticY_ = cy;
        hasLastQuadratic_ = true;
        hasLastCubic_ = false;
    }

    void ArcTo(double rx, double ry, double rotationDegrees, bool largeArc, bool sweep, double x, double y)
    {
        rx = std::abs(rx);
        ry = std::abs(ry);
        if (rx == 0.0 || ry == 0.0 || (currentX_ == x && currentY_ == y)) {
            LineTo(x, y);
            return;
        }

        const double phi = rotationDegrees * kPi / 180.0;
        const double cosPhi = std::cos(phi);
        const double sinPhi = std::sin(phi);
        const double dx2 = (currentX_ - x) / 2.0;
        const double dy2 = (currentY_ - y) / 2.0;
        const double x1p = cosPhi * dx2 + sinPhi * dy2;
        const double y1p = -sinPhi * dx2 + cosPhi * dy2;

        const double lambda = (x1p * x1p) / (rx * rx) + (y1p * y1p) / (ry * ry);
        if (lambda > 1.0) {
            const double scale = std::sqrt(lambda);
            rx *= scale;
            ry *= scale;
        }

        const double rx2 = rx * rx;
        const double ry2 = ry * ry;
        const double x1p2 = x1p * x1p;
        const double y1p2 = y1p * y1p;
        const double denominator = rx2 * y1p2 + ry2 * x1p2;
        if (denominator == 0.0 || std::abs(rotationDegrees) > 0.001) {
            LineTo(x, y);
            return;
        }

        const double sign = largeArc == sweep ? -1.0 : 1.0;
        const double factor = sign * std::sqrt(std::max(0.0, (rx2 * ry2 - rx2 * y1p2 - ry2 * x1p2) / denominator));
        const double cxp = factor * rx * y1p / ry;
        const double cyp = factor * -ry * x1p / rx;
        const double cx = cosPhi * cxp - sinPhi * cyp + (currentX_ + x) / 2.0;
        const double cy = sinPhi * cxp + cosPhi * cyp + (currentY_ + y) / 2.0;

        const double startAngle = VectorAngle(1.0, 0.0, (x1p - cxp) / rx, (y1p - cyp) / ry);
        double sweepAngle = VectorAngle(
            (x1p - cxp) / rx,
            (y1p - cyp) / ry,
            (-x1p - cxp) / rx,
            (-y1p - cyp) / ry);
        if (!sweep && sweepAngle > 0.0) {
            sweepAngle -= 2.0 * kPi;
        } else if (sweep && sweepAngle < 0.0) {
            sweepAngle += 2.0 * kPi;
        }

        path_.AddArc(
            static_cast<Gdiplus::REAL>(cx - rx),
            static_cast<Gdiplus::REAL>(cy - ry),
            static_cast<Gdiplus::REAL>(rx * 2.0),
            static_cast<Gdiplus::REAL>(ry * 2.0),
            static_cast<Gdiplus::REAL>(startAngle * 180.0 / kPi),
            static_cast<Gdiplus::REAL>(sweepAngle * 180.0 / kPi));
        currentX_ = x;
        currentY_ = y;
        ResetControls();
    }

    void Close()
    {
        path_.CloseFigure();
        currentX_ = startX_;
        currentY_ = startY_;
        ResetControls();
    }

    void ResetControls()
    {
        hasLastCubic_ = false;
        hasLastQuadratic_ = false;
    }

    bool ParseCommand(char command)
    {
        const bool relative = command >= 'a' && command <= 'z';
        switch (command) {
        case 'M':
        case 'm':
            return ParseMove(relative);
        case 'L':
        case 'l':
            return ParseLines(relative);
        case 'H':
        case 'h':
            return ParseHorizontal(relative);
        case 'V':
        case 'v':
            return ParseVertical(relative);
        case 'C':
        case 'c':
            return ParseCubics(relative);
        case 'S':
        case 's':
            return ParseSmoothCubics(relative);
        case 'Q':
        case 'q':
            return ParseQuadratics(relative);
        case 'T':
        case 't':
            return ParseSmoothQuadratics(relative);
        case 'A':
        case 'a':
            return ParseArcs(relative);
        case 'Z':
        case 'z':
            Close();
            return true;
        default:
            return false;
        }
    }

    bool ParseMove(bool relative)
    {
        double x = 0.0;
        double y = 0.0;
        if (!ReadPoint(x, y)) {
            return false;
        }
        if (relative) {
            x += currentX_;
            y += currentY_;
        }
        MoveTo(x, y);

        while (HasNumber()) {
            if (!ReadPoint(x, y)) {
                return false;
            }
            if (relative) {
                x += currentX_;
                y += currentY_;
            }
            LineTo(x, y);
        }
        return true;
    }

    bool ParseLines(bool relative)
    {
        while (HasNumber()) {
            double x = 0.0;
            double y = 0.0;
            if (!ReadPoint(x, y)) {
                return false;
            }
            if (relative) {
                x += currentX_;
                y += currentY_;
            }
            LineTo(x, y);
        }
        return true;
    }

    bool ParseHorizontal(bool relative)
    {
        while (HasNumber()) {
            double x = 0.0;
            if (!ReadNumber(x)) {
                return false;
            }
            LineTo(relative ? currentX_ + x : x, currentY_);
        }
        return true;
    }

    bool ParseVertical(bool relative)
    {
        while (HasNumber()) {
            double y = 0.0;
            if (!ReadNumber(y)) {
                return false;
            }
            LineTo(currentX_, relative ? currentY_ + y : y);
        }
        return true;
    }

    bool ParseCubics(bool relative)
    {
        while (HasNumber()) {
            double c1x = 0.0;
            double c1y = 0.0;
            double c2x = 0.0;
            double c2y = 0.0;
            double x = 0.0;
            double y = 0.0;
            if (!ReadPoint(c1x, c1y) || !ReadPoint(c2x, c2y) || !ReadPoint(x, y)) {
                return false;
            }
            if (relative) {
                c1x += currentX_;
                c1y += currentY_;
                c2x += currentX_;
                c2y += currentY_;
                x += currentX_;
                y += currentY_;
            }
            CubicTo(c1x, c1y, c2x, c2y, x, y);
        }
        return true;
    }

    bool ParseSmoothCubics(bool relative)
    {
        while (HasNumber()) {
            double c1x = hasLastCubic_ ? 2.0 * currentX_ - lastCubicX_ : currentX_;
            double c1y = hasLastCubic_ ? 2.0 * currentY_ - lastCubicY_ : currentY_;
            double c2x = 0.0;
            double c2y = 0.0;
            double x = 0.0;
            double y = 0.0;
            if (!ReadPoint(c2x, c2y) || !ReadPoint(x, y)) {
                return false;
            }
            if (relative) {
                c2x += currentX_;
                c2y += currentY_;
                x += currentX_;
                y += currentY_;
            }
            CubicTo(c1x, c1y, c2x, c2y, x, y);
        }
        return true;
    }

    bool ParseQuadratics(bool relative)
    {
        while (HasNumber()) {
            double cx = 0.0;
            double cy = 0.0;
            double x = 0.0;
            double y = 0.0;
            if (!ReadPoint(cx, cy) || !ReadPoint(x, y)) {
                return false;
            }
            if (relative) {
                cx += currentX_;
                cy += currentY_;
                x += currentX_;
                y += currentY_;
            }
            QuadraticTo(cx, cy, x, y);
        }
        return true;
    }

    bool ParseSmoothQuadratics(bool relative)
    {
        while (HasNumber()) {
            double cx = hasLastQuadratic_ ? 2.0 * currentX_ - lastQuadraticX_ : currentX_;
            double cy = hasLastQuadratic_ ? 2.0 * currentY_ - lastQuadraticY_ : currentY_;
            double x = 0.0;
            double y = 0.0;
            if (!ReadPoint(x, y)) {
                return false;
            }
            if (relative) {
                x += currentX_;
                y += currentY_;
            }
            QuadraticTo(cx, cy, x, y);
        }
        return true;
    }

    bool ParseArcs(bool relative)
    {
        while (HasNumber()) {
            double rx = 0.0;
            double ry = 0.0;
            double rotation = 0.0;
            double largeArc = 0.0;
            double sweep = 0.0;
            double x = 0.0;
            double y = 0.0;
            if (!ReadNumber(rx) || !ReadNumber(ry) || !ReadNumber(rotation) ||
                !ReadNumber(largeArc) || !ReadNumber(sweep) || !ReadPoint(x, y)) {
                return false;
            }
            if (relative) {
                x += currentX_;
                y += currentY_;
            }
            ArcTo(rx, ry, rotation, largeArc != 0.0, sweep != 0.0, x, y);
        }
        return true;
    }

    const char* cursor_ = nullptr;
    Gdiplus::GraphicsPath& path_;
    double currentX_ = 0.0;
    double currentY_ = 0.0;
    double startX_ = 0.0;
    double startY_ = 0.0;
    double lastCubicX_ = 0.0;
    double lastCubicY_ = 0.0;
    double lastQuadraticX_ = 0.0;
    double lastQuadraticY_ = 0.0;
    bool hasLastCubic_ = false;
    bool hasLastQuadratic_ = false;
};

constexpr char kVolumeBodyPath[] = R"(M31.23 11.2419C31.3966 11.2392 31.562 11.2699 31.7165 11.332C31.8711 11.3942 32.0117 11.4866 32.13 11.6039C32.2483 11.7212 32.342 11.8609 32.4055 12.0149C32.4691 12.1689 32.5012 12.334 32.5 12.5006V47.5006C32.5 47.6665 32.467 47.8307 32.403 47.9836C32.3389 48.1366 32.245 48.2753 32.1268 48.3917C32.0086 48.508 31.8685 48.5996 31.7145 48.6613C31.5605 48.7229 31.3958 48.7533 31.23 48.7506C30.9655 48.7487 30.7093 48.658 30.5025 48.4931L20.915 41.3456L19.915 40.5956H10C9.83585 40.5956 9.6733 40.5633 9.52165 40.5005C9.36999 40.4377 9.23219 40.3456 9.11612 40.2295C9.00004 40.1134 8.90797 39.9756 8.84515 39.824C8.78233 39.6723 8.75 39.5098 8.75 39.3456V20.6406C8.75 20.4765 8.78233 20.3139 8.84515 20.1623C8.90797 20.0106 9.00004 19.8728 9.11612 19.7567C9.23219 19.6407 9.36999 19.5486 9.52165 19.4858C9.6733 19.423 9.83585 19.3906 10 19.3906H19.9175L20.9175 18.6406L30.505 11.4919C30.7122 11.3276 30.9681 11.237 31.2325 11.2344M31.2325 7.48438C30.1597 7.48563 29.1165 7.83671 28.2612 8.48438L18.6737 15.6331H10C8.675 15.6331 7.40418 16.159 6.46667 17.0954C5.52917 18.0317 5.00166 19.3019 5 20.6269V39.3444C5.00199 40.6692 5.52965 41.939 6.46712 42.8751C7.40458 43.8111 8.67522 44.3369 10 44.3369H18.6712L28.2587 51.4856C29.114 52.1333 30.1572 52.4844 31.23 52.4856C31.887 52.4883 32.5381 52.3614 33.1461 52.1122C33.7541 51.863 34.3069 51.4965 34.7732 51.0335C35.2394 50.5706 35.6098 50.0203 35.8632 49.4141C36.1166 48.8079 36.248 48.1577 36.25 47.5006V12.5006C36.25 11.8423 36.12 11.1905 35.8675 10.5826C35.615 9.97464 35.2449 9.42256 34.7785 8.958C34.3121 8.49345 33.7585 8.12557 33.1496 7.87547C32.5406 7.62538 31.8883 7.49799 31.23 7.50063L31.2325 7.48438Z)";
constexpr char kVolumeWavePath[] = R"(M55.0098 30.0009C55.0043 27.0906 54.4238 24.21 53.3017 21.5247C52.1796 18.8394 50.5379 16.4023 48.4711 14.3534C48.2806 14.1663 48.0545 14.0195 47.8062 13.9217C47.5578 13.8239 47.2923 13.777 47.0255 13.7839C46.7586 13.7907 46.4959 13.8512 46.2529 13.9618C46.0099 14.0723 45.7916 14.2305 45.6111 14.4271C45.2919 14.7769 45.1209 15.2369 45.1342 15.7103C45.1475 16.1836 45.344 16.6333 45.6823 16.9646C47.4068 18.6694 48.7759 20.6994 49.7103 22.937C50.6447 25.1746 51.1259 27.5754 51.1259 30.0002C51.1259 32.4251 50.6447 34.8259 49.7103 37.0635C48.7759 39.3011 47.4068 41.3311 45.6823 43.0359C45.344 43.3672 45.1475 43.8169 45.1342 44.2902C45.1209 44.7636 45.2919 45.2236 45.6111 45.5734C45.7918 45.77 46.0101 45.9283 46.2532 46.0388C46.4963 46.1493 46.7591 46.2098 47.0261 46.2167C47.293 46.2236 47.5586 46.1767 47.8071 46.0789C48.0555 45.981 48.2818 45.8342 48.4723 45.6471C50.5386 43.5981 52.1798 41.1611 53.3017 38.4761C54.4236 35.791 55.0041 32.9109 55.0098 30.0009ZM40.4723 20.1084C40.1627 20.4527 39.9938 20.9009 39.9991 21.364C40.0045 21.827 40.1836 22.2712 40.5011 22.6084C42.3399 24.6309 43.3587 27.2662 43.3587 29.9996C43.3587 32.7331 42.3399 35.3684 40.5011 37.3909C40.1842 37.7283 40.0054 38.1724 40 38.6353C39.9947 39.0982 40.1633 39.5462 40.4723 39.8909C40.6529 40.0911 40.8726 40.2521 41.1179 40.3639C41.3632 40.4757 41.6289 40.5359 41.8985 40.5408C42.168 40.5457 42.4357 40.4953 42.6849 40.3925C42.9341 40.2897 43.1596 40.1368 43.3473 39.9434C45.8499 37.2365 47.2399 33.6855 47.2399 29.999C47.2399 26.3125 45.8499 22.7615 43.3473 20.0546C43.1599 19.8608 42.9347 19.7076 42.6857 19.6044C42.4367 19.5012 42.1691 19.4502 41.8995 19.4547C41.63 19.4592 41.3642 19.5189 41.1187 19.6303C40.8732 19.7416 40.6532 19.9022 40.4723 20.1021V20.1084Z)";
constexpr char kMuteSlashPathA[] = R"(M41.5 22L52.5 38)";
constexpr char kMuteSlashPathB[] = R"(M52.5 22L41.5 38)";
constexpr char kFullscreenPath[] = R"(m160 96l192 .3a32 32 0 0 1 0 64l-192-.2V352a32 32 0 0 1-64 0V96zm0 832H96V672a32 32 0 1 1 64 0v192l192-.3a32 32 0 1 1 0 64zM864 96h64v256a32 32 0 1 1-64 0V160l-192 .3a32 32 0 1 1 0-64zm0 832l-192-.3a32 32 0 0 1 0-64l192 .2V672a32 32 0 1 1 64 0v256z)";
constexpr char kExitFullscreenPathA[] = R"(M352 159.9v70.5a352 352 0 1 0 320 0v-70.5A416.1 416.1 0 0 1 512 960a416 416 0 0 1-160-800.1)";
constexpr char kExitFullscreenPathB[] = R"(M512 64q32 0 32 32v320q0 32-32 32t-32-32V96q0-32 32-32)";
constexpr char kClosePath[] = R"(M248.87296 150.9376a61.68576 61.68576 0 0 1 84.09088 17.6128 58.5728 58.5728 0 0 1-18.0224 82.1248c-165.4784 108.05248-209.92 326.656-99.28704 488.2432 110.67392 161.62816 334.52032 205.04576 499.99872 96.99328 165.4784-108.05248 209.92-326.656 99.28704-488.28416a356.352 356.352 0 0 0-99.28704-96.95232 57.71264 57.71264 0 0 1 2.78528-82.944 61.15328 61.15328 0 0 1 65.1264-10.93632c219.05408 146.35008 275.12832 438.43584 125.25568 652.36992-149.9136 213.93408-448.9216 268.6976-668.0576 122.34752C21.79072 785.16224-34.32448 493.07648 115.5072 279.1424a475.46368 475.46368 0 0 1 133.36576-127.63136v-0.57344zM512 15.9744c33.1776 0 60.08832 26.2144 60.08832 58.65472V543.9488c0 32.39936-26.91072 58.69568-60.08832 58.69568s-60.08832-26.29632-60.08832-58.69568V74.67008c0-32.39936 26.91072-58.65472 60.08832-58.65472z)";

constexpr SvgPathPart kVolumeParts[] = {
    { kVolumeBodyPath, true, false, 0.0f, Gdiplus::LineCapFlat },
    { kVolumeWavePath, true, false, 0.0f, Gdiplus::LineCapFlat },
};
constexpr SvgPathPart kMuteParts[] = {
    { kVolumeBodyPath, true, false, 0.0f, Gdiplus::LineCapFlat },
    { kMuteSlashPathA, false, true, 4.0f, Gdiplus::LineCapRound },
    { kMuteSlashPathB, false, true, 4.0f, Gdiplus::LineCapRound },
};
constexpr SvgPathPart kFullscreenParts[] = {
    { kFullscreenPath, true, false, 0.0f, Gdiplus::LineCapFlat },
};
constexpr SvgPathPart kExitFullscreenParts[] = {
    { kExitFullscreenPathA, true, false, 0.0f, Gdiplus::LineCapFlat },
    { kExitFullscreenPathB, true, false, 0.0f, Gdiplus::LineCapFlat },
};
constexpr SvgPathPart kCloseParts[] = {
    { kClosePath, true, false, 0.0f, Gdiplus::LineCapFlat },
};

constexpr SvgIcon kVolumeIcon = { 60.0f, 60.0f, kVolumeParts, ARRAYSIZE(kVolumeParts) };
constexpr SvgIcon kMuteIcon = { 60.0f, 60.0f, kMuteParts, ARRAYSIZE(kMuteParts) };
constexpr SvgIcon kFullscreenIcon = { 1024.0f, 1024.0f, kFullscreenParts, ARRAYSIZE(kFullscreenParts) };
constexpr SvgIcon kExitFullscreenIcon = { 1024.0f, 1024.0f, kExitFullscreenParts, ARRAYSIZE(kExitFullscreenParts) };
constexpr SvgIcon kCloseIcon = { 1024.0f, 1024.0f, kCloseParts, ARRAYSIZE(kCloseParts) };

void DrawSvgIcon(HDC dc, const RECT& rect, const SvgIcon& icon, Gdiplus::Color color)
{
    if (!EnsureGdiplus()) {
        return;
    }

    const float iconSize = static_cast<float>(ScaleForButton(rect, 32));
    const float scale = iconSize / std::max(icon.viewBoxWidth, icon.viewBoxHeight);
    const float x = static_cast<float>(rect.left + rect.right) * 0.5f - icon.viewBoxWidth * scale * 0.5f;
    const float y = static_cast<float>(rect.top + rect.bottom) * 0.5f - icon.viewBoxHeight * scale * 0.5f;
    Gdiplus::Matrix transform(scale, 0.0f, 0.0f, scale, x, y);

    Gdiplus::Graphics graphics(dc);
    graphics.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    graphics.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHighQuality);

    for (size_t i = 0; i < icon.partCount; ++i) {
        Gdiplus::GraphicsPath path(Gdiplus::FillModeWinding);
        SvgPathParser parser(icon.parts[i].data, path);
        if (!parser.Parse()) {
            Log::Write(L"Failed to parse SVG icon path index=%zu", i);
            continue;
        }

        path.Transform(&transform);
        if (icon.parts[i].fill) {
            Gdiplus::SolidBrush brush(color);
            graphics.FillPath(&brush, &path);
        }
        if (icon.parts[i].stroke) {
            Gdiplus::Pen pen(color, std::max(1.0f, icon.parts[i].strokeWidth * scale));
            pen.SetStartCap(icon.parts[i].lineCap);
            pen.SetEndCap(icon.parts[i].lineCap);
            pen.SetLineJoin(Gdiplus::LineJoinRound);
            graphics.DrawPath(&pen, &path);
        }
    }
}

void DrawAudioIcon(HDC dc, const RECT& rect, bool muted)
{
    DrawSvgIcon(dc, rect, muted ? kMuteIcon : kVolumeIcon, Gdiplus::Color(255, 245, 245, 245));
}

void DrawFullscreenIcon(HDC dc, const RECT& rect, bool maximized)
{
    DrawSvgIcon(dc, rect, maximized ? kExitFullscreenIcon : kFullscreenIcon, Gdiplus::Color(255, 245, 245, 245));
}

void DrawPowerIcon(HDC dc, const RECT& rect)
{
    DrawSvgIcon(dc, rect, kCloseIcon, Gdiplus::Color(255, 216, 30, 6));
}

HRESULT RegisterOverlayClass(HINSTANCE instance)
{
    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = OverlayControls::WindowProc;
    wc.hInstance = instance;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = nullptr;
    wc.lpszClassName = kOverlayControlsClassName;

    if (RegisterClassExW(&wc) == 0) {
        const DWORD error = GetLastError();
        if (error != ERROR_CLASS_ALREADY_EXISTS) {
            const HRESULT hr = HRESULT_FROM_WIN32(error);
            LogHResult(L"RegisterClassExW(overlay controls)", hr);
            return hr;
        }
    }

    return S_OK;
}

void UpdateOverlayRegion(HWND hwnd, int width, int height)
{
    HRGN combinedRegion = CreateRectRgn(0, 0, 0, 0);
    if (combinedRegion == nullptr) {
        LogHResult(L"CreateRectRgn(overlay controls)", HResultFromLastError());
        return;
    }

    RECT client = {};
    client.right = width;
    client.bottom = height;
    const int commands[] = {
        ID_BTN_MUTE,
        ID_BTN_MAX_RESTORE,
        ID_BTN_STOP,
    };

    for (int commandId : commands) {
        const RECT rect = ButtonRectForCommand(client, commandId);
        HRGN buttonRegion = CreateEllipticRgn(rect.left, rect.top, rect.right + 1, rect.bottom + 1);
        if (buttonRegion == nullptr) {
            LogHResult(L"CreateEllipticRgn(overlay controls)", HResultFromLastError());
            continue;
        }

        CombineRgn(combinedRegion, combinedRegion, buttonRegion, RGN_OR);
        DeleteObject(buttonRegion);
    }

    if (SetWindowRgn(hwnd, combinedRegion, TRUE) == 0) {
        LogHResult(L"SetWindowRgn(overlay controls)", HResultFromLastError());
        DeleteObject(combinedRegion);
    }
}

} // namespace

HRESULT OverlayControls::Create(HWND parent, HINSTANCE instance)
{
    Log::Checkpoint(L"OverlayControls::Create begin parent=0x%p", parent);
    parent_ = parent;

    RETURN_IF_FAILED_LOG(RegisterOverlayClass(instance), L"RegisterOverlayClass");
    Log::Checkpoint(L"CreateWindowExW(overlay controls)");

    hwnd_ = CreateWindowExW(
        0,
        kOverlayControlsClassName,
        nullptr,
        WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS,
        0,
        0,
        0,
        0,
        parent,
        nullptr,
        instance,
        this);
    if (hwnd_ == nullptr) {
        const HRESULT hr = HResultFromLastError();
        LogHResult(L"CreateWindowExW(overlay controls)", hr);
        return hr;
    }
    Log::Write(L"Overlay controls window handle created: hwnd=0x%p parent=0x%p", hwnd_, parent_);

    return S_OK;
}

void OverlayControls::Layout(const RECT& client)
{
    if (hwnd_ == nullptr) {
        return;
    }

    const int clientWidth = client.right - client.left;
    const int clientHeight = client.bottom - client.top;
    const int desiredWidth = kButtonSize + kOverlayPadding * 2;
    const int desiredHeight = kButtonSize * 3 + kButtonGap * 2 + kOverlayPadding * 2;
    const int width = std::min(desiredWidth, std::max(0, clientWidth));
    const int height = std::min(desiredHeight, std::max(0, clientHeight));
    const int x = std::max(0, clientWidth - width - kOverlayRightMargin);
    const int y = std::max(0, (clientHeight - height) / 2);

    static UINT loggedLayoutCount = 0;
    if (loggedLayoutCount < 8) {
        ++loggedLayoutCount;
        Log::Write(L"OverlayControls::Layout #%u: parentClient=%dx%d overlay=(%d,%d %dx%d)",
            loggedLayoutCount,
            clientWidth,
            clientHeight,
            x,
            y,
            width,
            height);
    }

    MoveWindow(hwnd_, x, y, width, height, TRUE);
    UpdateOverlayRegion(hwnd_, width, height);
    SetWindowPos(hwnd_, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
}

void OverlayControls::UpdateMuted(bool muted)
{
    muted_ = muted;
    Invalidate();
}

void OverlayControls::UpdateMaximized(bool maximized)
{
    maximized_ = maximized;
    Invalidate();
}

LRESULT CALLBACK OverlayControls::WindowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam)
{
    OverlayControls* self = nullptr;

    if (message == WM_NCCREATE) {
        auto* createStruct = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = static_cast<OverlayControls*>(createStruct->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->hwnd_ = hwnd;
    } else {
        self = reinterpret_cast<OverlayControls*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }

    if (self != nullptr) {
        return self->HandleMessage(hwnd, message, wParam, lParam);
    }

    return DefWindowProcW(hwnd, message, wParam, lParam);
}

LRESULT OverlayControls::HandleMessage(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam)
{
    switch (message) {
    case WM_NCHITTEST: {
        POINT point = { GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
        ScreenToClient(hwnd_, &point);
        return HitTest(point) != 0 ? HTCLIENT : HTTRANSPARENT;
    }

    case WM_ERASEBKGND:
        return 1;

    case WM_PAINT: {
        PAINTSTRUCT paint = {};
        HDC dc = BeginPaint(hwnd, &paint);
        static bool firstPaintLogged = false;
        if (!firstPaintLogged) {
            firstPaintLogged = true;
            Log::Write(L"Overlay controls first WM_PAINT: hwnd=0x%p hdc=0x%p rcPaint=(%ld,%ld)-(%ld,%ld)",
                hwnd,
                dc,
                paint.rcPaint.left,
                paint.rcPaint.top,
                paint.rcPaint.right,
                paint.rcPaint.bottom);
        }
        Paint(dc);
        EndPaint(hwnd, &paint);
        return 0;
    }

    case WM_SETCURSOR:
        SetCursor(LoadCursorW(nullptr, IDC_HAND));
        return TRUE;

    case WM_MOUSEMOVE: {
        POINT point = { GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
        const int hoverCommandId = HitTest(point);
        if (hoverCommandId != hoverCommandId_) {
            hoverCommandId_ = hoverCommandId;
            Invalidate();
        }

        if (!trackingMouse_) {
            TRACKMOUSEEVENT track = {};
            track.cbSize = sizeof(track);
            track.dwFlags = TME_LEAVE;
            track.hwndTrack = hwnd_;
            if (TrackMouseEvent(&track)) {
                trackingMouse_ = true;
            }
        }
        return 0;
    }

    case WM_MOUSELEAVE:
        trackingMouse_ = false;
        hoverCommandId_ = 0;
        Invalidate();
        return 0;

    case WM_LBUTTONDOWN: {
        POINT point = { GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
        pressedCommandId_ = HitTest(point);
        if (pressedCommandId_ != 0) {
            SetCapture(hwnd_);
            Invalidate();
        }
        return 0;
    }

    case WM_LBUTTONUP: {
        POINT point = { GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
        const int releasedCommandId = HitTest(point);
        const int clickedCommandId = pressedCommandId_;
        pressedCommandId_ = 0;
        if (GetCapture() == hwnd_) {
            ReleaseCapture();
        }
        Invalidate();

        if (clickedCommandId != 0 && clickedCommandId == releasedCommandId && parent_ != nullptr) {
            SendMessageW(
                parent_,
                WM_COMMAND,
                MAKEWPARAM(static_cast<WORD>(clickedCommandId), BN_CLICKED),
                reinterpret_cast<LPARAM>(hwnd_));
        }
        return 0;
    }

    case WM_CAPTURECHANGED:
        pressedCommandId_ = 0;
        Invalidate();
        return 0;

    case WM_NCDESTROY:
        hwnd_ = nullptr;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        return DefWindowProcW(hwnd, message, wParam, lParam);

    default:
        break;
    }

    return DefWindowProcW(hwnd, message, wParam, lParam);
}

void OverlayControls::Paint(HDC dc)
{
    RECT client = {};
    GetClientRect(hwnd_, &client);

    const int commands[] = {
        ID_BTN_MUTE,
        ID_BTN_MAX_RESTORE,
        ID_BTN_STOP,
    };

    SetBkMode(dc, TRANSPARENT);
    for (int commandId : commands) {
        const RECT rect = ButtonRectForCommand(client, commandId);
        const bool danger = commandId == ID_BTN_STOP;
        DrawButtonShell(dc, rect, hoverCommandId_ == commandId, pressedCommandId_ == commandId, danger);

        switch (commandId) {
        case ID_BTN_MUTE:
            DrawAudioIcon(dc, rect, muted_);
            break;
        case ID_BTN_MAX_RESTORE:
            DrawFullscreenIcon(dc, rect, maximized_);
            break;
        case ID_BTN_STOP:
            DrawPowerIcon(dc, rect);
            break;
        default:
            break;
        }
    }
}

int OverlayControls::HitTest(POINT point) const
{
    RECT client = {};
    GetClientRect(hwnd_, &client);
    return CommandForPoint(client, point);
}

void OverlayControls::Invalidate()
{
    if (hwnd_ != nullptr) {
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
}
