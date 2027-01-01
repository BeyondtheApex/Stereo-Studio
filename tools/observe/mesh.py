"""Audit native triangle and sphere witnesses without inferring a signed depth for open surfaces."""
from __future__ import annotations

from collections import defaultdict

from motion import SIDES, distance, label, natural, number, vector, write_table

FIELDS = ("frame tick time_s name hand other section side gap_mm intersections crossings "
          "a_x a_y a_z b_x b_y b_z triangle_a triangle_b").split()


class Mesh:
    def __init__(self, audit):
        self.audit = audit
        self.samples = []
        self.priority = []
        self.by_frame = defaultdict(dict)
        self.by_pair = defaultdict(list)
        self.per_frame = {}

    def load(self):
        self.audit.load("mesh_audit", FIELDS, self.observation)

    def observation(self, frame, row):
        clock = self.audit.align(frame, row, "mesh_audit")
        actor, side = label(row["name"]), row["hand"]
        section, other, target = row["section"], row["other"], row["side"]
        if section not in ("leg", "hand", "prop") or side not in SIDES:
            raise ValueError("unknown mesh section or hand")
        prop = section == "prop"
        if prop:
            if other or target or row["triangle_b"]:
                raise ValueError("solid prop cannot identify another hand or triangle")
        elif target not in SIDES or not other.strip() or (actor == other and side == target and section == "hand"):
            raise ValueError("missing or invalid second limb")
        people = self.audit.people.get(frame)
        if people and (actor not in people or (not prop and other not in people)):
            self.audit.issue("mesh_actor_mismatch",frame,actor=actor,other=other,field=section)
        a, b = vector(row, "a"), vector(row, "b")
        gap, pairs, crossings = number(row["gap_mm"]), natural(row["intersections"]), natural(row["crossings"])
        if crossings > pairs or (not prop and gap < 0):
            raise ValueError("invalid triangle counts or negative open-surface distance")
        key = (actor, side, section, other, target)
        if section == "hand" and (other,target) < (actor,side):
            key = (other,target,section,actor,side)
        if key in self.by_frame[frame]:
            raise ValueError("duplicate mesh pair")
        sample = dict(engineFrame=frame, tick=natural(row["tick"]), timeSeconds=number(row["time_s"]),
                      epoch=clock["epoch"], actor=actor, side=side, other=other, section=section, otherSide=target,
                      gapMm=gap, intersections=pairs, crossings=crossings, pointA=a, pointB=b,
                      triangleA=natural(row["triangle_a"]), triangleB=None if prop else natural(row["triangle_b"]),
                      penetrationMm=max(0., -gap) if prop else None)
        self.by_frame[frame][key] = sample
        self.by_pair[(clock["epoch"],key)].append(sample)
        self.samples.append(sample)
        def issue(kind, score, **values):
            self.audit.issue(kind, frame, score, actor=actor, side=side, other=other, otherSide=target,
                             field=section, **values)
        # Spatial limits apply to numerical consistency of the two witnesses.
        # They do not estimate normal direction, contact force or contact area.
        error = abs(distance(a,b) - abs(gap))
        if error > .001:
            issue("mesh_witness_mismatch", error, witnessErrorMm=error, gapMm=gap)
        if (pairs and gap > .001) or (prop and gap < -.001 and not crossings):
            issue("mesh_contact_mismatch", abs(gap), gapMm=gap, intersections=pairs, crossings=crossings)
        if prop and -gap > self.audit.options.mesh_penetration_mm:
            issue("mesh_prop_penetration", -gap, penetrationMm=-gap, triangleA=sample["triangleA"])
        if not prop and crossings:
            issue("mesh_crossing", crossings, crossings=crossings, intersections=pairs)

    def summarize(self):
        audit = self.audit
        report = dict(samples=len(self.samples), frames=len(self.by_frame), pairs=[],
                      propLimitMm=audit.options.mesh_penetration_mm)
        expected = defaultdict(set)
        priority = []
        for (epoch,key), records in self.by_pair.items():
            expected[epoch].add(key)
            closest = min(records, key=lambda r:r["gapMm"])
            maximum = max(records, key=lambda r:r["crossings"])
            for record in records:
                record["imageFrame"] = audit.image_id(record["engineFrame"])
            title = f'{closest["actor"]} {closest["side"]} / {closest["other"]} {closest["section"]} {closest["otherSide"]}'
            priority.append((not bool(maximum["crossings"]),closest["gapMm"],closest["engineFrame"],title))
            if maximum["crossings"] and maximum is not closest:
                priority.append((False,0.,maximum["engineFrame"],title+" peak crossings"))
            report["pairs"].append(dict(samples=len(records), closest=closest,
                nearFrames=sum(abs(r["gapMm"])<=1 for r in records),
                intersectingFrames=sum(r["intersections"]>0 for r in records),
                crossingFrames=sum(r["crossings"]>0 for r in records),
                maxCrossings=maximum if maximum["crossings"] else None))
        self.priority = [("mesh",frame,title.strip()) for _,_,frame,title in sorted(priority)]
        for f, clock in audit.frames.items():
            rows = self.by_frame.get(f,{})
            if not clock.get("presented",True):
                if rows:
                    audit.issue("mesh_offscreen",f,source="mesh_audit")
                continue
            missing = expected[clock["epoch"]] - rows.keys()
            if missing or not rows:
                audit.issue("mesh_gap",f,len(missing),source="mesh_audit",missingPairs=len(missing))
            if not rows:
                continue
            records = rows.values()
            self.per_frame[f] = dict(meshGapMm=min(r["gapMm"] for r in records),
                                     meshIntersections=sum(r["intersections"] for r in records),
                                     meshCrossings=sum(r["crossings"] for r in records),
                                     meshPropPenetrationMm=max((r["penetrationMm"] for r in records
                                                                if r["section"]=="prop"),default=None))
        for event in audit.events:
            f = event["engineFrame"]
            rows = self.by_frame.get(f)
            if not rows:
                continue
            event.update(self.per_frame[f])
            # Keep the closest right-hand prop witness for a grab/release,
            # even when another limb is also in contact at the same time.
            def priority(r):
                focus = (event["type"] in ("grab","release") and r["section"]=="prop"
                         and r["actor"]=="$lead" and r["side"]=="right")
                return not focus, r["gapMm"], -r["crossings"]
            event["mesh"] = sorted(rows.values(),key=priority)[0]
        for shot in audit.dynamics.shots:
            for tap in shot["taps"]:
                tap.update(self.per_frame.get(tap["engineFrame"],{}))
        report["contactFrames"] = sum(r["meshIntersections"]>0 for r in self.per_frame.values())
        report["crossingFrames"] = sum(r["meshCrossings"]>0 for r in self.per_frame.values())
        audit.report["mesh"] = report

    def annotate(self, rows):
        for row in rows:
            row.update(self.per_frame.get(row.get("engineFrame"),{}))

    def export(self, out):
        fields = ("engineFrame imageFrame epoch tick timeSeconds actor side other section otherSide gapMm "
                  "intersections crossings penetrationMm triangleA triangleB ax ay az bx by bz").split()
        def records():
            for record in self.samples:
                coords = dict(zip(("ax","ay","az","bx","by","bz"),record["pointA"]+record["pointB"]))
                yield dict(record,**coords)
        write_table(out, "mesh.csv", fields, records())
