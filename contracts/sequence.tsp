using TypeSpec.JsonSchema;
namespace Studio;

// Replay controls use transport time. recordedAt is the source timestamp.
enum InputSampling { Hold:"hold", Linear:"linear" }
enum HandSide { Left:"left", Right:"right" }
model ReplayInput {
  at: DriveSeconds;
  position: Position;
  grip: boolean;
  rotation?: UnitRotation;
  weight?: Unit = 1;
  cancelled?: boolean = false;
  recordedAt?: DriveSeconds;
}
model ChannelInput {
  @maxItems(65536) ownership?: Lease[];
  @maxItems(65536) replay?: ReplayInput[];
  sampling?: InputSampling = InputSampling.Hold;
}
model FeedbackInput {
  hand: HandSide;
  amplitude: Unit;
  @minValue(0.001) @maxValue(0.08) seconds: float32;
  @minValue(0) @maxValue(320) hz?: float32 = 0;
  on: EventType;
  marker?: MarkerName;
}
@minValue(-10000) @maxValue(10000) scalar ImpulseComponent extends float32;
@minItems(3) @maxItems(3) model ImpulseVector is Array<ImpulseComponent>;
@minValue(0) @maxValue(100000) scalar InertiaComponent extends float32;
@minItems(3) @maxItems(3) model InertiaVector is Array<InertiaComponent>;
@minValue(0.001) @maxValue(10) scalar SeatRadius extends float32;
@minItems(2) @maxItems(2) model SeatHalf is Array<SeatRadius>;
model SeatInput {
  at: DriveSeconds;
  until: DriveSeconds;
  center: Position;
  half: SeatHalf;
  yaw?: Coordinate = 0;
}
model BodyLoadInput {
  at: DriveSeconds;
  point: Position;
  impulse?: ImpulseVector;
  @minValue(0.000001) @maxValue(3600) duration?: float64;
  force?: LoadVector;
  torque?: LoadVector;
  @minValue(0) @maxValue(200) carriedMass?: float32;
}
enum SupportMode { Contact:"contact", Grip:"grip", HandDrive:"handDrive" }
model SupportDrives { @minItems(1) @maxItems(2049) drives: BodyName[]; }
model SupportPlanInput {
  @minValue(1) @maxValue(1000) mass?: float32 = 62;
  inertia?: InertiaVector;
  weight?: Unit = 1;
  allowStep?: boolean = true;
  @minValue(0.1) @maxValue(10) recoveryHz?: float32 = 1.3;
  @minValue(0.05) @maxValue(4) dampingRatio?: float32 = 0.9;
  @minValue(0) @maxValue(4) coupling?: float32 = 1;
  @minValue(0) @maxValue(200) holdMass?: float32 = 0;
  reaction?: SupportMode | SupportDrives;
  @maxItems(4096) loads?: BodyLoadInput[];
  seat?: SeatInput;
}
enum ShutterKind { Box:"box", Triangle:"triangle" }
@minValue(0) @maxValue(1000000) scalar ShutterWeight extends float64;
@minItems(1) @maxItems(128) model ShutterWeights is Array<ShutterWeight>;
model ShutterInput {
  @minValue(-60) @maxValue(60) openSeconds: float64;
  @minValue(-60) @maxValue(60) closeSeconds: float64;
  @minValue(1) @maxValue(128) samples: uint32;
  curve?: ShutterKind | ShutterWeights;
}
@minValue(0) @maxValue(4) scalar ResponseElement extends float32;
@minItems(9) @maxItems(9) model ResponseMatrix is Array<ResponseElement>;
model SensorInput {
  response?: ResponseMatrix;
  @minValue(0) @maxValue(100000000) fullWellElectrons?: float64;
  shotNoise?: boolean;
  @maxValue(10000000) iso?: uint32;
  @minValue(0) @maxValue(86400) exposureSeconds?: float64;
  @minValue(0) @maxValue(1024) fNumber?: float64;
  @minValue(0) @maxValue(100000) focalLengthMm?: float64;
  seed?: uint32;
}
model SequenceInput {
  ...ChannelInput;
  version?: 1 = 1;
  time?: SceneTime;
  inputTake?: InputTake;
  markers?: TimelineMarks;
  left?: ChannelInput;
  @maxItems(64) pulses?: FeedbackInput[];
  support?: SupportPlanInput;
  sensor?: SensorInput;
  @minValue(0.1) @maxValue(480) photoHz?: float64;
  shutter?: ShutterInput;
}
