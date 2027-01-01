using TypeSpec.JsonSchema;
namespace Studio;

// Independent of draw slots. Opposite arm pairs share a landmark kind.
enum LandmarkId {
  RightHand:"rightHand", LeftHand:"leftHand", RightWrist:"rightWrist", LeftWrist:"leftWrist",
  RightElbow:"rightElbow", LeftElbow:"leftElbow", RightShoulder:"rightShoulder", LeftShoulder:"leftShoulder",
  RightSole:"rightSole", LeftSole:"leftSole", Root:"root", Pelvis:"pelvis", Eyes:"eyes"
}
enum AnchorSpace { World:"world", Actor:"actor", Palm:"palm", Body:"body" }
@minLength(1) @maxLength(64) scalar ActorName extends string;
model AnchorInput {
  actor?: ActorName;
  body?: BodyName;
  point?: LandmarkId;
  space?: AnchorSpace = AnchorSpace.World;
  offset?: FixturePoint;
}
model CueInterval {
  start: DriveSeconds;
  end: DriveSeconds;
  weight?: Unit = 1;
  fadeIn?: DriveSeconds = 0;
  fadeOut?: DriveSeconds = 0;
}
model FitInput {
  /** Minimum skin clearance at full weight in metres, default 0.35 mm. */
  @extension("minimum", 0) @maxValue(0.05) gap?: float32 = 0.00035;
  /** Maximum blended palm displacement in metres, default 25 mm. */
  @minValue(0.0001) @maxValue(0.1) travel?: float32 = 0.025;
  /** Free digit fit strength. Authored grips and fingers take precedence. */
  fingers?: Unit = 0;
}
@minValue(-1.001) @maxValue(1.001) scalar OrientationComponent extends float64;
@minItems(4) @maxItems(4) model RelativeOrientation is Array<OrientationComponent>;
model ReachInput {
  ...CueInterval;
  actor: ActorName;
  hand: HandSide;
  target: AnchorInput;
  rotation?: RelativeOrientation;
  surface?: FitInput;
}
model FramingInput {
  ...CueInterval;
  pivot?: AnchorInput;
  second?: AnchorInput;
  mix?: Unit;
  focus?: AnchorInput;
  convergence?: AnchorInput;
}
model DirectionInput {
  @maxItems(4096) reaches?: ReachInput[];
  @maxItems(4096) framing?: FramingInput[];
}
model GazeInput {
  `from`: ActorName;
  to?: ActorName;
  body?: BodyName;
  point?: LandmarkId;
  space?: AnchorSpace = AnchorSpace.World;
  offset: FixturePoint;
  start: DriveSeconds;
  end: DriveSeconds;
  weight: Unit;
  fadeIn: DriveSeconds;
  fadeOut: DriveSeconds;
  transition?: DriveSeconds;
}

model PropertyTrackInput { target: RigSymbol; keys: PropertyKeys; }
model RoleInput {
  name: MotionAlias;
  skeleton: SkeletonInput;
  @minValue(0.001) @maxValue(3600) duration: float64;
  time?: ActorTime;
  tracks: PropertyTrackInput[];
}
model CastInput {
  version: 1;
  @maxItems(63) roles: RoleInput[];
  @maxItems(4096) attention: GazeInput[];
  direction?: DirectionInput;
}
