using TypeSpec.JsonSchema;
namespace Studio;

// Live, local process control. Independent of saved scene versions.
// Counters are exact on both sides of a JavaScript JSON round trip.
@minValue(0) @maxValue(9007199254740991)
scalar RuntimeCounter extends safeint;

// Shared allocations are negotiated once, outside the frame loop.
// OS handles are conveyed separately by the host, never through JSON.
// UUIDs retain the native byte order of four packed words.
@minItems(4) @maxItems(4)
model DeviceWords is Array<uint32>;
model SharedBufferInfo {
  deviceUUID: DeviceWords;
  driverUUID: DeviceWords;
  @minValue(4) @maxValue(4294967292) capacityBytes: uint32;
  @minValue(4) @maxValue(9007199254740991) allocationBytes: safeint;
  @maxValue(31) memoryTypeIndex: uint32;
}

// A receipt names one publication on one physical allocation. The two
// words, low first, preserve the entire 64-bit timeline through JSON.
// Submitted promises a future GPU return, not completion of GPU work.
@minItems(2) @maxItems(2)
model SharedPoint is Array<uint32>;
enum SharedState {
  Empty: "empty", Offered: "offered", Submitted: "submitted", Discarded: "discarded"
}
model SharedReceipt {
  ready: SharedPoint;
  state: SharedState;
}

enum RuntimeOp {
  Status: "status", Subscribe: "subscribe", Unsubscribe: "unsubscribe",
  Pause: "pause", Play: "play", Restart: "restart", Reload: "reload",
  View: "view", Style: "style", Capture: "capture",
  Record: "record", StopRecording: "stopRecording",
  Claim: "claim", Camera: "camera", Release: "release", Source: "source", Pose: "pose",
  Port: "port", Send: "send", Receipt: "receipt"
}
enum RuntimeResult {
  Snapshot: "snapshot", Applied: "applied", Queued: "queued",
  Invalid: "invalid", Duplicate: "duplicate", Stale: "stale",
  Expired: "expired", Disabled: "disabled", Busy: "busy", Unowned: "unowned"
}
enum RuntimeView { Left: "left", Right: "right", Pair: "pair", Anaglyph: "anaglyph" }
enum RuntimeStyle { Natural: "natural", Warm: "warm", Ink: "ink", Silver: "silver" }

model RuntimeCamera {
  @minValue(-10000) @maxValue(10000) yawRadians: float32;
  @minValue(-10000) @maxValue(10000) pitchRadians: float32;
  @minValue(0.27) @maxValue(3.8) zoom: float32;
  @minValue(-16) @maxValue(16) exposureEv: float32;
}

// The endpoint binds handles at startup. A producer's sequence is distinct
// from transport request ids, frame numbers and solver publication numbers.
enum RuntimeProvider { Desktop: "desktop", Xr: "xr", Process: "process" }
enum RuntimeChannel { Camera: "camera", Right: "right", Left: "left" }

model RuntimePose {
  position: Position;
  rotation?: Quaternion;
  pressed: boolean;
  weight?: Unit = 1;
}

model RuntimeStamp {
  @minValue(1) source: uint32;
  sequence: RuntimeCounter;
  sampleUs: RuntimeCounter;
}

model RuntimeSource {
  @minValue(1) source: uint32;
  provider: RuntimeProvider;
  channel: RuntimeChannel;
  writable: boolean;
  claimed: boolean;
  latest?: RuntimeStamp;
}

// Control traffic only. Bulk CPU or GPU publications stay on a resource
// channel. A point request can inspect one row of up to 64 bytes.
enum RuntimePortKind { Component: "component", Event: "event", Command: "command", Resource: "resource" }

@minItems(2) @maxItems(2)
model RuntimeEntity is Array<uint32>;
@minItems(16) @maxItems(16)
model RuntimeWords is Array<uint32>;

model RuntimeParcel {
  // A scoped entity key, low and high words, in the requested epoch.
  entity?: RuntimeEntity;
  // Little endian, zero padded beyond the declared stride.
  words: RuntimeWords;
}

model RuntimePort {
  @minValue(1) port: uint32;
  @extension("x-inline",true) @minLength(1) @maxLength(64) @pattern("^[A-Za-z0-9_.-]+$")
  name: string;
  @extension("x-inline",true) @minLength(1) @maxLength(64) @pattern("^[A-Za-z0-9_.-]+$")
  format: string;
  kind: RuntimePortKind;
  @minValue(1) stride: uint32;
  @minValue(1) capacity: uint32;
  readable: boolean;
  writable: boolean;
  count: uint32;
  sequence: RuntimeCounter;
  timeUs: RuntimeCounter;
  row?: uint32;
  value?: RuntimeParcel;
  correlation?: RuntimeCounter;
  deviceSlots?: uint32;
  slot?: uint32;
  lease?: SharedReceipt;
}

model RuntimeBus {
  world: RuntimeCounter;
  systems: uint32;
  ports: uint32;
  pending: uint32;
  delivered: RuntimeCounter;
  refused: RuntimeCounter;
  events: RuntimeCounter;
  commands: RuntimeCounter;
  mutations: RuntimeCounter;
  publications: RuntimeCounter;
  dropped: RuntimeCounter;
  copiedBytes: RuntimeCounter;
  reservedBytes: RuntimeCounter;
}

model RuntimeReceipt {
  ticket: RuntimeCounter;
  @minValue(1) port: uint32;
  sequence?: RuntimeCounter;
  frame?: RuntimeCounter;
  tick?: RuntimeCounter;
}

