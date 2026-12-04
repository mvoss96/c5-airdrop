"""Sketch shapes for the enclosure parts, fully dimensioned and driven by formulas.

Every shape takes its coordinates as Expr (value in mm plus Solid Edge formula text). It draws
with the values, makes each dimension driving and then sets the formula, so a change in the
variable table moves the geometry. Builds on skizze.py (Part, Sketch).
"""
import math

import win32com.client as wc

from skizze import EPS, END, START, Part, Sketch

D = wc.dynamic.Dispatch
ARC_START, ARC_END = 1, 2               # keypoint index of an arc in Relations2d


class Expr:
    """Number in mm together with the Solid Edge formula that yields it."""

    def __init__(self, value, text):
        self.value, self.text = float(value), text

    @staticmethod
    def of(x):
        return x if isinstance(x, Expr) else Expr(x, repr(round(float(x), 6)))

    def _op(self, other, sym, fn, swap=False):
        o = Expr.of(other)
        a, b = (o, self) if swap else (self, o)
        return Expr(fn(a.value, b.value), f"({a.text} {sym} {b.text})")

    def __add__(self, o): return self._op(o, "+", lambda a, b: a + b)
    def __radd__(self, o): return self._op(o, "+", lambda a, b: a + b, swap=True)
    def __sub__(self, o): return self._op(o, "-", lambda a, b: a - b)
    def __rsub__(self, o): return self._op(o, "-", lambda a, b: a - b, swap=True)
    def __mul__(self, o): return self._op(o, "*", lambda a, b: a * b)
    def __rmul__(self, o): return self._op(o, "*", lambda a, b: a * b, swap=True)
    def __truediv__(self, o): return self._op(o, "/", lambda a, b: a / b)
    def __neg__(self): return Expr(-self.value, f"(-{self.text})")

    @property
    def m(self):
        return self.value / 1000

    @property
    def abs_text(self):
        """Formula for the unsigned dimension of this coordinate."""
        return self.text if self.value >= 0 else f"-{self.text}"


def drive(part, dim, e, label):
    """Set the formula of a driving dimension and check the value it yields."""
    if dim is None:
        part.problems.append(f"{label}: dimension missing")
        return
    name = part.var.GetName(dim)
    part.var.Edit(name, e.abs_text)
    got = D(part.var.Translate(name)._oleobj_).Value * 1000
    if abs(got - abs(e.value)) > 0.01:
        part.problems.append(f"{label}: formula {e.abs_text} gives {got:.3f}, expected {abs(e.value):.3f}")


