"""Fully dimensioned Solid Edge sketches over COM, with named variables.

The script creates every sketch element itself, so relations and dimensions refer to objects
it holds. Every dimension is made driving and checked against the value the geometry already
has (the measuring direction is flipped once if needed); a dimension that still measures
something else is deleted and reported. Dimensions are bound to named variables: the first
dimension with a name defines the variable, later ones get it as formula, so shared values
(e.g. a frame node used by several tubes) change together.
"""
import math
import os
import time
import shutil

import win32com.client as wc

D = wc.dynamic.Dispatch
START, END, MIDDLE = 0, 1, 2              # keypoint index for Relations2d
TOP, RIGHT, FRONT = 1, 2, 3               # base reference planes
IG_LEFT, IG_RIGHT, IG_SYMMETRIC = 1, 2, 3
STATUS_FAILED = 1216476311
EPS = 1e-7                                # m; a coordinate this close to 0 lies on a reference
TOL = 5e-5                                # m; accepted deviation of old (rounded) geometry


class Part:
    """New part document with helpers for planes, features and named dimensions."""

    def __init__(self, title):
        self.title = title
        self.app = wc.gencache.EnsureDispatch("SolidEdge.Application")
        self.app.DisplayAlerts = False
        self.doc = wc.CastTo(self.app.Documents.Add("SolidEdge.PartDocument"), "PartDocument")
        self.var = D(self.doc.Variables._oleobj_)
        self.model = None
        self.problems = []
        self.names = set()
        self.volume = 0.0
        self.planes = {}
        self.dim_count = 0

    # reference planes
    def plane(self, index):
        return self.doc.RefPlanes.Item(index)

    def plane_at(self, base, offset_m):
        """Plane parallel to a base plane at a signed offset along the world axis.

        FRONT: y = offset, RIGHT: x = offset, TOP: z = offset. Planes are reused.
        """
        key = (base, round(offset_m, 6))
        if abs(offset_m) < EPS:
            return self.plane(base)
        if key not in self.planes:
            # Measured in Solid Edge: Front + igRight -> -y, Right + igRight -> +x, Top + igRight -> +z.
            positive_side = {FRONT: IG_LEFT, RIGHT: IG_RIGHT, TOP: IG_RIGHT}[base]
            side = positive_side if offset_m > 0 else (IG_RIGHT if positive_side == IG_LEFT else IG_LEFT)
            self.planes[key] = self.doc.RefPlanes.AddParallelByDistance(self.plane(base), abs(offset_m), side)
        return self.planes[key]

    def sketch(self, plane, base, name):
        """Sketch on a plane parallel to base (FRONT, RIGHT or TOP)."""
        h_plane, v_plane = {FRONT: (TOP, RIGHT), RIGHT: (TOP, FRONT), TOP: (FRONT, RIGHT)}[base]
        return Sketch(self, plane, h_plane, v_plane, name)

    # variables
    def param(self, name, value_mm):
        """User variable (length in mm) for formulas; its stored value is checked."""
        self.var.Add(name, str(value_mm), 1)        # 1 = igUnitDistance
        stored = D(self.var.Translate(name)._oleobj_).Value
        if abs(stored - value_mm / 1000) > 1e-9:
            self.var.Edit(name, str(value_mm))       # Edit takes document units (mm)
            stored = D(self.var.Translate(name)._oleobj_).Value
        print(f"  variable {name} = {stored * 1000:g} mm")
        if abs(stored - value_mm / 1000) > 1e-9:
            raise SystemExit(f"variable {name} stored as {stored} m")
        self.names.add(name)

    def link(self, master_path, names):
        """Copy variables of the master part into this part as linked variables.

        names: {name: units} with 1 = length, 2 = angle, 58 = scalar. The master is opened
        if needed and stays open; Solid Edge stores the link as @'path'!'id'.
        """
        master_path = os.path.abspath(master_path)
        master = None
        for i in range(1, self.app.Documents.Count + 1):
            if self.app.Documents.Item(i).FullName.lower() == master_path.lower():
                master = self.app.Documents.Item(i)
        if master is None:
            master = self.app.Documents.Open(master_path)
            self.doc.Activate()
        mvar = D(D(master._oleobj_).Variables._oleobj_)
        for name, units in names.items():
            for attempt in range(5):
                try:
                    mvar.CopyToClipboard(name)
                    self.var.AddFromClipboard(name, units)
                    break
                except Exception:
                    if attempt == 4:
                        raise
                    time.sleep(1.0)
            if not self.var.GetFormula(name).startswith("@"):
                raise SystemExit(f"{name}: not linked")
            self.names.add(name)

    def helper(self, name, formula, units):
        """Variable defined by a formula (intermediate value of the base table)."""
        self.var.Add(name, formula, units)
        self.names.add(name)

    def drive(self, name, expr):
        """Give the named dimension the formula of expr (absolute value, as dimensions are unsigned)."""
        text = expr.text if expr.value >= 0 else f"-{expr.text}"
        self.var.Edit(name, text)
        value = D(self.var.Translate(name)._oleobj_).Value * 1000
        if abs(value - abs(expr.value)) > 0.05:
            self.problems.append(f"formula {name} = {text} gives {value:.3f}, expected {abs(expr.value):.3f}")

    def formula(self, dim, expression):
        if dim is not None:
            self.var.Edit(self.var.GetName(dim), expression)

    def bind(self, dim, name):
        """Name a dimension, or tie it to an existing variable of that name by formula."""
        if dim is None or not name:
            return
        if name in self.names:
            self.var.Edit(self.var.GetName(dim), name)
        else:
            self.var.PutName(dim, name)
            self.names.add(name)

    # features
    def _after(self, label, cut=False):
        self.model = self.doc.Models.Item(1)
        v = self.model.Body.Volume * 1e9
        change = v - self.volume
        print(f"  {label:30s} volume {v:12.0f} mm3 ({change:+.0f})")
        if (change > -0.01) if cut else (change < 0.01):
            raise SystemExit(f"{label} changed no material")
        self.volume = v
        feats = self.doc.DesignEdgebarFeatures
        feat = feats.Item(feats.Count)
        # Name the feature in the tree after its label.
        named = D(feat._oleobj_)
        named.Name = label
        if named.Name != label:
            self.problems.append(f"{label}: feature name not set (is {named.Name})")
        return feat

    def revolve(self, s, label):
        self.doc.Models.AddFiniteRevolvedProtrusion(1, (s.p,), s.axis, IG_RIGHT, 2 * math.pi)
        return self._after(label)

    def extrude(self, s, side, depth, label):
        if self.model is None:
            self.doc.Models.AddFiniteExtrudedProtrusion(1, [s.p], side, depth)
        else:
            self.model.ExtrudedProtrusions.AddFinite(s.p, 1, side, depth)
        return self._after(label)

    def revolve_cut(self, s, label):
        self.model.RevolvedCutouts.AddFiniteMulti(1, [s.p], s.axis, IG_RIGHT, 2 * math.pi)
        return self._after(label, cut=True)

    def extrude_cut(self, s, side, depth, label):
        self.model.ExtrudedCutouts.AddFiniteMulti(1, [s.p], side, depth)
        return self._after(label, cut=True)

    def mirror(self, plane, features, label):
        mc = wc.gencache.EnsureDispatch(self.model.MirrorCopies)
        mc.Add(plane, len(features), list(features))
        return self._after(label)

    def pattern(self, feature, plane, count, label, cut=False):
        pats = wc.gencache.EnsureDispatch(self.model.Patterns)
        pats.AddByCircularEx(1, [feature], plane, count, 2 * math.pi, [0.0, 0.0, 0.0], 0, 0, False, 0)
        return self._after(label, cut=cut)

    def round_face(self, select, radius, label):
        """Round all edges of the first face for which select(face_range_mm) is true."""
        faces = self.model.Body.Faces(1)
        for i in range(1, faces.Count + 1):
            f = faces.Item(i)
            lo, hi = D(f._oleobj_).GetRange()
            if select([v * 1000 for v in lo], [v * 1000 for v in hi]):
                edges = [f.Edges.Item(k) for k in range(1, f.Edges.Count + 1)]
                self.model.Rounds.Add(len(edges), edges, [radius] * len(edges))
                self.model = self.doc.Models.Item(1)
                v = self.model.Body.Volume * 1e9
                print(f"  {label:30s} volume {v:12.0f} mm3 ({v - self.volume:+.0f})")
                self.volume = v
                return
        raise SystemExit(f"{label}: no matching face")

    def finish(self, target, expected_volume, tolerance):
        """Check the tree and volume; save over target (old file copied to TEMP) or stop."""
        feats = self.doc.DesignEdgebarFeatures
        self.model.Recompute()
        D(feats.Item(feats.Count)._oleobj_).RollToFeature()
        failed = [feats.Item(i).Name for i in range(1, feats.Count + 1)
                  if D(feats.Item(i)._oleobj_).Status == STATUS_FAILED]
        body = self.doc.Models.Item(1).Body
        volume = body.Volume * 1e9
        shells = body.Shells.Count
        print(f"{self.title}: {self.dim_count} dimensions, {len(self.names)} named, "
              f"volume {volume:.0f} (original {expected_volume if expected_volume is None else round(expected_volume)}), shells {shells}, failed: {failed or 'none'}")
        if self.problems:
            print("  problems:", *self.problems, sep="\n    ")
        off = expected_volume is not None and abs(volume - expected_volume) > tolerance
        if failed or self.problems or shells != 1 or off:
            raise SystemExit(f"{self.title}: not saved")
        target = os.path.abspath(target)
        if os.path.exists(target):
            shutil.copy(target, os.path.join(os.environ["TEMP"], os.path.basename(target) + ".vorher"))
            os.remove(target)
        self.doc.SaveAs(target)
        self.doc.Close(False)
        print(f"{self.title}: saved {target}")


