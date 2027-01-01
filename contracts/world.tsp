using TypeSpec.JsonSchema;
namespace Studio;

// Authored coordinates are in metres. Body tables use $prop at zero,
// followed by authored instances in declaration order.
@minValue(-100) @maxValue(100) scalar FixtureCoordinate extends float32;
@minValue(0.01) @maxValue(100) scalar FixtureExtent extends float32;
@minValue(0.00001) @maxValue(1000) scalar ShapeExtent extends float32;
@minValue(-1) @maxValue(1) scalar UnitAxis extends float32;
@minValue(-100000) @maxValue(100000) scalar LoadComponent extends float32;
@minItems(2) @maxItems(2) model FixtureCenter is Array<FixtureCoordinate>;
@minItems(2) @maxItems(2) model FixtureHalf is Array<FixtureExtent>;
@minItems(3) @maxItems(3) model FixturePoint is Array<FixtureCoordinate>;
@minItems(3) @maxItems(3) model ShapeSize is Array<ShapeExtent>;
@minItems(2) @maxItems(2) model TubeRadii is Array<ShapeExtent>;
@minItems(4) @maxItems(4) model UnitRotation is Array<UnitAxis>;
@minItems(3) @maxItems(3) model LoadVector is Array<LoadComponent>;
@minLength(1) @maxLength(96) scalar BodyName extends string;
@minValue(0) @maxValue(8192) scalar BodyNumber extends uint32;
@minValue(0) @maxValue(3600) scalar DriveSeconds extends float64;

enum Finish { Matte:"matte", Wood:"wood", Metal:"metal", Emissive:"emissive", Ceramic:"ceramic", Leaf:"leaf", Inlaid:"inlaid" }
enum PhysicsReadback { Automatic:"auto", Host:"host" }
model ContactPressure {
  @extension("minimum", 0) @maxValue(0.0022) preload?: float32 = 0.00138;
  strength?: Unit = 1;
}
model HandFixture {
  at: FixturePoint;
  @minValue(0.01) @maxValue(0.3) radius: float32;
  pressure?: ContactPressure;
}
model PropFixture {
  at: FixturePoint;
  @minValue(0.01) @maxValue(0.5) radius: float32;
  color: Color;
  finish?: Finish = Finish.Matte;
}
model TableFixture {
  @minValue(0.1) @maxValue(10) top: float32;
  center: FixtureCenter;
  half: FixtureHalf;
}
model SurfaceFixture { center: FixtureCenter; enabled: boolean; }
model PhysicsInput {
  readback?: PhysicsReadback = PhysicsReadback.Automatic;
  table?: TableFixture;
  hand?: HandFixture;
  prop?: PropFixture;
  pad?: SurfaceFixture;
  fluid?: SurfaceFixture;
}
model WorldLamp {
  at: Position;
  rgb: Color;
  @minValue(0) @maxValue(10000) power: float32;
  @minValue(0.001) @maxValue(100) radius: float32;
  body?: BodyName;
}
model LightRig {
  focus: FixturePoint;
  @minValue(0.2) @maxValue(100) halfWidth: float32;
  @maxItems(8) points: WorldLamp[];
}

enum ShapeKind { Box:"box", Sphere:"sphere", Tube:"tube", Mesh:"mesh" }
@minValue(3) @maxValue(128) scalar ShapeSides extends uint32;
model BoxShape { kind: ShapeKind.Box; size: ShapeSize; }
model SphereShape { kind: ShapeKind.Sphere; radii: ShapeSize; sides: ShapeSides; }
model TubeShape { kind: ShapeKind.Tube; end: Position; radii: TubeRadii; sides: ShapeSides; caps: boolean; }
model MeshShape {
  kind: ShapeKind.Mesh;
  @minItems(3) @maxItems(3999999) vertices: Position[];
  @minItems(3) @maxItems(17999997) indices: uint32[];
}
union WorldShape { BoxShape, SphereShape, TubeShape, MeshShape }
enum VisibilityGate { Pad:"pad", Dry:"dry", Wet:"fluid" }
model WorldPaint {
  rgb: Color;
  finish: Finish;
  @minValue(0.02) @maxValue(1) roughness: float32;
}
model BodyBinding { id: BodyNumber; body: BodyName; }
model WorldInstance {
  name: BodyName;
  center: Position;
  geometry: WorldShape;
  paint: WorldPaint;
  rotation?: UnitRotation;
  when?: VisibilityGate;
  visible?: boolean = true;
  @minValue(0) @maxValue(100000) mass?: float32;
  grab?: boolean;
  parent?: BodyBinding;
}
model ForceInput {
  ...BodyBinding;
  start: DriveSeconds;
  end: DriveSeconds;
  force: LoadVector;
  torque?: LoadVector;
}
enum DriveInterpolation { Smooth:"smooth", Linear:"linear", Step:"step" }
enum DriveClock { Physics:"physics", Animation:"animation" }
model DriveKeyInput {
  t: DriveSeconds;
  position?: Position;
  rotation?: UnitRotation;
  ease?: DriveInterpolation = DriveInterpolation.Smooth;
}
model DriveInput {
  ...BodyBinding;
  start: DriveSeconds;
  end: DriveSeconds;
  clock?: DriveClock = DriveClock.Physics;
  @minValue(0.001) @maxValue(1000) frequencyHz?: float32 = 6;
  @minValue(0) @maxValue(100) dampingRatio?: float32 = 1;
  @minValue(0) @maxValue(1000000) maxForce?: float32 = 20;
  @minValue(0) @maxValue(1000000) maxTorque?: float32 = 0;
  followVelocity?: boolean = true;
  @minItems(1) @maxItems(65536) keys: DriveKeyInput[];
}
model WorldInput {
  version: 1;
  @maxItems(8192) instances: WorldInstance[];
  physics: PhysicsInput;
  lights?: LightRig;
  @maxItems(4096) forces: ForceInput[];
  @maxItems(4096) drives?: DriveInput[];
}