model RuntimeCommand {
  version: 1;
  @minValue(1) id: uint32;
  `op`: RuntimeOp;
  epoch?: RuntimeCounter;
  sampleUs?: RuntimeCounter;
  @minValue(1) @maxValue(10000) ttlMs?: uint32;
  @minValue(5) @maxValue(60000) intervalMs?: uint32;
  view?: RuntimeView;
  style?: RuntimeStyle;
  camera?: RuntimeCamera;
  @minValue(1) source?: uint32;
  pose?: RuntimePose;
  @minValue(1) port?: uint32;
  row?: uint32;
  slot?: uint32;
  value?: RuntimeParcel;
  @minValue(1) @maxValue(9007199254740991) ticket?: safeint;
}

model RuntimePublication {
  world: RuntimeCounter;
  generation: RuntimeCounter;
  sequence: RuntimeCounter;
}

model RuntimeSolved {
  input: RuntimeStamp;
  firstTick: RuntimeCounter;
  lastTick: RuntimeCounter;
  pressed: boolean;
  cancelled: boolean;
}

model RuntimeFrame {
  frame: RuntimeCounter;
  presentation: RuntimeCounter;
  tick: RuntimeCounter;
  sampleSeconds: float64;
  simulationSeconds: float64;
  displaySeconds: float64;
  presented: boolean;
  cpuMs: float64;
  waitMs: float64;
  physicsMs: float64;
  prepareMs: float64;
  recordMs: float64;
  inputAgeMs: float64;
  snapshot?: RuntimePublication;
  raw?: RuntimePublication;
  camera?: RuntimeStamp;
  right?: RuntimeStamp;
  left?: RuntimeStamp;
  solved?: RuntimeSolved;
}

model RuntimeGpu {
  frame: RuntimeCounter;
  totalMs: float64;
  uploadBytes: RuntimeCounter;
  readbackBytes: RuntimeCounter;
  draws: uint32;
}

model RuntimeCaptures {
  requested: RuntimeCounter;
  written: RuntimeCounter;
  dropped: RuntimeCounter;
  failed: RuntimeCounter;
  pending: RuntimeCounter;
}

model RuntimeStatus {
  paused: boolean;
  recording: boolean;
  captureEnabled: boolean;
  desktop: boolean;
  xr: boolean;
  realtime: boolean;
  suspended: boolean;
  view: RuntimeView;
  style: RuntimeStyle;
  cameraOwned: boolean;
  cameraSampleUs?: RuntimeCounter;
  reloadRequested: RuntimeCounter;
  // Revision waiting on an external input. The previous world stays live.
  reloadWaiting?: RuntimeCounter;
  reloadApplied: RuntimeCounter;
  reloadFailed: RuntimeCounter;
  captures?: RuntimeCaptures;
  sample?: RuntimeFrame;
  gpu?: RuntimeGpu;
  sourceCount: uint32;
  inputTake: boolean;
  bus?: RuntimeBus;
}

model RuntimeReply {
  version: 1;
  id: uint32;
  result: RuntimeResult;
  clockUs: RuntimeCounter;
  epoch?: RuntimeCounter;
  status?: RuntimeStatus;
  source?: RuntimeSource;
  accepted?: RuntimeStamp;
  port?: RuntimePort;
  receipt?: RuntimeReceipt;
}

// A tape captures typed requests at the owner boundary. Device addresses,
// live resource leases, paths and OS handles are never transport records.
model CommandPoint {
  connection: RuntimeCounter;
  clockUs: RuntimeCounter;
}

model RecordedCommand {
  connection: RuntimeCounter;
  receivedUs: RuntimeCounter;
  admitted: CommandPoint;
  command: RuntimeCommand;
  result: RuntimeResult;
  accepted?: RuntimeStamp;
  receipt?: RuntimeReceipt;
  delivered?: RuntimeResult;
}

// Commands are contiguous in the separate request stream. A frame without
// requests still carries the admission cuts for disconnects and lease expiry.
model CommandFrame {
  frame: uint32;
  epoch: RuntimeCounter;
  generation: RuntimeCounter;
  inputTick: RuntimeCounter;
  tick: RuntimeCounter;
  @minValue(0) seconds: float64;
  @maxValue(8) requests: uint32;
  sample?: CommandPoint;
  delivery: CommandPoint;
}

model CommandProgram {
  @minLength(64) @maxLength(64) sha256: string;
}

// No output paths are retained. A replay can be moved, but must preserve
// trigger sources, cadence, depth requirements and automatic capture.
model CommandShutter {
  files: boolean;
  depth: boolean;
  photoEvery: uint32;
  photoWarmup: uint32;
  photoHz: float64;
  events?: LaunchEvents;
}

const recordedFrameLimit=65536;
model CommandContext {
  program: CommandProgram;
  @maxItems(256) modules: CommandProgram[];
  @maxItems(32768) ports: RuntimePort[];
  clock: ClockRequest;
  @minValue(1) @maxValue(recordedFrameLimit) frames: uint32;
  paused: boolean;
  loop: boolean;
  noCapture: boolean;
  shutter?: CommandShutter;
  style: RuntimeStyle;
  view: RuntimeView;
  cpu: boolean;
  pad: boolean;
  fluid: boolean;
  hostState: boolean;
  interpolate: boolean;
  width: uint32;
  height: uint32;
  shadow: uint32;
  samples: uint32;
  ipd: float64;
  proxy: boolean;
}

model CommandTake {
  version: 1;
  context: CommandContext;
  @minItems(1) @maxItems(recordedFrameLimit) frames: CommandFrame[];
  @maxItems(16384) requests: RecordedCommand[];
}
