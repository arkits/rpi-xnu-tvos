// Two speech bubbles, the front one smiling. (See ../common/make-icon.swift)
import CoreGraphics

private func bubble(_ x: CGFloat, _ y: CGFloat, _ w: CGFloat, _ h: CGFloat, tail: CGFloat) -> CGPath {
    box(x, y, w, h, h * 0.42).union(polygon([(x + tail * w * 0.12, y + h * 0.30), (x + tail * w * 0.36, y + h * 0.30),
                                             (x + tail * w * 0.40, y + h * 0.70)], 12))
}

let icon = Icon(top: 0x36b3ff, bottom: 0x1d4fe0, layers: [
    { c in c.shape(bubble(150, -110, 430, 300, tail: 1), rgb(0xbfe6ff, 0.75), rgb(0x7fc0ff, 0.6), edge: 0.8) },
    { c in c.shape(bubble(-60, 30, 560, 390, tail: -1), rgb(0xffffff), rgb(0xe3eeff), shadow: 0.28) },
    { c in
        c.shape(box(-150, -20, 46, 88, 23), rgb(0x2a6cf0), rgb(0x1d4fe0))
        c.shape(box(30, -20, 46, 88, 23), rgb(0x2a6cf0), rgb(0x1d4fe0))
        let smile = CGMutablePath()
        smile.move(to: CGPoint(x: -160, y: 90))
        smile.addQuadCurve(to: CGPoint(x: 40, y: 90), control: CGPoint(x: -60, y: 190))
        c.line(smile, 34, rgb(0x2a6cf0), rgb(0x1d4fe0))
    },
])
