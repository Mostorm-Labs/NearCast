# Receiver touchback mode

> 2026-11-05 范围说明：这里的 mode 指本地反控 On/Off，捕获目标锁定、
> 取消/退出和队列保护仍可复用。后续以
> [Typed Input 路线图](../../implementation/TYPED_INPUT_ROADMAP.md) 为准：
> 初版只发送真实 Touch，Pen 不再隐式下放为 Touch；本地 gate 不决定线上
> Touch/Mouse 解释，且仍需对端授权、native readiness 和有效 open。

This completes the receiver opt-in required by the approved
[WebCast touchback design](2026-10-30-nearcast-webcast-touchback-design.md), sections 6 and 8.
The user requested an upper-left switch and authorized implementation here.

- Default off; local window state, never persisted or inferred from discovery.
- A separate upper-left `Touchback: Off / On` button is visible while a WebCast
  picture is present, including after the rest of the chrome fades. It remains
  reachable in fullscreen. AirPlay alone has no touchback entry.
- Native touch and pen on WebCast pictures route to their exact session, slot,
  binding and lifecycle. Each contact stays with its initial target. Mouse is
  reserved for receiver navigation in this first touch-injection profile.
- In touchback mode, picture gestures do not reveal source action popups or
  trigger layout double-click. Existing popups are suppressed. The top strip
  remains local and its controls never become remote input. Escape exits mode.
- Mode exit, focus loss, hiding/minimizing and shutdown cancel active contacts.
  Geometry/binding replacement cancels contacts before accepting a fresh Down;
  losing every WebCast picture also turns mode off. Unknown Move/Up is ignored.
- Bounded input queues never discard a Down/Up silently: overload cancels all
  active contacts. No binary wire changes or new cpp-runtime dependencies.
- Both ends still require opt-in. This receiver button does not claim sender
  authorization or native pointer injection readiness.

Approaches: an HTML-only button cannot gate native video children; a separate
fullscreen input layer blocks useful receiver controls. Use the existing native
input surfaces with a product-owned input state machine and a WebView button.
Button wording, suppressing source popups while enabled and Escape are builder
decisions to make the requested mode unambiguous and easy to leave.