class Sketch:
    """One profile with projected base planes H (horizontal) and V (vertical) as references."""

    def __init__(self, part, plane, h_plane, v_plane, name):
        self.part, self.name = part, name
        self.p = D(part.doc.ProfileSets.Add().Profiles.Add(plane)._oleobj_)
        self.rel = D(self.p.Relations2d._oleobj_)
        self.dims = D(self.p.Dimensions._oleobj_)
        self.H = D(self.p.ProjectRefPlane(part.plane(h_plane))._oleobj_)
        self.V = D(self.p.ProjectRefPlane(part.plane(v_plane))._oleobj_)
        self.axis = None

    # basic geometry
    def line(self, x1, y1, x2, y2):
        return D(self.p.Lines2d.AddBy2Points(x1, y1, x2, y2)._oleobj_)

    def chain(self, points):
        lines = [self.line(*points[i], *points[(i + 1) % len(points)]) for i in range(len(points))]
        for a, b in zip(lines, lines[1:] + lines[:1]):
            self.rel.AddKeypoint(a, END, b, START)
        return lines

    def axis_on(self, line):
        """Use a profile edge that lies on the axis as axis of revolution."""
        self.axis = self.p.SetAxisOfRevolution(line)

    def axis_on_h(self, half_length=0.1, name=None):
        """Construction axis on the horizontal reference, centred on the vertical one."""
        axis = self.line(-half_length, 0.0, half_length, 0.0)
        self.p.ToggleConstruction(axis)
        self.rel.AddColinear(axis, self.H)
        self.part.bind(self.length(axis, 2 * half_length, "axis length"), name)
        self.to_v(axis, -half_length, 0.0, half_length, "axis start", key=True)
        self.axis = self.p.SetAxisOfRevolution(axis)

    # dimensions
    def _driving(self, dim, expected, label, vertical=False):
        """Make dim driving at exactly `expected`.

        Accepts up to 0.05 mm deviation (old coordinates were rounded to 0.01 mm), flips the
        measuring direction once if the value does not fit, and deletes the dimension otherwise.
        """
        dim = D(dim._oleobj_)
        if vertical:
            dim.MeasurementAxisDirection = True
        if abs(dim.Value - expected) > TOL:
            try:
                dim.MeasurementAxisDirection = not dim.MeasurementAxisDirection
            except Exception:
                pass                    # radius and length dimensions have no direction
        if abs(dim.Value - expected) > TOL:
            self.part.problems.append(f"{self.name}: {label} measured {dim.Value * 1000:.4f}, expected {expected * 1000:.4f}")
            dim.Delete()
            return None
        dim.Constraint = True
        dim.Value = expected
        self.part.dim_count += 1
        return dim

    def dist(self, obj1, p1, key1, obj2, p2, key2, expected, label):
        """Distance between two elements; oblique cases are measured perpendicular by Solid Edge."""
        dim = self.dims.AddDistanceBetweenObjects(obj1, p1[0], p1[1], 0.0, key1, obj2, p2[0], p2[1], 0.0, key2)
        return self._driving(dim, expected, label)

    def length(self, line, expected, label):
        return self._driving(self.dims.AddLength(line), expected, label)

    def radius(self, circle, expected, label):
        return self._driving(self.dims.AddRadius(circle), expected, label)

    def angle(self, line1, line2, expected_deg, label):
        x1, y1 = line1.GetEndPoint()
        x2, y2 = line2.GetEndPoint()
        dim = self.dims.AddAngleBetweenObjects(line1, x1, y1, 0.0, 0, line2, x2, y2, 0.0, 0)
        return self._driving(dim, math.radians(expected_deg), label)

    def construction(self, x1, y1, x2, y2):
        line = self.line(x1, y1, x2, y2)
        self.p.ToggleConstruction(line)
        return line

    def to_h(self, obj, x, y, expected, label, key=False):
        dim = self.dims.AddDistanceBetweenObjects(obj, x, y, 0.0, key, self.H, x, 0.0, 0.0, False)
        return self._driving(dim, expected, label, vertical=True)

    def to_v(self, obj, x, y, expected, label, key=False):
        dim = self.dims.AddDistanceBetweenObjects(obj, x, y, 0.0, key, self.V, 0.0, y, 0.0, False)
        return self._driving(dim, expected, label)

    def pin(self, obj, index, x, y, name_x, name_y):
        """Fix a keypoint (line START/END) at (x, y): dimension to the references or put it on them."""
        if abs(x) < EPS:
            self.rel.AddPointOn(obj, index, self.V)
        else:
            self.part.bind(self.to_v(obj, x, y, abs(x), f"{name_x}", key=True), name_x)
        if abs(y) < EPS:
            self.rel.AddPointOn(obj, index, self.H)
        else:
            self.part.bind(self.to_h(obj, x, y, abs(y), f"{name_y}", key=True), name_y)

    # shapes
    def tube(self, a, b, r_a, r_b, name_a, name_b, name_r_a, name_r_b):
        """Revolve profile from the axis segment a-b outward: radius r_a at a, r_b at b.

        Fully defined by the coordinates of a and b and the two radii.
        """
        ux, uy = b[0] - a[0], b[1] - a[1]
        length = math.hypot(ux, uy)
        nx, ny = -uy / length, ux / length
        pts = [a, b, (b[0] + r_b * nx, b[1] + r_b * ny), (a[0] + r_a * nx, a[1] + r_a * ny)]
        L = self.chain(pts)
        self.rel.AddPerpendicular(L[0], L[1])
        self.rel.AddPerpendicular(L[0], L[3])
        self.pin(L[0], START, *a, f"{name_a}_X", f"{name_a}_Z")
        self.pin(L[0], END, *b, f"{name_b}_X", f"{name_b}_Z")
        self.part.bind(self.length(L[1], r_b, "radius b"), name_r_b)
        self.part.bind(self.length(L[3], r_a, "radius a"), name_r_a)
        self.axis_on(L[0])
        return L

    def rectilinear(self, points, name_x, name_y, axis_on_h=False, axis_y=None):
        """Polygon with only horizontal and vertical edges; one dimension per edge.

        name_x / name_y map an absolute coordinate (mm, rounded to 0.01) to a variable name.
        An edge on the horizontal reference gets a colinear relation instead of a dimension.
        axis_on_h uses that edge as axis of revolution; axis_y (m) uses the edge at that height.
        """
        L = self.chain(points)
        axis_edge = None
        for line in L:
            (x1, y1), (x2, y2) = line.GetStartPoint(), line.GetEndPoint()
            if abs(y1 - y2) < EPS:
                self.rel.AddHorizontal(line)
                if axis_y is not None and abs(y1 - axis_y) < EPS:
                    axis_edge = line
                if abs(y1) < EPS:
                    self.rel.AddColinear(line, self.H)
                    axis_edge = line if axis_y is None else axis_edge
                else:
                    self.part.bind(self.to_h(line, (x1 + x2) / 2, y1, abs(y1), "edge height"),
                                   name_y(round(abs(y1) * 1000, 2)))
            elif abs(x1 - x2) < EPS:
                self.rel.AddVertical(line)
                if abs(x1) < EPS:
                    self.rel.AddColinear(line, self.V)
                else:
                    self.part.bind(self.to_v(line, x1, (y1 + y2) / 2, abs(x1), "edge position"),
                                   name_x(round(abs(x1) * 1000, 2)))
            else:
                raise ValueError(f"{self.name}: edge not horizontal or vertical")
        if axis_on_h or axis_y is not None:
            if axis_edge is None:
                raise ValueError(f"{self.name}: no edge on the axis")
            self.axis_on(axis_edge)
        return L

    def free_polygon(self, points, prefix, vertex_name=None, axis_names=("X", "Z")):
        """Closed polygon fixed by the coordinates of every corner.

        vertex_name(i) gives the variable base name of corner i; corners that share a name
        (e.g. mirror images) are tied by formula.
        """
        vertex_name = vertex_name or (lambda i: f"{prefix}_P{i + 1}")
        L = self.chain(points)
        for i, (x, y) in enumerate(points):
            base = vertex_name(i)
            self.pin(L[i], START, x, y, f"{base}_{axis_names[0]}", f"{base}_{axis_names[1]}")
        return L

    def ring(self, axis_a, axis_b, points, name_a, name_b, names):
        """Revolve profile away from its axis (spacer, clamp ring).

        The axis is a construction line fixed by its end coordinates. Edges parallel to the axis
        get their distance to it (radius), edges perpendicular to it their distance from axis_a.
        names: variable names in edge order.
        """
        axis = self.line(*axis_a, *axis_b)
        self.p.ToggleConstruction(axis)
        self.pin(axis, START, *axis_a, f"{name_a}_X", f"{name_a}_Z")
        self.pin(axis, END, *axis_b, f"{name_b}_X", f"{name_b}_Z")
        ux, uy = axis_b[0] - axis_a[0], axis_b[1] - axis_a[1]
        length = math.hypot(ux, uy)
        ux, uy = ux / length, uy / length
        L = self.chain(points)
        for line, var in zip(L, names):
            (x1, y1), (x2, y2) = line.GetStartPoint(), line.GetEndPoint()
            ex, ey = x2 - x1, y2 - y1
            el = math.hypot(ex, ey)
            cross = abs(ux * ey - uy * ex) / el
            mid = ((x1 + x2) / 2, (y1 + y2) / 2)
            if cross < 0.05:            # parallel to the axis: radius
                self.rel.AddParallel(line, axis)
                r = abs((mid[0] - axis_a[0]) * uy - (mid[1] - axis_a[1]) * ux)
                self.part.bind(self.dist(axis, axis_a, False, line, mid, False, r, "ring radius"), var)
            else:                       # across the axis: position along it
                self.rel.AddPerpendicular(line, axis)
                t = (mid[0] - axis_a[0]) * ux + (mid[1] - axis_a[1]) * uy
                self.part.bind(self.dist(axis, axis_a, True, line, mid, False, abs(t), "ring position"), var)
        self.axis = self.p.SetAxisOfRevolution(axis)
        return L

    def circle(self, cx, cy, r, name_c, name_r):
        c = D(self.p.Circles2d.AddByCenterRadius(cx, cy, r)._oleobj_)
        if abs(cx) < EPS:
            self.rel.AddPointOn(c, 0, self.V)
        else:
            self.part.bind(self.to_v(c, cx, cy, abs(cx), "centre x", key=True), f"{name_c}_X")
        if abs(cy) < EPS:
            self.rel.AddPointOn(c, 0, self.H)
        else:
            self.part.bind(self.to_h(c, cx, cy, abs(cy), "centre z", key=True), f"{name_c}_Z")
        self.part.bind(self.radius(c, r, "radius"), name_r)
        return c

    def end(self, validation=0):
        """Close the profile. For nested loops pass 1 | 8 | 8192 (closed, no self-intersection, nested)."""
        status = self.p.End(validation)
        if status != 0:
            self.part.problems.append(f"{self.name}: Profile.End returned {status}")
        self.p.Visible = False
