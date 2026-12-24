// A chip, and its pulse. (See ../common/make-icon.swift)
import CoreGraphics

let icon = Icon(top: 0x2b3a44, bottom: 0x0b1216, glow: 0x4dffb0, behind: { c in
    // traces of a circuit board, from the chip's pins outwards
    c.setStrokeColor(rgb(0x5ce6ae, 0.16)); c.setLineWidth(9); c.setLineJoin(.round)
    for side in [-1, 1] as [CGFloat] {
        for (y, bend) in [(-120, -130), (-40, -50), (40, 50), (120, 130)] as [(CGFloat, CGFloat)] {
            c.move(to: CGPoint(x: side * 230, y: y))
            c.addLine(to: CGPoint(x: side * 380, y: y))
            c.addLine(to: CGPoint(x: side * (380 + abs(bend)), y: y + bend))
            c.addLine(to: CGPoint(x: side * 700, y: y + bend))
        }
    }
    c.strokePath()
}, shelved: false, layers: [
    { c in
        for i in 0..<4 {
            let at = CGFloat(i) * 84 - 126
            for s in [-1, 1] as [CGFloat] {
                c.shape(box(s * 236, at, 76, 34, 13), rgb(0xc8d6dc), rgb(0x8fa3ad))
                c.shape(box(at, s * 236, 34, 76, 13), rgb(0xc8d6dc), rgb(0x8fa3ad))
            }
        }
        c.shape(box(0, 0, 430, 430, 64), rgb(0x55666f), rgb(0x27343b), edge: 0.55, shadow: 0.5)
        c.shape(box(0, 0, 322, 322, 34), rgb(0x141d22), rgb(0x1d2a30))
    },
    { c in
        let p = CGMutablePath()
        p.addLines(between: [(-330, 20), (-130, 20), (-84, -46), (-22, 128), (48, -128), (100, 20), (330, 20)].map { CGPoint(x: $0.0, y: $0.1) })
        c.line(p, 34, rgb(0x9dffd2), rgb(0x1fd68a), shadow: 0.45)
    },
])