class Form:
    """Shapes on one sketch: s is a skizze.Sketch, part its skizze.Part."""

    def __init__(self, s: Sketch):
        self.s, self.part = s, s.part

    # coordinates of an element relative to the two reference lines
    def at_u(self, obj, x, y, e, label, key=False):
        """Fix obj (or its keypoint) at u = e, or put it on the V reference if e is 0."""
        if abs(e.value) < EPS * 1000:
            self.s.rel.AddPointOn(obj, 0, self.s.V) if key else self.s.rel.AddColinear(obj, self.s.V)
            return
        drive(self.part, self.s.to_v(obj, x, y, abs(e.m), label, key=key), e, label)

    def at_v(self, obj, x, y, e, label, key=False):
        if abs(e.value) < EPS * 1000:
            self.s.rel.AddPointOn(obj, 0, self.s.H) if key else self.s.rel.AddColinear(obj, self.s.H)
            return
        drive(self.part, self.s.to_h(obj, x, y, abs(e.m), label, key=key), e, label)

    def _arc(self, c, a, b):
        return D(self.s.p.Arcs2d.AddByCenterStartEnd(c[0], c[1], a[0], a[1], b[0], b[1])._oleobj_)

    def _join(self, chain):
        """Connect a closed chain of lines and arcs end to start, tangent at every joint."""
        rel = self.s.rel
        for a, b in zip(chain, chain[1:] + chain[:1]):
            ka = END if a[1] == "line" else ARC_END
            kb = START if b[1] == "line" else ARC_START
            rel.AddKeypoint(a[0], ka, b[0], kb)
            if a[1] != b[1]:
                rel.AddEqualDirection(a[0], ka, b[0], kb)

    def rounded_rect(self, u1, v1, u2, v2, r, label):
        """Rectangle u1..u2 x v1..v2 with corner radius r (all Expr, u1 < u2, v1 < v2)."""
        U1, V1, U2, V2, R = u1.m, v1.m, u2.m, v2.m, r.m
        line = lambda a, b: D(self.s.p.Lines2d.AddBy2Points(a[0], a[1], b[0], b[1])._oleobj_)
        bottom = line((U1 + R, V1), (U2 - R, V1))
        a_br = self._arc((U2 - R, V1 + R), (U2 - R, V1), (U2, V1 + R))
        right = line((U2, V1 + R), (U2, V2 - R))
        a_tr = self._arc((U2 - R, V2 - R), (U2, V2 - R), (U2 - R, V2))
        top = line((U2 - R, V2), (U1 + R, V2))
        a_tl = self._arc((U1 + R, V2 - R), (U1 + R, V2), (U1, V2 - R))
        left = line((U1, V2 - R), (U1, V1 + R))
        a_bl = self._arc((U1 + R, V1 + R), (U1, V1 + R), (U1 + R, V1))
        self._join([(bottom, "line"), (a_br, "arc"), (right, "line"), (a_tr, "arc"),
                    (top, "line"), (a_tl, "arc"), (left, "line"), (a_bl, "arc")])
        rel = self.s.rel
        rel.AddHorizontal(bottom); rel.AddHorizontal(top)
        rel.AddVertical(left); rel.AddVertical(right)
        for a in (a_tr, a_tl, a_bl):
            rel.AddEqual(a_br, a)
        mid_u, mid_v = (U1 + U2) / 2, (V1 + V2) / 2
        self.at_v(bottom, mid_u, V1, v1, f"{label} v1")
        self.at_v(top, mid_u, V2, v2, f"{label} v2")
        self.at_u(left, U1, mid_v, u1, f"{label} u1")
        self.at_u(right, U2, mid_v, u2, f"{label} u2")
        drive(self.part, self.s.radius(a_br, R, f"{label} r"), r, f"{label} r")

    def rect(self, u1, v1, u2, v2, label):
        """Axis-parallel rectangle u1..u2 x v1..v2 (Expr)."""
        U1, V1, U2, V2 = u1.m, v1.m, u2.m, v2.m
        L = self.s.chain([(U1, V1), (U2, V1), (U2, V2), (U1, V2)])
        rel = self.s.rel
        rel.AddHorizontal(L[0]); rel.AddHorizontal(L[2])
        rel.AddVertical(L[1]); rel.AddVertical(L[3])
        self.at_v(L[0], (U1 + U2) / 2, V1, v1, f"{label} v1")
        self.at_v(L[2], (U1 + U2) / 2, V2, v2, f"{label} v2")
        self.at_u(L[3], U1, (V1 + V2) / 2, u1, f"{label} u1")
        self.at_u(L[1], U2, (V1 + V2) / 2, u2, f"{label} u2")
        return L

    def slot(self, cu, cv, length, width, label, vertical=False):
        """Slot (stadium) centred at (cu, cv), total length and width as Expr."""
        r = width / 2
        a = length / 2 - r
        if vertical:
            P = lambda du, dv: (cu.m + dv, cv.m + du)          # swap: length runs along v
        else:
            P = lambda du, dv: (cu.m + du, cv.m + dv)
        A, R = a.m, r.m
        line = lambda p, q: D(self.s.p.Lines2d.AddBy2Points(p[0], p[1], q[0], q[1])._oleobj_)
        if not vertical:
            l1 = line(P(-A, -R), P(A, -R))
            a1 = self._arc(P(A, 0), P(A, -R), P(A, R))
            l2 = line(P(A, R), P(-A, R))
            a2 = self._arc(P(-A, 0), P(-A, R), P(-A, -R))
        else:
            # Counter-clockwise in (u, v): right line upward, top arc, left line downward, bottom arc.
            l1 = line((cu.m + R, cv.m - A), (cu.m + R, cv.m + A))
            a1 = self._arc((cu.m, cv.m + A), (cu.m + R, cv.m + A), (cu.m - R, cv.m + A))
            l2 = line((cu.m - R, cv.m + A), (cu.m - R, cv.m - A))
            a2 = self._arc((cu.m, cv.m - A), (cu.m - R, cv.m - A), (cu.m + R, cv.m - A))
        self._join([(l1, "line"), (a1, "arc"), (l2, "line"), (a2, "arc")])
        rel = self.s.rel
        if vertical:
            rel.AddVertical(l1); rel.AddVertical(l2)
            self.at_u(l1, cu.m + R, cv.m, cu + r, f"{label} side 1")
            self.at_u(l2, cu.m - R, cv.m, cu - r, f"{label} side 2")
            self.at_v(a1, cu.m, cv.m + A, cv + a, f"{label} end 1", key=True)
            self.at_v(a2, cu.m, cv.m - A, cv - a, f"{label} end 2", key=True)
        else:
            rel.AddHorizontal(l1); rel.AddHorizontal(l2)
            self.at_v(l1, cu.m, cv.m - R, cv - r, f"{label} side 1")
            self.at_v(l2, cu.m, cv.m + R, cv + r, f"{label} side 2")
            self.at_u(a1, cu.m + A, cv.m, cu + a, f"{label} end 1", key=True)
            self.at_u(a2, cu.m - A, cv.m, cu - a, f"{label} end 2", key=True)

    def polygon(self, points, label):
        """Closed polygon through points [(u, v) as Expr]; every corner fixed by its two coordinates."""
        L = self.s.chain([(u.m, v.m) for u, v in points])
        for i, (u, v) in enumerate(points):
            self.at_u(L[i], u.m, v.m, u, f"{label} P{i + 1} u", key=True)
            self.at_v(L[i], u.m, v.m, v, f"{label} P{i + 1} v", key=True)
        return L

    def circle(self, cu, cv, d, label):
        c = D(self.s.p.Circles2d.AddByCenterRadius(cu.m, cv.m, d.m / 2)._oleobj_)
        self.at_u(c, cu.m, cv.m, cu, f"{label} u", key=True)
        self.at_v(c, cu.m, cv.m, cv, f"{label} v", key=True)
        drive(self.part, self.s.radius(c, d.m / 2, f"{label} r"), d / 2, f"{label} r")
        return c
