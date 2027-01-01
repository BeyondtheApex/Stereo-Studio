"""Perspective coverage of a world sphere and optional depth agreement.

The image boundary and camera clipping planes are geometry. Occlusion evidence
is separate and can only be computed for a matching depth plane.
"""
from __future__ import annotations

import math
import numpy as np

# A display-filling prop at 8K should not require a full-size ray buffer.
MAX_RAYS = 131072


def segment_area(a, b):
    """Signed area of triangle OAB clipped to a unit circle about O."""
    x, y = a
    dx, dy = b[0]-x, b[1]-y
    length = dx*dx + dy*dy
    if not length:
        return 0.
    mid = -(x*dx + y*dy)/length
    # Squared distance from line to origin uses the cross product so the
    # near/far roots remain distinct for long projected edges.
    delta = (1. - (x*dy-y*dx)**2/length)/length
    cuts = [0.]
    if delta > 0:
        root = math.sqrt(delta)
        cuts.extend(t for t in (mid-root,mid+root) if 0 < t < 1)
    cuts.append(1.)
    total = 0.
    for t0, t1 in zip(cuts,cuts[1:]):
        ax, ay, bx, by = x+dx*t0, y+dy*t0, x+dx*t1, y+dy*t1
        cross = ax*by-ay*bx
        if (ax+bx)**2+(ay+by)**2 < 4:
            total += cross
        else:
            total += math.atan2(cross,ax*bx+ay*by)
    return .5*total


def clipped_fraction(midpoint, shape, size):
    """Affine-normalize the ellipse, then integrate along the rectangle edges."""
    w, h = size
    corners = np.array([[0.,0.],[w,0.],[w,h],[0.,h]])
    outline = np.linalg.solve(np.linalg.cholesky(shape), (corners-midpoint).T).T.tolist()
    area = math.fsum(segment_area(a,b) for a,b in zip(outline,outline[1:]+outline[:1]))
    return min(1.,max(0.,area/math.pi))


def extent(matrix, point, size, near, far, radius):
    """Return the exact perspective silhouette when the full depth interval fits."""
    w, h = size
    vp = np.asarray(matrix)
    clip = vp @ (*point,1.)
    depth = float(clip[3])
    forward = vp[3,:3]
    spread = radius*math.hypot(*forward)
    if depth+spread <= near or depth-spread >= far:
        return dict(status="outside", coverage=0., frameFraction=0., clip="near" if depth < near else "far")
    # The perspective silhouette may be unbounded when the sphere contains
    # the eye. Never assign a zero area, guessed border, or full visibility.
    if depth-spread < near or depth+spread > far:
        return dict(status="clipped", clip="near" if depth-spread < near else "far")
    half = np.array([w*.5,h*.5])
    center = clip[:2]/depth
    # A supporting line touches the sphere at one point. Eliminating that
    # point gives support in direction u as u.mid +/- sqrt(u' shape u).
    slope = (vp[:2,:3] - center[:,None]*forward)*half[:,None]
    k = radius**2/(depth**2-spread**2)
    shift = k*(slope @ forward)
    mid = half*(1.+center)-shift
    shape = k*(slope@slope.T) + np.outer(shift,shift)
    rx, ry = np.sqrt(np.diag(shape))
    x, y = mid
    margins = [float(x-rx),float(y-ry),float(w-x-rx),float(h-y-ry)]
    margin = min(margins)
    if margin >= 0:
        status, coverage = "inside", 1.
    elif x+rx <= 0 or x-rx >= w or y+ry <= 0 or y-ry >= h:
        status, coverage = "outside", 0.
    else:
        coverage = clipped_fraction(mid,shape,size)
        # Rounding a sector sum can leave dust when only the rectangle's
        # corner overlaps the ellipse bounding box.
        status = "partial" if coverage > 1.e-13 else "outside"
        if status == "outside":
            coverage = 0.
    area = math.pi*math.sqrt(float(np.linalg.det(shape)))
    return dict(status=status, coverage=coverage, frameFraction=min(1.,coverage*area/(w*h)),
                marginPx=margin, edge=("left","top","right","bottom")[margins.index(margin)],
                minX=margins[0], minY=margins[1], maxX=w-margins[2], maxY=h-margins[3],
                areaPx=area)


def support(matrix, point, radius, bounds, z, tolerance_mm,paint=None):
    """Count actual Z observations near the analytic front of a sphere.

    The expected depth is a range, not a single centre ray. Expand/shrink
    the analytic sphere by the maximum displacement within half a pixel at
    the farthest sphere depth. This also bounds subpixel MSAA positions.
    """
    if z is None or bounds["status"] not in ("inside","partial"):
        return None
    height, width = z.shape
    x0, y0 = max(0, math.floor(bounds["minX"])), max(0, math.floor(bounds["minY"]))
    x1, y1 = min(width, math.ceil(bounds["maxX"])), min(height, math.ceil(bounds["maxY"]))
    step = max(1, math.ceil(math.sqrt((x1-x0)*(y1-y0)/MAX_RAYS)))
    indices = [np.arange(a+min(step//2,(b-a-1)//2),b,step) for a,b in ((x0,x1),(y0,y1))]
    x, y = np.meshgrid(*indices)
    samples = np.stack((2*(x+.5)/width-1,2*(y+.5)/height-1,np.ones_like(x)),axis=-1)
    axes = np.asarray(matrix)[[0,1,3]]
    inverse = np.linalg.inv(axes[:,:3])
    rays = samples @ inverse.T
    center = point + inverse @ axes[:,3]
    d = axes[2,:3] @ center
    pad = (d + radius*math.hypot(*axes[2,:3])) * max(
        np.linalg.norm(inverse[:,0]/width + slope*inverse[:,1]/height) for slope in (-1,1))
    a = np.sum(rays*rays,axis=2)
    b = rays @ center
    c = center @ center
    hit = (b > 0) & (b*b >= a*(c-radius*radius))
    z_values = z[y[hit],x[hit]]
    a, b = a[hit], b[hit]
    valid = np.isfinite(z_values) & (z_values > 0)
    inner = b*b-a*(c-max(radius-pad,0.)**2)
    outer = b*b-a*(c-(radius+pad)**2)
    confident = valid & (inner > 0)
    lo = (b-np.sqrt(np.maximum(outer,0.)))/a - tolerance_mm*.001
    hi = (b-np.sqrt(np.maximum(inner,0.)))/a + tolerance_mm*.001
    total = int(z_values.size)
    same = int(np.sum(confident & (z_values >= lo) & (z_values <= hi)))
    foreground = int(np.sum(confident & (z_values < lo)))
    report = dict(samples=total, stepPx=step, padMm=float(pad*1000), supported=same, foreground=foreground,
                farther=int(np.sum(confident & (z_values > hi))), invalid=int(np.sum(~valid)),
                edge=int(np.sum(valid & ~confident)), supportedFraction=same/total if total else None,
                foregroundFraction=foreground/total if total else None)
    if paint is not None:
        changes = paint[y[hit],x[hit]]
        count = int(changes.sum())
        report.update(changedRGB=count,changedFraction=count/total if total else None,
                      foregroundWithRGB=int(np.sum(confident & (z_values < lo) & changes)))
    return report
