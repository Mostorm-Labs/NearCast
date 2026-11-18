# Layout mode selector

Design: [Launcher, 6790:1554](https://www.figma.com/design/VyCrgYgQadCLdj5nSjt0mJ/Launcher?node-id=6790-1554).
The product places the selector at the top left, as requested. The popup uses
the established slate matte coating rather than a second native glass layer.

- `mode-switch-complete.svg`: complete, unchanged vector export of the visible
  Figma `6790:1562` icon, root 48 × 48. Both the large contour and small square
  are in this one asset, with no CSS reconstruction.
  SHA-256: `49069806bd5a173919b2670935cc5ff1e78d984c13d754fe5391350628e307d1`.
- The entire icon slot is scaled by 1/3; the SVG root is unchanged. Its absolute
  origin is explicitly (0, 0). An automatic inline static position previously
  displaced the art 8 DIP to the right under the button's centered text style.
- The headless regression captures the actual glyph at 3× device scale and
  compares its white foreground mask with this original complete export.
- The grid and presentation previews are layout primitives from nodes
  `6790:1578` and `6790:1590`, implemented as CSS grids. The blue selected
  contour is `#439bfc`; the white preview cells are 60% opacity.
- The design's 48 px corner radius, 3 px border, 64 px padding and 48 px card
  gap become 16, 1, 21⅓ and 16 DIP. Bounds are shared with native hit testing.
- Copy uses **Grid Mode** and **Presentation Mode** as the English source.
  Simplified Chinese: 网格模式 / 演示模式. Traditional Chinese: 網格模式 / 簡報模式.
  The language follows the WebView's user language; English is the fallback.

The cast video in the reference is dynamic receiver content, not a UI asset.
