# Layout mode selector

Design: [Launcher, 6790:1554](https://www.figma.com/design/VyCrgYgQadCLdj5nSjt0mJ/Launcher?node-id=6790-1554).
The product places the selector at the top left, as requested. The popup uses
the established slate matte coating rather than a second native glass layer.

- `mode-switch.svg`: original Figma `6790:1603` asset, root 40 × 40.
  SHA-256: `d652dee3dd6c9bf1057b60bc7aafcb85e268f07a7b38351919a7fcdff773cf66`.
- The surrounding 48 × 48 icon slot also contains the design's small outlined
  rectangle at (4, 25.34), 18.666 × 18.666, 4 px border and 4 px radius.
- The entire icon slot is scaled by 1/3; the downloaded SVG root is unchanged.
- The grid and presentation previews are layout primitives from nodes
  `6790:1578` and `6790:1590`, implemented as CSS grids. The blue selected
  contour is `#439bfc`; the white preview cells are 60% opacity.
- The design's 48 px corner radius, 3 px border, 64 px padding and 48 px card
  gap become 16, 1, 21⅓ and 16 DIP. Bounds are shared with native hit testing.
- Copy uses **Grid Mode** and **Presentation Mode** as the English source.
  Simplified Chinese: 网格模式 / 演示模式. Traditional Chinese: 網格模式 / 簡報模式.
  The language follows the WebView's user language; English is the fallback.

The cast video in the reference is dynamic receiver content, not a UI asset.
