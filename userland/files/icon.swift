// A folder with sheets of paper in it, and a network on it. (See ../common/make-icon.swift)
import CoreGraphics

let icon = Icon(top: 0xffb340, bottom: 0xf0660a, layers: [
    { c in
        c.shape(box(-150, -186, 250, 120, 40).union(box(0, -20, 600, 400, 52)), rgb(0xffe2b8), rgb(0xf7b56a), shadow: 0.22)
        c.shape(box(0, -70, 520, 260, 26), rgb(0xffffff), rgb(0xf4ede4))
        c.shape(box(0, -40, 550, 260, 26), rgb(0xfffdfa), rgb(0xe9dfd2), shadow: 0.12)
    },
    { c in c.shape(box(0, 60, 640, 340, 56), rgb(0xffffff), rgb(0xffe9cf), shadow: 0.26) },
    { c in
        let wires = CGMutablePath()
        for x in [-130, 0, 130] as [CGFloat] {
            wires.move(to: CGPoint(x: 0, y: -10)); wires.addLine(to: CGPoint(x: 0, y: 62))
            wires.addLine(to: CGPoint(x: x, y: 62)); wires.addLine(to: CGPoint(x: x, y: 130))
        }
        c.line(wires, 20, rgb(0xff9a2e), rgb(0xf0660a))
        c.shape(disc(0, -10, 42), rgb(0xffa53a), rgb(0xf58420))
        for x in [-130, 0, 130] as [CGFloat] { c.shape(disc(x, 132, 36), rgb(0xf98a24), rgb(0xf0660a)) }
    },
])
