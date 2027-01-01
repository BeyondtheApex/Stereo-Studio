using TypeSpec.JsonSchema;
namespace Studio;

enum HandDetail { Base:"base", Closeup:"closeup" }
enum RigSpace { Local:"local", Actor:"actor" }
enum JointEase { Step:"step", Linear:"linear", Smooth:"smooth", InQuad:"inQuad", OutQuad:"outQuad", InOutCubic:"inOutCubic", Cubic:"cubic" }
model RootKeyInput {
  t: DriveSeconds;
  position?: Position;
  pelvis?: Position;
  yaw?: Coordinate = 0;
  ease?: JointEase = JointEase.Smooth;
}
model FootKeyInput {
  t: DriveSeconds;
  position: Position;
  rotation?: Quaternion;
  weight?: Unit = 1;
  rotationWeight?: Unit = 1;
  knee?: Position;
  kneeWeight?: Unit;
  plant?: boolean = false;
  ease?: JointEase = JointEase.Smooth;
}
@minItems(1) @maxItems(16384) model FootSeries is Array<FootKeyInput>;
model LocomotionInput {
  @minValue(0.1) @maxValue(10) referenceHeight?: float32 = 1.72;
  @minValue(0) @maxValue(2) maxDrop?: float32 = 0.18;
  compensation?: Unit = 1;
  @minItems(1) @maxItems(16384) root?: RootKeyInput[];
  right?: FootSeries;
  left?: FootSeries;
}
model BoneKeyInput {
  t: DriveSeconds;
  value: Quaternion;
  ease?: JointEase = JointEase.Smooth;
}
model BoneInput {
  joint: RigSymbol;
  weight?: Unit = 1;
  mode?: ClipBlendMode = ClipBlendMode.Override;
  space?: RigSpace = RigSpace.Local;
  @minItems(1) @maxItems(4096) keys: BoneKeyInput[];
}
model ExpressionKeyInput {
  t: DriveSeconds;
  @minValue(-2) @maxValue(2) value: float64;
  ease?: Ease = Ease.smooth;
}
model ScalarInput {
  target: RigSymbol;
  weight?: Unit = 1;
  mode?: ClipBlendMode = ClipBlendMode.Override;
  @minItems(1) @maxItems(4096) keys: ExpressionKeyInput[];
}
model ExpressionInput {
  ...ScalarInput;
  /** Permit this named expression to be absent after replacing the rig. */
  optional?: boolean = false;
}
model SkeletonInput {
  asset?: RigPath;
  handDetail?: HandDetail = HandDetail.Base;
  stabilizeHandSkin?: boolean = false;
  locomotion?: LocomotionInput;
  sources?: MotionCatalog;
  clips?: ClipLayers;
  @maxItems(1024) bones?: BoneInput[];
  @maxItems(4096) expressions?: ExpressionInput[];
  @maxItems(10) fingers?: ScalarInput[];
}
